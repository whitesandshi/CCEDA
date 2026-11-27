#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryValidationService.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRep_Builder.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Pnt.hxx>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <iterator>

int main()
{
  using namespace cceda::geometry;
  using namespace cceda::domain;

  const TopoDS_Shape box = BRepPrimAPI_MakeBox(1.0, 2.0, 3.0).Shape();
  const TopoDS_Shape face = TopExp_Explorer(box, TopAbs_FACE).Current();
  BRep_Builder builder;
  TopoDS_Shell openShell;
  builder.MakeShell(openShell);
  builder.Add(openShell, face);
  TopoDS_Solid openSolid;
  builder.MakeSolid(openSolid);
  builder.Add(openSolid, openShell);

  auto repository = std::make_shared<OccGeometryRepository>();
  GeometryDocument document;
  constexpr GeometryRevision revision = 7;
  document.revision = revision;
  for (const auto* id : {"open-solid", "box", "null-shape", "missing-solid", "wrong-shape"})
  {
    GeometryEntity entity;
    entity.id = id;
    entity.kind = GeometryKind::Solid;
    document.entities.push_back(entity);
  }
  GeometryEntity indexedFace;
  indexedFace.id = "face";
  indexedFace.kind = GeometryKind::Face;
  document.entities.push_back(indexedFace);
  repository->replace({}, document, {}, {{"box", box}, {"open-solid", openSolid},
    {"face", face}, {"null-shape", {}}, {"wrong-shape", face}});
  const OccGeometryValidationService adapter(repository);
  const IGeometryValidationService& service = adapter;

  const auto invalid = service.checkSolidBrep(revision, "open-solid");
  if (invalid.revision != revision || invalid.targetId != "open-solid" ||
      invalid.status != SolidBrepCheckStatus::Invalid || !invalid.issue ||
      invalid.issue->id.empty() || invalid.issue->code != "GEO_INVALID_BREP" ||
      invalid.issue->category != GeometryIssueCategory::Validity ||
      invalid.issue->severity != GeometryIssueSeverity::Error ||
      invalid.issue->summaryKey.empty() ||
      invalid.issue->repairability != GeometryIssueRepairability::None)
  {
    std::cerr << "A Solid with an open shell must produce a scoped error\n";
    return 1;
  }

  const auto expectNoIssue = [&](GeometryRevision requestedRevision, const std::string& targetId,
                                 SolidBrepCheckStatus expected)
  {
    const auto result = service.checkSolidBrep(requestedRevision, targetId);
    if (result.revision == requestedRevision && result.targetId == targetId &&
        result.status == expected && !result.issue)
    {
      return true;
    }
    std::cerr << "Unexpected check outcome for target: " << targetId << '\n';
    return false;
  };
  if (!expectNoIssue(revision, "box", SolidBrepCheckStatus::Valid) ||
      !expectNoIssue(0, "box", SolidBrepCheckStatus::InvalidRequest) ||
      !expectNoIssue(revision, "", SolidBrepCheckStatus::InvalidRequest) ||
      !expectNoIssue(revision, "unknown", SolidBrepCheckStatus::TargetNotFound) ||
      !expectNoIssue(revision, "face", SolidBrepCheckStatus::UnsupportedTarget) ||
      !expectNoIssue(revision, "null-shape", SolidBrepCheckStatus::CheckUnavailable))
  {
    return 1;
  }

  const auto report = service.checkDocumentBrep(revision);
  const SolidBrepCheckStatus expectedChecks[] = {
    SolidBrepCheckStatus::Invalid, SolidBrepCheckStatus::Valid,
    SolidBrepCheckStatus::CheckUnavailable, SolidBrepCheckStatus::TargetNotFound,
    SolidBrepCheckStatus::UnsupportedTarget,
  };
  if (report.revision != revision || report.status != GeometryValidationReportStatus::Completed ||
      report.solidChecks.size() != std::size(expectedChecks))
  {
    std::cerr << "A report must cover every indexed Solid at the requested revision\n";
    return 1;
  }
  for (std::size_t i = 0; i < report.solidChecks.size(); ++i)
  {
    const auto& check = report.solidChecks[i];
    if (check.revision != revision || check.targetId != document.entities[i].id ||
        check.status != expectedChecks[i] ||
        check.issue.has_value() != (check.status == SolidBrepCheckStatus::Invalid) ||
        (check.issue && check.issue->code != "GEO_INVALID_BREP"))
    {
      std::cerr << "The report must preserve each Solid outcome in document order\n";
      return 1;
    }
  }

  const auto original = repository->lookupTopologyShape(revision, "open-solid");
  if (original.status != OccShapeLookupStatus::Found || !original.shape.IsEqual(openSolid))
  {
    std::cerr << "Validation must leave the original shape and revision in place\n";
    return 1;
  }

  TopoDS_Edge degeneratedEdge;
  builder.MakeEdge(degeneratedEdge);
  builder.Degenerated(degeneratedEdge, Standard_True);
  TopoDS_Vertex hiTolVertex = BRepBuilderAPI_MakeVertex(gp_Pnt(0.0, 0.0, 0.0));
  builder.UpdateVertex(hiTolVertex, 0.5);
  TopoDS_Edge smallEdge = BRepBuilderAPI_MakeEdge(
    gp_Pnt(0.0, 0.0, 0.0), gp_Pnt(1.0e-4, 0.0, 0.0));

  GeometryDocument extendedDoc;
  extendedDoc.revision = revision + 2;
  extendedDoc.scaleWarnings = {"ABNORMAL_SCALE_LARGE"};
  auto addEntity = [&](const char* id, GeometryKind kind) {
    GeometryEntity e;
    e.id = id;
    e.kind = kind;
    extendedDoc.entities.push_back(e);
  };
  addEntity("open-shell", GeometryKind::Shell);
  addEntity("deg-edge", GeometryKind::Edge);
  addEntity("small-edge", GeometryKind::Edge);
  addEntity("hi-tol-vertex", GeometryKind::Vertex);
  repository->replace({}, extendedDoc, {}, {
    {"open-shell", openShell},
    {"deg-edge", degeneratedEdge},
    {"small-edge", smallEdge},
    {"hi-tol-vertex", hiTolVertex},
  });
  const auto extendedReport = service.checkDocumentBrep(extendedDoc.revision);
  auto hasCode = [&](const char* code) {
    return std::any_of(extendedReport.issues.cbegin(), extendedReport.issues.cend(),
      [&](const GeometryIssue& issue) { return issue.code == code; });
  };
  if (extendedReport.status != GeometryValidationReportStatus::Completed ||
      !hasCode("GEO_ABNORMAL_SCALE") || !hasCode("GEO_OPEN_SHELL") ||
      !hasCode("GEO_DEGENERATED_EDGE") || !hasCode("GEO_SMALL_EDGE") ||
      !hasCode("GEO_EXCESSIVE_TOLERANCE"))
  {
    std::cerr << "Extended validation must report scale, open shell, degenerated/small edge, and tolerance issues\n";
    return 1;
  }

  // Multi-solid overlap, interface gap, touching, far-apart, and self-intersection checks.
  const TopoDS_Shape boxA = BRepPrimAPI_MakeBox(gp_Pnt(0.0, 0.0, 0.0), gp_Pnt(10.0, 10.0, 10.0)).Shape();
  const TopoDS_Shape boxOverlap = BRepPrimAPI_MakeBox(gp_Pnt(5.0, 0.0, 0.0), gp_Pnt(15.0, 10.0, 10.0)).Shape();
  const TopoDS_Shape boxGap = BRepPrimAPI_MakeBox(gp_Pnt(10.02, 0.0, 0.0), gp_Pnt(20.02, 10.0, 10.0)).Shape();
  const TopoDS_Shape boxTouch = BRepPrimAPI_MakeBox(gp_Pnt(0.0, 10.0, 0.0), gp_Pnt(10.0, 20.0, 10.0)).Shape();
  const TopoDS_Shape boxFar = BRepPrimAPI_MakeBox(gp_Pnt(30.0, 0.0, 0.0), gp_Pnt(40.0, 10.0, 10.0)).Shape();

  // Build a solid containing two intersecting planar faces to trigger self-intersection.
  BRepBuilderAPI_MakePolygon poly1(
    gp_Pnt(0.0, 0.0, 0.0), gp_Pnt(10.0, 0.0, 0.0),
    gp_Pnt(10.0, 10.0, 0.0), gp_Pnt(0.0, 10.0, 0.0), true);
  BRepBuilderAPI_MakePolygon poly2(
    gp_Pnt(5.0, -2.0, -2.0), gp_Pnt(5.0, 12.0, -2.0),
    gp_Pnt(5.0, 12.0, 2.0), gp_Pnt(5.0, -2.0, 2.0), true);
  TopoDS_Shell selfShell;
  builder.MakeShell(selfShell);
  builder.Add(selfShell, BRepBuilderAPI_MakeFace(poly1.Wire()).Face());
  builder.Add(selfShell, BRepBuilderAPI_MakeFace(poly2.Wire()).Face());
  TopoDS_Solid selfSolid;
  builder.MakeSolid(selfSolid);
  builder.Add(selfSolid, selfShell);

  GeometryDocument pairDoc;
  pairDoc.revision = revision + 3;
  for (const auto* id : {"box-a", "box-overlap", "box-gap", "box-touch", "box-far"})
  {
    GeometryEntity e;
    e.id = id;
    e.kind = GeometryKind::Solid;
    pairDoc.entities.push_back(e);
  }
  repository->replace({}, pairDoc, {}, {
    {"box-a", boxA},
    {"box-overlap", boxOverlap},
    {"box-gap", boxGap},
    {"box-touch", boxTouch},
    {"box-far", boxFar},
  });
  const auto pairReport = service.checkDocumentBrep(pairDoc.revision);
  auto findIssue = [&](const char* code, const std::string& a, const std::string& b) -> const GeometryIssue* {
    for (const auto& issue : pairReport.issues)
    {
      if (issue.code == code && issue.targetIds.size() == 2 &&
          ((issue.targetIds[0] == a && issue.targetIds[1] == b) ||
           (issue.targetIds[0] == b && issue.targetIds[1] == a)))
      {
        return &issue;
      }
    }
    return nullptr;
  };
  const auto* overlapIssue = findIssue("GEO_SOLID_OVERLAP", "box-a", "box-overlap");
  const auto* gapIssue = findIssue("GEO_INTERFACE_GAP", "box-a", "box-gap");
  if (!overlapIssue || !overlapIssue->measuredValue || std::abs(*overlapIssue->measuredValue - 500.0) > 1.0e-3 ||
      !gapIssue || !gapIssue->measuredValue || std::abs(*gapIssue->measuredValue - 0.02) > 1.0e-4 ||
      findIssue("GEO_SOLID_OVERLAP", "box-a", "box-touch") != nullptr ||
      findIssue("GEO_INTERFACE_GAP", "box-a", "box-touch") != nullptr ||
      findIssue("GEO_INTERFACE_GAP", "box-a", "box-far") != nullptr ||
      std::any_of(pairReport.issues.cbegin(), pairReport.issues.cend(),
        [](const GeometryIssue& i) { return i.code == "GEO_SELF_INTERSECTION"; }))
  {
    std::cerr << "Multi-solid overlap/gap checks must flag exact overlapping and gapped pairs only\n";
    return 1;
  }

  GeometryDocument selfDoc;
  selfDoc.revision = revision + 4;
  GeometryEntity selfEntity;
  selfEntity.id = "self-solid";
  selfEntity.kind = GeometryKind::Solid;
  selfDoc.entities.push_back(selfEntity);
  repository->replace({}, selfDoc, {}, {{"self-solid", selfSolid}});
  const auto selfReport = service.checkDocumentBrep(selfDoc.revision);
  if (std::none_of(selfReport.issues.cbegin(), selfReport.issues.cend(),
        [](const GeometryIssue& i) {
          return i.code == "GEO_SELF_INTERSECTION" && i.targetId == "self-solid";
        }))
  {
    std::cerr << "Self-intersecting solid must report GEO_SELF_INTERSECTION\n";
    return 1;
  }

  document.revision = revision + 1;
  document.entities = {indexedFace};
  repository->replace({}, document, {}, {{"open-solid", box}});
  const auto expectEmptyReport = [](const IGeometryValidationService& validation,
                                    GeometryRevision requestedRevision,
                                    GeometryValidationReportStatus expected)
  {
    const auto result = validation.checkDocumentBrep(requestedRevision);
    return result.revision == requestedRevision && result.status == expected &&
      result.solidChecks.empty();
  };
  const OccGeometryValidationService unavailable(nullptr);
  if (!expectEmptyReport(service, revision, GeometryValidationReportStatus::RevisionMismatch) ||
      !expectEmptyReport(service, 0, GeometryValidationReportStatus::InvalidRequest) ||
      !expectEmptyReport(service, document.revision, GeometryValidationReportStatus::Completed) ||
      !expectEmptyReport(unavailable, revision, GeometryValidationReportStatus::CheckUnavailable))
  {
    std::cerr << "Empty and rejected reports must preserve their distinct outcomes\n";
    return 1;
  }
  return expectNoIssue(revision, "open-solid", SolidBrepCheckStatus::RevisionMismatch) &&
    expectNoIssue(document.revision, "open-solid", SolidBrepCheckStatus::Valid) ? 0 : 1;
}
