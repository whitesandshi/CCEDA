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
#include <OSD_Parallel.hxx>
#include <Poly_Triangle.hxx>
#include <Poly_Triangulation.hxx>
#include <QUuid>
#include <Standard_Failure.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Dir.hxx>
#include <gp_Pln.hxx>
#include <gp_Pnt.hxx>
#include <gp_Sphere.hxx>
#include <gp_Vec.hxx>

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
constexpr std::size_t kMaxFacesForAutomaticBopCheck = 512;
constexpr std::size_t kMaxFreeformFacesForAutomaticBopCheck = 24;
constexpr std::size_t kMaxBsplinePolesForAutomaticBopCheck = 512;
constexpr std::size_t kMaxBsplineAxisPolesForAutomaticBopCheck = 32;

std::string newIssueUuid()
{
  return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

bool isRepairableInvalidSolid(const TopoDS_Shape& shape)
{
  if (shape.IsNull() || shape.ShapeType() != TopAbs_SOLID)
  {
    return false;
  }
  try
  {
    ShapeAncestors edgeFaces;
    TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
    if (edgeFaces.IsEmpty())
    {
      return false;
    }
    for (int i = 1; i <= edgeFaces.Extent(); ++i)
    {
      const TopoDS_Edge edge = TopoDS::Edge(edgeFaces.FindKey(i));
      if (!BRep_Tool::Degenerated(edge) && edgeFaces.FindFromIndex(i).Extent() == 1)
      {
        return false;
      }
    }
    return true;
  }
  catch (const Standard_Failure&)
  {
    return false;
  }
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
    if (BRepCheck_Analyzer(shape, true, true).IsValid())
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
    isRepairableInvalidSolid(shape)
      ? domain::GeometryIssueRepairability::NeedsConfirmation
      : domain::GeometryIssueRepairability::None,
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
      bool clearlyLargeFace = false;
      TopLoc_Location faceLoc;
      const occ::handle<Poly_Triangulation> tri = BRep_Tool::Triangulation(face, faceLoc);
      if (!tri.IsNull() && tri->NbTriangles() > 0)
      {
        const double scale = faceLoc.IsIdentity() ? 1.0 : std::abs(faceLoc.Transformation().ScaleFactor());
        const double areaScale = scale * scale;
        double triArea = 0.0;
        const double safeSkipArea = 100.0 * kSmallFaceThresholdMm2;
        const int nTri = tri->NbTriangles();
        for (int ti = 1; ti <= nTri; ++ti)
        {
          int n1 = 0, n2 = 0, n3 = 0;
          tri->Triangle(ti).Get(n1, n2, n3);
          const gp_Pnt p1 = tri->Node(n1);
          const gp_Pnt p2 = tri->Node(n2);
          const gp_Pnt p3 = tri->Node(n3);
          const gp_Vec v12(p1, p2);
          const gp_Vec v13(p1, p3);
          triArea += 0.5 * v12.CrossMagnitude(v13) * areaScale;
          if (triArea > safeSkipArea)
          {
            clearlyLargeFace = true;
            break;
          }
        }
      }
      if (!clearlyLargeFace)
      {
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
        // Exact triangle-inequality lower bound: arc length >= straight-line chord between distinct endpoints.
        TopoDS_Vertex vFirst;
        TopoDS_Vertex vLast;
        TopExp::Vertices(edge, vFirst, vLast);
        bool clearlyLongEdge = false;
        if (!vFirst.IsNull() && !vLast.IsNull() && !vFirst.IsSame(vLast))
        {
          const double chord = BRep_Tool::Pnt(vFirst).Distance(BRep_Tool::Pnt(vLast));
          if (std::isfinite(chord) && chord >= kSmallEdgeThresholdMm)
          {
            clearlyLongEdge = true;
          }
        }
        if (!clearlyLongEdge)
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

bool solidExceedsAutoBopBudget(const TopoDS_Shape& shape,
                               std::size_t knownFaceCount,
                               std::size_t& outMetricValue)
{
  if (knownFaceCount > kMaxFacesForAutomaticBopCheck)
  {
    outMetricValue = knownFaceCount;
    return true;
  }
  std::size_t faceCount = 0;
  std::size_t freeformFaces = 0;
  std::size_t totalPoles = 0;
  try
  {
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next())
    {
      if (++faceCount > kMaxFacesForAutomaticBopCheck)
      {
        outMetricValue = faceCount;
        return true;
      }
      const BRepAdaptor_Surface surf(TopoDS::Face(ex.Current()), false);
      const GeomAbs_SurfaceType st = surf.GetType();
      if (st == GeomAbs_BSplineSurface || st == GeomAbs_BezierSurface)
      {
        ++freeformFaces;
        const int nu = std::max(0, surf.NbUPoles());
        const int nv = std::max(0, surf.NbVPoles());
        totalPoles += static_cast<std::size_t>(nu) * static_cast<std::size_t>(nv);
        if (static_cast<std::size_t>(nu) > kMaxBsplineAxisPolesForAutomaticBopCheck
            || static_cast<std::size_t>(nv) > kMaxBsplineAxisPolesForAutomaticBopCheck)
        {
          outMetricValue = static_cast<std::size_t>(std::max(nu, nv));
          return true;
        }
        if (freeformFaces > kMaxFreeformFacesForAutomaticBopCheck
            || totalPoles > kMaxBsplinePolesForAutomaticBopCheck)
        {
          outMetricValue = totalPoles > kMaxBsplinePolesForAutomaticBopCheck ? totalPoles : freeformFaces;
          return true;
        }
      }
      else if (st == GeomAbs_OffsetSurface || st == GeomAbs_OtherSurface)
      {
        if (++freeformFaces > kMaxFreeformFacesForAutomaticBopCheck)
        {
          outMetricValue = freeformFaces;
          return true;
        }
      }
    }
  }
  catch (const Standard_Failure&)
  {
  }
  outMetricValue = faceCount;
  return false;
}

void checkSolidSelfIntersection(const std::string& targetId,
                                const TopoDS_Shape& shape,
                                std::size_t knownFaceCount,
                                bool runParallel,
                                bool& outExceedsBudget,
                                std::vector<domain::GeometryIssue>& issues)
{
  outExceedsBudget = false;
  if (shape.IsNull() || shape.ShapeType() != TopAbs_SOLID)
  {
    return;
  }
  std::size_t complexityMetric = 0;
  if (solidExceedsAutoBopBudget(shape, knownFaceCount, complexityMetric))
  {
    outExceedsBudget = true;
    issues.push_back({
      newIssueUuid(), "GEO_DEEP_CHECK_SKIPPED",
      domain::GeometryIssueCategory::Intersection,
      domain::GeometryIssueSeverity::Info,
      "geometry.validation.deepCheckSkipped",
      domain::GeometryIssueRepairability::None,
      targetId,
      static_cast<double>(complexityMetric),
      {targetId}});
    return;
  }
  try
  {
    BRepAlgoAPI_Check checker;
    checker.SetData(shape, false, true);
    checker.SetRunParallel(runParallel);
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
  std::size_t faceCount = 0;
  bool exceedsAutoBopBudget = false;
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

SolidCheckEntry buildSolidCheckEntry(std::string id, const TopoDS_Shape& shape, bool exceedsBudget)
{
  SolidCheckEntry entry;
  entry.id = std::move(id);
  entry.shape = shape;
  entry.exceedsAutoBopBudget = exceedsBudget;

  ShapeMap shells;
  ShapeMap faces;
  ShapeMap edges;
  ShapeMap vertices;
  try
  {
    TopExp::MapShapes(shape, TopAbs_SHELL, shells);
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
    entry.faceCount = static_cast<std::size_t>(faces.Extent());
  }
  catch (const Standard_Failure&)
  {
    return entry;
  }

  try
  {
    // Use triangulation-accelerated optimal bounds on complex or dense freeform solids
    // while keeping exact analytical bounds on simple primitives (boxes/spheres/cylinders).
    const bool useTriangulation = faces.Extent() > 32 || entry.exceedsAutoBopBudget;
    Bnd_Box box;
    BRepBndLib::AddOptimal(shape, box, useTriangulation, false);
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
                         bool runParallel,
                         std::vector<domain::GeometryIssue>& issues)
{
  BRepAlgoAPI_Common common(a.shape, b.shape);
  common.SetNonDestructive(true);
  common.SetRunParallel(runParallel);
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

  const auto evaluateCandidate = [&](std::size_t candIdx,
                                     bool innerParallel,
                                     std::vector<domain::GeometryIssue>& outIssues) {
    const auto [i, j] = candidates[candIdx];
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
          return;
        }
        if (gap > kTouchingDistanceToleranceMm)
        {
          appendGapIssue(a, b, gap, outIssues);
          return;
        }
        double crossArea = 0.0;
        const double overlapVol = aabbOverlapVolumeUpperBound(a.tightBounds, b.tightBounds, crossArea);
        if (overlapVol > kOverlapVolumeThresholdMm3)
        {
          appendOverlapIssue(a, b, overlapVol, outIssues);
        }
        return;
      }

      // Analytic fast path 2: Full Sphere vs Full Sphere (e.g., BGA solder ball array).
      if (a.isFullSphere && b.isFullSphere)
      {
        const double gap =
          a.sphereCenter.Distance(b.sphereCenter) - a.sphereRadius - b.sphereRadius;
        if (gap > kInterfaceGapThresholdMm)
        {
          return;
        }
        if (gap > kTouchingDistanceToleranceMm)
        {
          appendGapIssue(a, b, gap, outIssues);
          return;
        }
        if (gap >= 0.0)
        {
          return;
        }
        checkBooleanOverlap(a, b, innerParallel, outIssues);
        return;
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
            return;
          }
          if (gap > kTouchingDistanceToleranceMm)
          {
            appendGapIssue(a, b, gap, outIssues);
            return;
          }
          if (gap >= 0.0)
          {
            return;
          }
          const double depth = -gap;
          if (depth < 2.0 * sphere.sphereRadius)
          {
            const double capVol =
              kPi * depth * depth * (sphere.sphereRadius - depth / 3.0);
            if (capVol <= kOverlapVolumeThresholdMm3)
            {
              return;
            }
          }
        }
        checkBooleanOverlap(a, b, innerParallel, outIssues);
        return;
      }

      // Skip O(F^2) general B-Rep pairwise extrema/boolean checks on very high-face-count
      // or dense freeform B-Spline solids and emit an explicit Info diagnostic.
      if (a.exceedsAutoBopBudget || b.exceedsAutoBopBudget
          || a.faceCount > kMaxFacesForAutomaticBopCheck
          || b.faceCount > kMaxFacesForAutomaticBopCheck)
      {
        outIssues.push_back({
          newIssueUuid(), "GEO_DEEP_CHECK_SKIPPED",
          domain::GeometryIssueCategory::Intersection,
          domain::GeometryIssueSeverity::Info,
          "geometry.validation.deepCheckSkipped",
          domain::GeometryIssueRepairability::None,
          a.id,
          static_cast<double>(std::max(a.faceCount, b.faceCount)),
          {a.id, b.id}});
        return;
      }

      // General B-Rep distance check with tight-AABB & separating-plane overlap pruning.
      BRepExtrema_DistShapeShape dist(a.shape, b.shape, kTouchingDistanceToleranceMm);
      if (!dist.IsDone())
      {
        return;
      }
      const double gap = dist.Value();
      if (!std::isfinite(gap))
      {
        return;
      }
      if (gap > kTouchingDistanceToleranceMm && gap <= kInterfaceGapThresholdMm)
      {
        appendGapIssue(a, b, gap, outIssues);
        return;
      }
      if (gap <= kTouchingDistanceToleranceMm)
      {
        double maxCrossArea = 0.0;
        const double aabbVolUpper =
          aabbOverlapVolumeUpperBound(a.tightBounds, b.tightBounds, maxCrossArea);
        if (aabbVolUpper <= kOverlapVolumeThresholdMm3)
        {
          return;
        }
        if (provenNonOverlappingBySeparatingPlane(a, b, maxCrossArea))
        {
          return;
        }
        checkBooleanOverlap(a, b, innerParallel, outIssues);
      }
    }
    catch (const Standard_Failure&)
    {
    }
  };

  if (candidates.size() > 1)
  {
    std::vector<std::vector<domain::GeometryIssue>> perCandidateIssues(candidates.size());
    OSD_Parallel::For(0, static_cast<int>(candidates.size()), [&](int idx) {
      evaluateCandidate(static_cast<std::size_t>(idx), false,
                        perCandidateIssues[static_cast<std::size_t>(idx)]);
    });
    for (auto& bucket : perCandidateIssues)
    {
      for (auto& issue : bucket)
      {
        issues.push_back(std::move(issue));
      }
    }
  }
  else if (candidates.size() == 1)
  {
    evaluateCandidate(0, true, issues);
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
  if (snapshot.status != OccShapeLookupStatus::Found || !snapshot.document || !snapshot.topologyShapes)
  {
    return report;
  }

  const auto& document = *snapshot.document;
  const auto& topologyShapes = *snapshot.topologyShapes;

  for (const auto& warning : document.scaleWarnings)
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

  struct SolidWorkItem
  {
    std::size_t entityIndex = 0;
    bool found = false;
    TopoDS_Shape shape;
  };
  struct SolidWorkOutput
  {
    domain::SolidBrepCheckResult check;
    std::vector<domain::GeometryIssue> issues;
    std::optional<SolidCheckEntry> entry;
  };
  struct NonSolidWorkItem
  {
    std::size_t entityIndex = 0;
    TopoDS_Shape shape;
  };

  std::vector<SolidWorkItem> solidItems;
  std::vector<NonSolidWorkItem> nonSolidItems;
  nonSolidItems.reserve(document.entities.size());

  for (std::size_t idx = 0; idx < document.entities.size(); ++idx)
  {
    const auto& entity = document.entities[idx];
    const auto shapeIt = topologyShapes.find(entity.id);
    if (entity.kind == domain::GeometryKind::Solid)
    {
      if (shapeIt == topologyShapes.end())
      {
        solidItems.push_back({idx, false, {}});
      }
      else
      {
        solidItems.push_back({idx, true, shapeIt->second});
      }
    }
    else if (shapeIt != topologyShapes.end()
             && (entity.kind == domain::GeometryKind::Shell
                 || entity.kind == domain::GeometryKind::Face
                 || entity.kind == domain::GeometryKind::Edge
                 || entity.kind == domain::GeometryKind::Vertex))
    {
      nonSolidItems.push_back({idx, shapeIt->second});
    }
  }

  const bool reusePrecheckedValidity = snapshot.precheckedSolidValidity;
  const bool outerParallelSolids = solidItems.size() > 1;
  std::vector<SolidWorkOutput> solidOutputs(solidItems.size());
  const auto processSolidItem = [&](std::size_t i) {
    const SolidWorkItem& item = solidItems[i];
    const domain::GeometryEntity& entity = document.entities[item.entityIndex];
    SolidWorkOutput& out = solidOutputs[i];
    if (!item.found)
    {
      out.check = {revision, entity.id, domain::SolidBrepCheckStatus::TargetNotFound};
      return;
    }

    if (reusePrecheckedValidity && !item.shape.IsNull()
        && item.shape.ShapeType() == TopAbs_SOLID)
    {
      out.check = {revision, entity.id,
        entity.valid ? domain::SolidBrepCheckStatus::Valid
                     : domain::SolidBrepCheckStatus::Invalid};
      if (!entity.valid)
      {
        out.check.issue = domain::GeometryIssue{
          newIssueUuid(),
          "GEO_INVALID_BREP",
          domain::GeometryIssueCategory::Validity,
          domain::GeometryIssueSeverity::Error,
          "geometry.validation.invalidBrep",
          isRepairableInvalidSolid(item.shape)
            ? domain::GeometryIssueRepairability::NeedsConfirmation
            : domain::GeometryIssueRepairability::None,
          entity.id,
          std::nullopt};
      }
    }
    else
    {
      out.check = checkShape(revision, entity.id, item.shape);
    }

    if (out.check.issue)
    {
      out.issues.push_back(*out.check.issue);
    }
    if (!item.shape.IsNull() && item.shape.ShapeType() == TopAbs_SOLID)
    {
      bool exceedsBudget = false;
      checkSolidSelfIntersection(entity.id, item.shape, entity.faceCount,
                                 !outerParallelSolids, exceedsBudget, out.issues);
      if (out.check.status == domain::SolidBrepCheckStatus::Valid)
      {
        out.entry = buildSolidCheckEntry(entity.id, item.shape, exceedsBudget);
      }
    }
  };

  if (solidItems.size() > 1)
  {
    OSD_Parallel::For(0, static_cast<int>(solidItems.size()), [&](int idx) {
      processSolidItem(static_cast<std::size_t>(idx));
    });
  }
  else if (solidItems.size() == 1)
  {
    processSolidItem(0);
  }

  // Inspect Shell/Face/Edge/Vertex issues in parallel chunks while preserving document order.
  constexpr std::size_t kChunkSize = 1024;
  const std::size_t numChunks = (nonSolidItems.size() + kChunkSize - 1) / kChunkSize;
  std::vector<std::vector<domain::GeometryIssue>> nonSolidChunkIssues(numChunks);
  if (numChunks > 1)
  {
    OSD_Parallel::For(0, static_cast<int>(numChunks), [&](int chunkIdx) {
      const std::size_t begin = static_cast<std::size_t>(chunkIdx) * kChunkSize;
      const std::size_t end = std::min(begin + kChunkSize, nonSolidItems.size());
      auto& bucket = nonSolidChunkIssues[static_cast<std::size_t>(chunkIdx)];
      for (std::size_t k = begin; k < end; ++k)
      {
        const auto& item = nonSolidItems[k];
        inspectEntityIssues(document.entities[item.entityIndex], item.shape, bucket);
      }
    });
  }
  else if (numChunks == 1)
  {
    auto& bucket = nonSolidChunkIssues[0];
    for (const auto& item : nonSolidItems)
    {
      inspectEntityIssues(document.entities[item.entityIndex], item.shape, bucket);
    }
  }

  // Merge solid checks, valid solids, and all issues deterministically.
  std::vector<SolidCheckEntry> solids;
  solids.reserve(solidItems.size());
  report.solidChecks.reserve(solidItems.size());
  for (auto& out : solidOutputs)
  {
    for (auto& issue : out.issues)
    {
      report.issues.push_back(std::move(issue));
    }
    if (out.entry)
    {
      solids.push_back(std::move(*out.entry));
    }
    report.solidChecks.push_back(std::move(out.check));
  }
  for (auto& bucket : nonSolidChunkIssues)
  {
    for (auto& issue : bucket)
    {
      report.issues.push_back(std::move(issue));
    }
  }

  checkSolidPairs(solids, report.issues);
  report.status = GeometryValidationReportStatus::Completed;
  return report;
}
}
