#include "geometry/OccGeometryValidationService.h"

#include "geometry/OccGeometryRepository.h"

#include <BOPAlgo_Alerts.hxx>
#include <BOPAlgo_CheckStatus.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Check.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <GeomAbs_CurveType.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <NCollection_IndexedDataMap.hxx>
#include <NCollection_IndexedMap.hxx>
#include <QUuid>
#include <Standard_Failure.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Dir.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt.hxx>
#include <gp_Sphere.hxx>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace cceda::geometry
{
namespace
{
using ShapeAncestors = NCollection_IndexedDataMap<TopoDS_Shape,
  NCollection_List<TopoDS_Shape>, TopTools_ShapeMapHasher>;

constexpr double kSmallEdgeThresholdMm = 1.0e-3;
constexpr double kSmallFaceThresholdMm2 = 1.0e-6;
constexpr double kExcessiveToleranceMm = 0.1;
constexpr double kInterfaceGapThresholdMm = 0.1;
constexpr double kTouchingDistanceToleranceMm = 1.0e-6;
constexpr double kOverlapVolumeThresholdMm3 = 1.0e-9;

std::string newIssueUuid()
{
  return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

domain::SolidBrepCheckResult checkShape(
  domain::GeometryRevision revision, const std::string& targetId,
  const TopoDS_Shape& shape)
{
  using domain::SolidBrepCheckStatus;
  domain::SolidBrepCheckResult result{revision, targetId};
  if (shape.IsNull())
  {
    return result;
  }
  if (shape.ShapeType() != TopAbs_SOLID)
  {
    result.status = SolidBrepCheckStatus::UnsupportedTarget;
    return result;
  }

  try
  {
    if (BRepCheck_Analyzer(shape).IsValid())
    {
      result.status = SolidBrepCheckStatus::Valid;
      return result;
    }
  }
  catch (const Standard_Failure&)
  {
    return result;
  }

  result.status = SolidBrepCheckStatus::Invalid;
  result.issue = domain::GeometryIssue{
    newIssueUuid(),
    "GEO_INVALID_BREP",
    domain::GeometryIssueCategory::Validity,
    domain::GeometryIssueSeverity::Error,
    "geometry.validation.invalidBrep",
    domain::GeometryIssueRepairability::None,
    targetId,
    std::nullopt};
  return result;
}

void inspectEntityIssues(const domain::GeometryEntity& entity,
                         const TopoDS_Shape& shape,
                         std::vector<domain::GeometryIssue>& issues)
{
  if (shape.IsNull())
  {
    return;
  }

  try
  {
    if (entity.kind == domain::GeometryKind::Shell && shape.ShapeType() == TopAbs_SHELL)
    {
      ShapeAncestors edgeFaces;
      TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
      std::size_t openEdges = 0;
      std::size_t nonManifoldEdges = 0;
      for (int i = 1; i <= edgeFaces.Extent(); ++i)
      {
        const TopoDS_Edge edge = TopoDS::Edge(edgeFaces.FindKey(i));
        if (BRep_Tool::Degenerated(edge))
        {
          continue;
        }
        const int faceUses = edgeFaces.FindFromIndex(i).Extent();
        if (faceUses == 1)
        {
          ++openEdges;
        }
        else if (faceUses > 2)
        {
          ++nonManifoldEdges;
        }
      }
      if (openEdges > 0)
      {
        issues.push_back({
          newIssueUuid(), "GEO_OPEN_SHELL",
          domain::GeometryIssueCategory::Topology,
          domain::GeometryIssueSeverity::Error,
          "geometry.validation.openShell",
          domain::GeometryIssueRepairability::NeedsConfirmation,
          entity.id,
          static_cast<double>(openEdges)});
      }
      if (nonManifoldEdges > 0)
      {
        issues.push_back({
          newIssueUuid(), "GEO_NON_MANIFOLD",
          domain::GeometryIssueCategory::Topology,
          domain::GeometryIssueSeverity::Error,
          "geometry.validation.nonManifold",
          domain::GeometryIssueRepairability::None,
          entity.id,
          static_cast<double>(nonManifoldEdges)});
      }
    }
    else if (entity.kind == domain::GeometryKind::Face && shape.ShapeType() == TopAbs_FACE)
    {
      const TopoDS_Face face = TopoDS::Face(shape);
      GProp_GProps gprops;
      BRepGProp::SurfaceProperties(face, gprops);
      const double area = std::abs(gprops.Mass());
      if (std::isfinite(area) && area < kSmallFaceThresholdMm2)
      {
        issues.push_back({
          newIssueUuid(), "GEO_SMALL_FACE",
          domain::GeometryIssueCategory::SmallFeature,
          domain::GeometryIssueSeverity::Warning,
          "geometry.validation.smallFace",
          domain::GeometryIssueRepairability::NeedsConfirmation,
          entity.id,
          area});
      }
      const double tol = BRep_Tool::Tolerance(face);
      if (std::isfinite(tol) && tol > kExcessiveToleranceMm)
      {
        issues.push_back({
          newIssueUuid(), "GEO_EXCESSIVE_TOLERANCE",
          domain::GeometryIssueCategory::Tolerance,
          domain::GeometryIssueSeverity::Warning,
          "geometry.validation.excessiveTolerance",
          domain::GeometryIssueRepairability::SafeAutomatic,
          entity.id,
          tol});
      }
    }
    else if (entity.kind == domain::GeometryKind::Edge && shape.ShapeType() == TopAbs_EDGE)
    {
      const TopoDS_Edge edge = TopoDS::Edge(shape);
      if (BRep_Tool::Degenerated(edge))
      {
        issues.push_back({
          newIssueUuid(), "GEO_DEGENERATED_EDGE",
          domain::GeometryIssueCategory::Topology,
          domain::GeometryIssueSeverity::Warning,
          "geometry.validation.degeneratedEdge",
          domain::GeometryIssueRepairability::SafeAutomatic,
          entity.id,
          std::nullopt});
      }
      else
      {
        GProp_GProps gprops;
        BRepGProp::LinearProperties(edge, gprops);
        const double length = std::abs(gprops.Mass());
        if (std::isfinite(length) && length < kSmallEdgeThresholdMm)
        {
          issues.push_back({
            newIssueUuid(), "GEO_SMALL_EDGE",
            domain::GeometryIssueCategory::SmallFeature,
            domain::GeometryIssueSeverity::Warning,
            "geometry.validation.smallEdge",
            domain::GeometryIssueRepairability::NeedsConfirmation,
            entity.id,
            length});
        }
      }
      const double tol = BRep_Tool::Tolerance(edge);
      if (std::isfinite(tol) && tol > kExcessiveToleranceMm)
      {
        issues.push_back({
          newIssueUuid(), "GEO_EXCESSIVE_TOLERANCE",
          domain::GeometryIssueCategory::Tolerance,
          domain::GeometryIssueSeverity::Warning,
          "geometry.validation.excessiveTolerance",
          domain::GeometryIssueRepairability::SafeAutomatic,
          entity.id,
          tol});
      }
    }
    else if (entity.kind == domain::GeometryKind::Vertex && shape.ShapeType() == TopAbs_VERTEX)
    {
      const double tol = BRep_Tool::Tolerance(TopoDS::Vertex(shape));
      if (std::isfinite(tol) && tol > kExcessiveToleranceMm)
      {
        issues.push_back({
          newIssueUuid(), "GEO_EXCESSIVE_TOLERANCE",
          domain::GeometryIssueCategory::Tolerance,
          domain::GeometryIssueSeverity::Warning,
          "geometry.validation.excessiveTolerance",
          domain::GeometryIssueRepairability::SafeAutomatic,
          entity.id,
          tol});
      }
    }
  }
  catch (const Standard_Failure&)
  {
  }
}

void checkSolidSelfIntersection(const std::string& targetId,
                                const TopoDS_Shape& shape,
                                std::vector<domain::GeometryIssue>& issues)
{
  if (shape.IsNull() || shape.ShapeType() != TopAbs_SOLID)
  {
    return;
  }
  try
  {
    BRepAlgoAPI_Check checker;
    checker.SetData(shape, false, true);
    checker.SetRunParallel(false);
    checker.Perform();
    if (checker.HasErrors() || checker.IsValid())
    {
      return;
    }
    for (NCollection_List<BOPAlgo_CheckResult>::Iterator it(checker.Result());
         it.More(); it.Next())
    {
      if (it.Value().GetCheckStatus() == BOPAlgo_SelfIntersect)
      {
        issues.push_back({
          newIssueUuid(), "GEO_SELF_INTERSECTION",
          domain::GeometryIssueCategory::Intersection,
          domain::GeometryIssueSeverity::Error,
          "geometry.validation.selfIntersection",
          domain::GeometryIssueRepairability::None,
          targetId,
          std::nullopt,
          {targetId}});
        return;
      }
    }
  }
  catch (const Standard_Failure&)
  {
  }
}

struct Aabb
{
  double minX = 0.0;
  double minY = 0.0;
  double minZ = 0.0;
  double maxX = 0.0;
  double maxY = 0.0;
  double maxZ = 0.0;
  bool valid = false;

  double minCoord(int axis) const { return axis == 0 ? minX : (axis == 1 ? minY : minZ); }
  double maxCoord(int axis) const { return axis == 0 ? maxX : (axis == 1 ? maxY : maxZ); }
};

struct PlaneInfo
{
  gp_Pnt origin;
  gp_Dir normal;
};

struct SolidCheckEntry
{
  std::string id;
  TopoDS_Shape shape;
  Aabb bounds;
  Aabb tightBounds;
  bool isAxisAlignedBox = false;
  bool isFullSphere = false;
  gp_Pnt sphereCenter;
  double sphereRadius = 0.0;
  bool isPolyhedral = false;
  std::vector<gp_Pnt> vertices;
  std::vector<PlaneInfo> planarFaces;
};

using ShapeMap = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;

constexpr double kPi = 3.14159265358979323846;

SolidCheckEntry buildSolidCheckEntry(std::string id, const TopoDS_Shape& shape)
{
  SolidCheckEntry entry;
  entry.id = std::move(id);
  entry.shape = shape;

  try
  {
    Bnd_Box box;
    BRepBndLib::AddOptimal(shape, box, false, false);
    if (!box.IsVoid())
    {
      double x0 = 0.0, y0 = 0.0, z0 = 0.0, x1 = 0.0, y1 = 0.0, z1 = 0.0;
      box.Get(x0, y0, z0, x1, y1, z1);
      if (std::isfinite(x0) && std::isfinite(y0) && std::isfinite(z0)
          && std::isfinite(x1) && std::isfinite(y1) && std::isfinite(z1))
      {
        entry.bounds = {x0, y0, z0, x1, y1, z1, true};
        entry.tightBounds = entry.bounds;
      }
    }
  }
  catch (const Standard_Failure&)
  {
  }

  if (!entry.bounds.valid)
  {
    return entry;
  }

  try
  {
    ShapeMap shells;
    ShapeMap faces;
    ShapeMap edges;
    ShapeMap vertices;
    TopExp::MapShapes(shape, TopAbs_SHELL, shells);
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);

    bool allFacesPlanar = (faces.Extent() > 0);
    bool allFacesAxisAligned = allFacesPlanar;
    constexpr int kMaxCachedPlanes = 32;

    for (int i = 1; i <= faces.Extent(); ++i)
    {
      const TopoDS_Face face = TopoDS::Face(faces.FindKey(i));
      const BRepAdaptor_Surface surf(face, false);
      if (surf.GetType() == GeomAbs_Plane)
      {
        const gp_Pln pln = surf.Plane();
        gp_Dir normal = pln.Axis().Direction();
        if (face.Orientation() == TopAbs_REVERSED)
        {
          normal.Reverse();
        }
        const double maxAxisComp = std::max(
          {std::abs(normal.X()), std::abs(normal.Y()), std::abs(normal.Z())});
        if (maxAxisComp < 1.0 - 1.0e-12)
        {
          allFacesAxisAligned = false;
        }
        if (static_cast<int>(entry.planarFaces.size()) < kMaxCachedPlanes)
        {
          const gp_Pnt origin = pln.Location();
          bool duplicate = false;
          for (const auto& existing : entry.planarFaces)
          {
            if (std::abs(existing.normal.Dot(normal)) > 1.0 - 1.0e-12)
            {
              const double dist = std::abs(
                existing.normal.XYZ().Dot(origin.XYZ() - existing.origin.XYZ()));
              if (dist <= 1.0e-12)
              {
                duplicate = true;
                break;
              }
            }
          }
          if (!duplicate)
          {
            entry.planarFaces.push_back({origin, normal});
          }
        }
      }
      else
      {
        allFacesPlanar = false;
        allFacesAxisAligned = false;
      }
    }

    if (shells.Extent() == 1 && faces.Extent() == 1)
    {
      const TopoDS_Face face = TopoDS::Face(faces.FindKey(1));
      const BRepAdaptor_Surface surf(face, false);
      if (surf.GetType() == GeomAbs_Sphere)
      {
        const gp_Sphere sphere = surf.Sphere();
        const double radius = sphere.Radius();
        if (std::isfinite(radius) && radius > 0.0)
        {
          GProp_GProps props;
          BRepGProp::VolumeProperties(shape, props);
          const double actualVol = std::abs(props.Mass());
          const double expectedVol = (4.0 / 3.0) * kPi * radius * radius * radius;
          const gp_Pnt c = sphere.Location();
          const double bndTol = std::max(1.0e-5, 1.0e-5 * radius);
          if (std::isfinite(actualVol)
              && std::abs(actualVol - expectedVol) <= 1.0e-5 * std::max(1.0e-9, expectedVol)
              && std::abs((c.X() - radius) - entry.bounds.minX) <= bndTol
              && std::abs((c.X() + radius) - entry.bounds.maxX) <= bndTol
              && std::abs((c.Y() - radius) - entry.bounds.minY) <= bndTol
              && std::abs((c.Y() + radius) - entry.bounds.maxY) <= bndTol
              && std::abs((c.Z() - radius) - entry.bounds.minZ) <= bndTol
              && std::abs((c.Z() + radius) - entry.bounds.maxZ) <= bndTol)
          {
            entry.isFullSphere = true;
            entry.sphereCenter = c;
            entry.sphereRadius = radius;
            entry.tightBounds = {
              c.X() - radius, c.Y() - radius, c.Z() - radius,
              c.X() + radius, c.Y() + radius, c.Z() + radius, true};
          }
        }
      }
    }

    if (allFacesPlanar && edges.Extent() > 0 && vertices.Extent() > 0)
    {
      bool allEdgesLinear = true;
      for (int i = 1; i <= edges.Extent(); ++i)
      {
        const TopoDS_Edge edge = TopoDS::Edge(edges.FindKey(i));
        if (BRep_Tool::Degenerated(edge))
        {
          allEdgesLinear = false;
          break;
        }
        const BRepAdaptor_Curve curve(edge);
        if (curve.GetType() != GeomAbs_Line)
        {
          allEdgesLinear = false;
          break;
        }
      }

      if (allEdgesLinear)
      {
        entry.isPolyhedral = true;
        double vx0 = std::numeric_limits<double>::infinity();
        double vy0 = std::numeric_limits<double>::infinity();
        double vz0 = std::numeric_limits<double>::infinity();
        double vx1 = -std::numeric_limits<double>::infinity();
        double vy1 = -std::numeric_limits<double>::infinity();
        double vz1 = -std::numeric_limits<double>::infinity();
        constexpr int kMaxCachedVertices = 64;
        if (vertices.Extent() <= kMaxCachedVertices)
        {
          entry.vertices.reserve(static_cast<std::size_t>(vertices.Extent()));
        }
        for (int i = 1; i <= vertices.Extent(); ++i)
        {
          const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(vertices.FindKey(i)));
          vx0 = std::min(vx0, p.X());
          vy0 = std::min(vy0, p.Y());
          vz0 = std::min(vz0, p.Z());
          vx1 = std::max(vx1, p.X());
          vy1 = std::max(vy1, p.Y());
          vz1 = std::max(vz1, p.Z());
          if (vertices.Extent() <= kMaxCachedVertices)
          {
            entry.vertices.push_back(p);
          }
        }
        if (std::isfinite(vx0) && std::isfinite(vx1))
        {
          entry.tightBounds = {vx0, vy0, vz0, vx1, vy1, vz1, true};
        }

        if (allFacesAxisAligned && shells.Extent() == 1 && faces.Extent() == 6
            && edges.Extent() == 12 && entry.vertices.size() == 8)
        {
          const double dx = vx1 - vx0;
          const double dy = vy1 - vy0;
          const double dz = vz1 - vz0;
          if (dx > 0.0 && dy > 0.0 && dz > 0.0)
          {
            const double cornerTol = 1.0e-12 * std::max({1.0, dx, dy, dz});
            unsigned cornerMask = 0;
            bool allMatchCorners = true;
            for (const gp_Pnt& p : entry.vertices)
            {
              const int bx = std::abs(p.X() - vx0) <= cornerTol
                ? 0 : (std::abs(p.X() - vx1) <= cornerTol ? 1 : -1);
              const int by = std::abs(p.Y() - vy0) <= cornerTol
                ? 0 : (std::abs(p.Y() - vy1) <= cornerTol ? 1 : -1);
              const int bz = std::abs(p.Z() - vz0) <= cornerTol
                ? 0 : (std::abs(p.Z() - vz1) <= cornerTol ? 1 : -1);
              if (bx < 0 || by < 0 || bz < 0)
              {
                allMatchCorners = false;
                break;
              }
              cornerMask |= (1u << static_cast<unsigned>(bx | (by << 1) | (bz << 2)));
            }
            if (allMatchCorners && cornerMask == 0xFFu)
            {
              GProp_GProps props;
              BRepGProp::VolumeProperties(shape, props);
              const double actualVol = std::abs(props.Mass());
              const double boxVol = dx * dy * dz;
              if (std::isfinite(actualVol)
                  && std::abs(actualVol - boxVol) <= 1.0e-6 * std::max(1.0, boxVol))
              {
                entry.isAxisAlignedBox = true;
              }
            }
          }
        }
      }
    }
  }
  catch (const Standard_Failure&)
  {
  }

  return entry;
}

double aabbDistanceSquared(const Aabb& a, const Aabb& b)
{
  const double dx = std::max({0.0, a.minX - b.maxX, b.minX - a.maxX});
  const double dy = std::max({0.0, a.minY - b.maxY, b.minY - a.maxY});
  const double dz = std::max({0.0, a.minZ - b.maxZ, b.minZ - a.maxZ});
  return dx * dx + dy * dy + dz * dz;
}

double aabbOverlapVolumeUpperBound(const Aabb& a, const Aabb& b, double& maxCrossArea)
{
  const double ox = std::min(a.maxX, b.maxX) - std::max(a.minX, b.minX);
  const double oy = std::min(a.maxY, b.maxY) - std::max(a.minY, b.minY);
  const double oz = std::min(a.maxZ, b.maxZ) - std::max(a.minZ, b.minZ);
  if (ox <= 0.0 || oy <= 0.0 || oz <= 0.0)
  {
    maxCrossArea = 0.0;
    return 0.0;
  }
  maxCrossArea = std::max({ox * oy, oy * oz, oz * ox});
  return ox * oy * oz;
}

void projectSolidOntoPlaneNormal(const SolidCheckEntry& s,
                                 const gp_Pnt& origin,
                                 const gp_Dir& normal,
                                 double& outMin,
                                 double& outMax)
{
  if (s.isFullSphere)
  {
    const double centerProj = normal.XYZ().Dot(s.sphereCenter.XYZ() - origin.XYZ());
    outMin = centerProj - s.sphereRadius;
    outMax = centerProj + s.sphereRadius;
    return;
  }
  if (s.isPolyhedral && !s.vertices.empty())
  {
    outMin = std::numeric_limits<double>::infinity();
    outMax = -std::numeric_limits<double>::infinity();
    for (const gp_Pnt& v : s.vertices)
    {
      const double d = normal.XYZ().Dot(v.XYZ() - origin.XYZ());
      outMin = std::min(outMin, d);
      outMax = std::max(outMax, d);
    }
    return;
  }
  const double nx = normal.X();
  const double ny = normal.Y();
  const double nz = normal.Z();
  const double originDot = nx * origin.X() + ny * origin.Y() + nz * origin.Z();
  outMax = nx * (nx >= 0.0 ? s.bounds.maxX : s.bounds.minX)
         + ny * (ny >= 0.0 ? s.bounds.maxY : s.bounds.minY)
         + nz * (nz >= 0.0 ? s.bounds.maxZ : s.bounds.minZ) - originDot;
  outMin = nx * (nx >= 0.0 ? s.bounds.minX : s.bounds.maxX)
         + ny * (ny >= 0.0 ? s.bounds.minY : s.bounds.maxY)
         + nz * (nz >= 0.0 ? s.bounds.minZ : s.bounds.maxZ) - originDot;
}

bool provenNonOverlappingBySeparatingPlane(const SolidCheckEntry& a,
                                           const SolidCheckEntry& b,
                                           double maxCrossArea)
{
  auto checkPlanes = [&](const std::vector<PlaneInfo>& planes) -> bool {
    for (const PlaneInfo& plane : planes)
    {
      double aMin = 0.0, aMax = 0.0, bMin = 0.0, bMax = 0.0;
      projectSolidOntoPlaneNormal(a, plane.origin, plane.normal, aMin, aMax);
      projectSolidOntoPlaneNormal(b, plane.origin, plane.normal, bMin, bMax);
      const double penetration = std::min(aMax - bMin, bMax - aMin);
      if (penetration <= 0.0 || (penetration * maxCrossArea) <= kOverlapVolumeThresholdMm3)
      {
        return true;
      }
    }
    return false;
  };
  return checkPlanes(a.planarFaces) || checkPlanes(b.planarFaces);
}

void appendGapIssue(const SolidCheckEntry& a,
                    const SolidCheckEntry& b,
                    double gap,
                    std::vector<domain::GeometryIssue>& issues)
{
  issues.push_back({
    newIssueUuid(), "GEO_INTERFACE_GAP",
    domain::GeometryIssueCategory::Intersection,
    domain::GeometryIssueSeverity::Warning,
    "geometry.validation.interfaceGap",
    domain::GeometryIssueRepairability::NeedsConfirmation,
    a.id,
    gap,
    {a.id, b.id}});
}

void appendOverlapIssue(const SolidCheckEntry& a,
                        const SolidCheckEntry& b,
                        double overlapVolume,
                        std::vector<domain::GeometryIssue>& issues)
{
  issues.push_back({
    newIssueUuid(), "GEO_SOLID_OVERLAP",
    domain::GeometryIssueCategory::Intersection,
    domain::GeometryIssueSeverity::Error,
    "geometry.validation.solidOverlap",
    domain::GeometryIssueRepairability::NeedsConfirmation,
    a.id,
    overlapVolume,
    {a.id, b.id}});
}

void checkBooleanOverlap(const SolidCheckEntry& a,
                         const SolidCheckEntry& b,
                         std::vector<domain::GeometryIssue>& issues)
{
  BRepAlgoAPI_Common common(a.shape, b.shape);
  common.SetNonDestructive(true);
  common.SetRunParallel(false);
  common.Build();
  if (!common.IsDone() || common.HasErrors())
  {
    return;
  }
  const TopoDS_Shape commonShape = common.Shape();
  if (commonShape.IsNull())
  {
    return;
  }
  TopExp_Explorer solidExplorer(commonShape, TopAbs_SOLID);
  if (!solidExplorer.More())
  {
    return;
  }
  GProp_GProps props;
  BRepGProp::VolumeProperties(commonShape, props);
  const double overlapVolume = std::abs(props.Mass());
  if (std::isfinite(overlapVolume) && overlapVolume > kOverlapVolumeThresholdMm3)
  {
    appendOverlapIssue(a, b, overlapVolume, issues);
  }
}

void checkSolidPairs(const std::vector<SolidCheckEntry>& solids,
                     std::vector<domain::GeometryIssue>& issues)
{
  std::vector<std::size_t> validIndices;
  validIndices.reserve(solids.size());
  std::array<double, 3> minCenter{
    std::numeric_limits<double>::infinity(),
    std::numeric_limits<double>::infinity(),
    std::numeric_limits<double>::infinity()};
  std::array<double, 3> maxCenter{
    -std::numeric_limits<double>::infinity(),
    -std::numeric_limits<double>::infinity(),
    -std::numeric_limits<double>::infinity()};

  for (std::size_t i = 0; i < solids.size(); ++i)
  {
    if (!solids[i].bounds.valid)
    {
      continue;
    }
    validIndices.push_back(i);
    const Aabb& b = solids[i].bounds;
    const double cx = 0.5 * (b.minX + b.maxX);
    const double cy = 0.5 * (b.minY + b.maxY);
    const double cz = 0.5 * (b.minZ + b.maxZ);
    minCenter[0] = std::min(minCenter[0], cx);
    minCenter[1] = std::min(minCenter[1], cy);
    minCenter[2] = std::min(minCenter[2], cz);
    maxCenter[0] = std::max(maxCenter[0], cx);
    maxCenter[1] = std::max(maxCenter[1], cy);
    maxCenter[2] = std::max(maxCenter[2], cz);
  }

  if (validIndices.size() < 2)
  {
    return;
  }

  // Sweep-and-Prune along the axis of maximum spatial spread.
  int sweepAxis = 0;
  const double spanX = maxCenter[0] - minCenter[0];
  const double spanY = maxCenter[1] - minCenter[1];
  const double spanZ = maxCenter[2] - minCenter[2];
  if (spanY >= spanX && spanY >= spanZ)
  {
    sweepAxis = 1;
  }
  else if (spanZ >= spanX && spanZ >= spanY)
  {
    sweepAxis = 2;
  }
  const int axis1 = (sweepAxis + 1) % 3;
  const int axis2 = (sweepAxis + 2) % 3;

  std::sort(validIndices.begin(), validIndices.end(),
    [&](std::size_t lhs, std::size_t rhs) {
      const double aMin = solids[lhs].bounds.minCoord(sweepAxis);
      const double bMin = solids[rhs].bounds.minCoord(sweepAxis);
      return aMin != bMin ? aMin < bMin : lhs < rhs;
    });

  std::vector<std::pair<std::size_t, std::size_t>> candidates;
  const double maxGapSq = kInterfaceGapThresholdMm * kInterfaceGapThresholdMm;
  for (std::size_t aPos = 0; aPos < validIndices.size(); ++aPos)
  {
    const std::size_t i = validIndices[aPos];
    const Aabb& bi = solids[i].bounds;
    const double limit = bi.maxCoord(sweepAxis) + kInterfaceGapThresholdMm;
    for (std::size_t bPos = aPos + 1; bPos < validIndices.size(); ++bPos)
    {
      const std::size_t j = validIndices[bPos];
      const Aabb& bj = solids[j].bounds;
      if (bj.minCoord(sweepAxis) > limit)
      {
        break;
      }
      if (bi.maxCoord(axis1) + kInterfaceGapThresholdMm < bj.minCoord(axis1)
          || bj.maxCoord(axis1) + kInterfaceGapThresholdMm < bi.minCoord(axis1)
          || bi.maxCoord(axis2) + kInterfaceGapThresholdMm < bj.minCoord(axis2)
          || bj.maxCoord(axis2) + kInterfaceGapThresholdMm < bi.minCoord(axis2))
      {
        continue;
      }
      if (aabbDistanceSquared(solids[i].tightBounds, solids[j].tightBounds) > maxGapSq)
      {
        continue;
      }
      candidates.emplace_back(std::min(i, j), std::max(i, j));
    }
  }

  std::sort(candidates.begin(), candidates.end());

  for (const auto& [i, j] : candidates)
  {
    const SolidCheckEntry& a = solids[i];
    const SolidCheckEntry& b = solids[j];

    try
    {
      // Analytic fast path 1: Axis-aligned Box vs Axis-aligned Box.
      if (a.isAxisAlignedBox && b.isAxisAlignedBox)
      {
        const double gap = std::sqrt(aabbDistanceSquared(a.tightBounds, b.tightBounds));
        if (gap > kInterfaceGapThresholdMm)
        {
          continue;
        }
        if (gap > kTouchingDistanceToleranceMm)
        {
          appendGapIssue(a, b, gap, issues);
          continue;
        }
        double crossArea = 0.0;
        const double overlapVol = aabbOverlapVolumeUpperBound(a.tightBounds, b.tightBounds, crossArea);
        if (overlapVol > kOverlapVolumeThresholdMm3)
        {
          appendOverlapIssue(a, b, overlapVol, issues);
        }
        continue;
      }

      // Analytic fast path 2: Full Sphere vs Full Sphere (e.g., BGA solder ball array).
      if (a.isFullSphere && b.isFullSphere)
      {
        const double gap =
          a.sphereCenter.Distance(b.sphereCenter) - a.sphereRadius - b.sphereRadius;
        if (gap > kInterfaceGapThresholdMm)
        {
          continue;
        }
        if (gap > kTouchingDistanceToleranceMm)
        {
          appendGapIssue(a, b, gap, issues);
          continue;
        }
        if (gap >= 0.0)
        {
          continue;
        }
        checkBooleanOverlap(a, b, issues);
        continue;
      }

      // Analytic fast path 3: Full Sphere vs Axis-aligned Box (e.g., BGA solder ball on substrate/die).
      if ((a.isFullSphere && b.isAxisAlignedBox) || (b.isFullSphere && a.isAxisAlignedBox))
      {
        const SolidCheckEntry& sphere = a.isFullSphere ? a : b;
        const SolidCheckEntry& box = a.isAxisAlignedBox ? a : b;
        const gp_Pnt& c = sphere.sphereCenter;
        const double qx = std::clamp(c.X(), box.tightBounds.minX, box.tightBounds.maxX);
        const double qy = std::clamp(c.Y(), box.tightBounds.minY, box.tightBounds.maxY);
        const double qz = std::clamp(c.Z(), box.tightBounds.minZ, box.tightBounds.maxZ);
        const double dx = c.X() - qx;
        const double dy = c.Y() - qy;
        const double dz = c.Z() - qz;
        const double distToBox = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (distToBox > 0.0)
        {
          const double gap = distToBox - sphere.sphereRadius;
          if (gap > kInterfaceGapThresholdMm)
          {
            continue;
          }
          if (gap > kTouchingDistanceToleranceMm)
          {
            appendGapIssue(a, b, gap, issues);
            continue;
          }
          if (gap >= 0.0)
          {
            continue;
          }
          const double depth = -gap;
          if (depth < 2.0 * sphere.sphereRadius)
          {
            const double capVol =
              kPi * depth * depth * (sphere.sphereRadius - depth / 3.0);
            if (capVol <= kOverlapVolumeThresholdMm3)
            {
              continue;
            }
          }
        }
        checkBooleanOverlap(a, b, issues);
        continue;
      }

      // General B-Rep distance check with tight-AABB & separating-plane overlap pruning.
      BRepExtrema_DistShapeShape dist(a.shape, b.shape, kTouchingDistanceToleranceMm);
      if (!dist.IsDone())
      {
        continue;
      }
      const double gap = dist.Value();
      if (!std::isfinite(gap))
      {
        continue;
      }
      if (gap > kTouchingDistanceToleranceMm && gap <= kInterfaceGapThresholdMm)
      {
        appendGapIssue(a, b, gap, issues);
        continue;
      }
      if (gap <= kTouchingDistanceToleranceMm)
      {
        double maxCrossArea = 0.0;
        const double aabbVolUpper =
          aabbOverlapVolumeUpperBound(a.tightBounds, b.tightBounds, maxCrossArea);
        if (aabbVolUpper <= kOverlapVolumeThresholdMm3)
        {
          continue;
        }
        if (provenNonOverlappingBySeparatingPlane(a, b, maxCrossArea))
        {
          continue;
        }
        checkBooleanOverlap(a, b, issues);
      }
    }
    catch (const Standard_Failure&)
    {
    }
  }
}
}

OccGeometryValidationService::OccGeometryValidationService(
  std::shared_ptr<const OccGeometryRepository> repository)
  : repository_(std::move(repository))
{
}

domain::SolidBrepCheckResult OccGeometryValidationService::checkSolidBrep(
  domain::GeometryRevision revision, const std::string& targetId) const
{
  using domain::SolidBrepCheckStatus;
  if (revision == 0 || targetId.empty())
  {
    return {revision, targetId, SolidBrepCheckStatus::InvalidRequest};
  }
  if (!repository_)
  {
    return {revision, targetId};
  }

  const auto target = repository_->lookupTopologyShape(revision, targetId);
  if (target.status == OccShapeLookupStatus::RevisionMismatch)
  {
    return {revision, targetId, SolidBrepCheckStatus::RevisionMismatch};
  }
  if (target.status == OccShapeLookupStatus::NotFound)
  {
    return {revision, targetId, SolidBrepCheckStatus::TargetNotFound};
  }
  return checkShape(revision, targetId, target.shape);
}

domain::GeometryValidationReport OccGeometryValidationService::checkDocumentBrep(
  domain::GeometryRevision revision) const
{
  using domain::GeometryValidationReportStatus;
  domain::GeometryValidationReport report{revision};
  if (revision == 0)
  {
    report.status = GeometryValidationReportStatus::InvalidRequest;
    return report;
  }
  if (!repository_)
  {
    return report;
  }

  const auto snapshot = repository_->topologySnapshot(revision);
  if (snapshot.status == OccShapeLookupStatus::RevisionMismatch)
  {
    report.status = GeometryValidationReportStatus::RevisionMismatch;
    return report;
  }
  if (snapshot.status != OccShapeLookupStatus::Found)
  {
    return report;
  }

  for (const auto& warning : snapshot.document.scaleWarnings)
  {
    if (warning == "ABNORMAL_SCALE_LARGE" || warning == "ABNORMAL_SCALE_SMALL"
        || warning == "ABNORMAL_UNIT_SCALE")
    {
      report.issues.push_back({
        newIssueUuid(), "GEO_ABNORMAL_SCALE",
        domain::GeometryIssueCategory::Scale,
        domain::GeometryIssueSeverity::Warning,
        "geometry.validation.abnormalScale",
        domain::GeometryIssueRepairability::None,
        {},
        std::nullopt});
    }
  }

  std::vector<SolidCheckEntry> solids;
  for (const auto& entity : snapshot.document.entities)
  {
    const auto shape = snapshot.topologyShapes.find(entity.id);
    if (entity.kind == domain::GeometryKind::Solid)
    {
      if (shape == snapshot.topologyShapes.end())
      {
        report.solidChecks.push_back({revision, entity.id, domain::SolidBrepCheckStatus::TargetNotFound});
        continue;
      }
      auto solidCheck = checkShape(revision, entity.id, shape->second);
      if (solidCheck.issue)
      {
        report.issues.push_back(*solidCheck.issue);
      }
      if (!shape->second.IsNull() && shape->second.ShapeType() == TopAbs_SOLID)
      {
        checkSolidSelfIntersection(entity.id, shape->second, report.issues);
        if (solidCheck.status == domain::SolidBrepCheckStatus::Valid)
        {
          solids.push_back(buildSolidCheckEntry(entity.id, shape->second));
        }
      }
      report.solidChecks.push_back(std::move(solidCheck));
    }
    else if (shape != snapshot.topologyShapes.end())
    {
      inspectEntityIssues(entity, shape->second, report.issues);
    }
  }
  checkSolidPairs(solids, report.issues);
  report.status = GeometryValidationReportStatus::Completed;
  return report;
}
}
