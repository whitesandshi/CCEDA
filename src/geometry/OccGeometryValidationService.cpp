#include "geometry/OccGeometryValidationService.h"

#include "geometry/OccGeometryRepository.h"

#include <BOPAlgo_Alerts.hxx>
#include <BOPAlgo_CheckStatus.hxx>
#include <BRepAlgoAPI_Check.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_IndexedDataMap.hxx>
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

#include <cmath>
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

struct SolidCheckEntry
{
  std::string id;
  TopoDS_Shape shape;
  Bnd_Box bounds;
};

void checkSolidPairs(const std::vector<SolidCheckEntry>& solids,
                     std::vector<domain::GeometryIssue>& issues)
{
  for (std::size_t i = 0; i < solids.size(); ++i)
  {
    if (solids[i].bounds.IsVoid())
    {
      continue;
    }
    Bnd_Box expanded = solids[i].bounds;
    expanded.Enlarge(kInterfaceGapThresholdMm);
    for (std::size_t j = i + 1; j < solids.size(); ++j)
    {
      if (solids[j].bounds.IsVoid() || expanded.IsOut(solids[j].bounds))
      {
        continue;
      }
      try
      {
        BRepExtrema_DistShapeShape dist(solids[i].shape, solids[j].shape,
          kTouchingDistanceToleranceMm);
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
          issues.push_back({
            newIssueUuid(), "GEO_INTERFACE_GAP",
            domain::GeometryIssueCategory::Intersection,
            domain::GeometryIssueSeverity::Warning,
            "geometry.validation.interfaceGap",
            domain::GeometryIssueRepairability::NeedsConfirmation,
            solids[i].id,
            gap,
            {solids[i].id, solids[j].id}});
          continue;
        }
        if (gap <= kTouchingDistanceToleranceMm)
        {
          BRepAlgoAPI_Common common(solids[i].shape, solids[j].shape);
          common.SetNonDestructive(true);
          common.SetRunParallel(false);
          common.Build();
          if (!common.IsDone() || common.HasErrors())
          {
            continue;
          }
          const TopoDS_Shape commonShape = common.Shape();
          if (commonShape.IsNull())
          {
            continue;
          }
          TopExp_Explorer solidExplorer(commonShape, TopAbs_SOLID);
          if (!solidExplorer.More())
          {
            continue;
          }
          GProp_GProps props;
          BRepGProp::VolumeProperties(commonShape, props);
          const double overlapVolume = std::abs(props.Mass());
          if (std::isfinite(overlapVolume) && overlapVolume > kOverlapVolumeThresholdMm3)
          {
            issues.push_back({
              newIssueUuid(), "GEO_SOLID_OVERLAP",
              domain::GeometryIssueCategory::Intersection,
              domain::GeometryIssueSeverity::Error,
              "geometry.validation.solidOverlap",
              domain::GeometryIssueRepairability::NeedsConfirmation,
              solids[i].id,
              overlapVolume,
              {solids[i].id, solids[j].id}});
          }
        }
      }
      catch (const Standard_Failure&)
      {
      }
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
          Bnd_Box box;
          try
          {
            BRepBndLib::AddOptimal(shape->second, box, false, false);
          }
          catch (const Standard_Failure&)
          {
          }
          solids.push_back({entity.id, shape->second, box});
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
