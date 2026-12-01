#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryValidationService.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRep_Builder.hxx>
#include <Geom_BSplineSurface.hxx>
#include <NCollection_Array1.hxx>
#include <NCollection_Array2.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <gp_Ax1.hxx>
#include <gp_Ax2.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <iterator>
#include <string>
#include <unordered_map>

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

  // Dense BGA-like touching array (substrate + die + 10x10 spherical solder balls)
  // plus 1 intentionally overlapping ball, 1 intentionally gapped ball, and 1 touching cylinder.
  {
    GeometryDocument bgaDoc;
    bgaDoc.revision = revision + 5;
    std::unordered_map<std::string, TopoDS_Shape> bgaShapes;
    auto addSolid = [&](const std::string& id, const TopoDS_Shape& shape) {
      GeometryEntity e;
      e.id = id;
      e.kind = GeometryKind::Solid;
      bgaDoc.entities.push_back(e);
      bgaShapes.emplace(id, shape);
    };

    // Substrate in z in [-2, 0], die in z in [1, 2], balls of radius 0.5 at z = 0.5 (pitch 2.0 mm).
    addSolid("substrate", BRepPrimAPI_MakeBox(gp_Pnt(-1.0, -1.0, -2.0), gp_Pnt(21.0, 21.0, 0.0)).Shape());
    addSolid("die", BRepPrimAPI_MakeBox(gp_Pnt(-1.0, -1.0, 1.0), gp_Pnt(21.0, 21.0, 2.0)).Shape());
    for (int gx = 0; gx < 10; ++gx)
    {
      for (int gy = 0; gy < 10; ++gy)
      {
        const double cx = 1.0 + static_cast<double>(gx) * 2.0;
        const double cy = 1.0 + static_cast<double>(gy) * 2.0;
        const std::string id = "ball-" + std::to_string(gx) + "-" + std::to_string(gy);
        if (gx == 3 && gy == 4)
        {
          // Penetrates substrate by 0.1 mm (and leaves 0.1 mm gap to die? No, shift by 0.05 mm to overlap substrate only -> gap 0.05 mm to die).
          // Keep clean of die by using a slightly larger sphere or shifting z = 0.45 with radius 0.55 so it touches die at z=1.0 and overlaps substrate by 0.1 mm.
          addSolid(id, BRepPrimAPI_MakeSphere(gp_Pnt(cx, cy, 0.45), 0.55).Shape());
        }
        else if (gx == 7 && gy == 2)
        {
          // Sits on substrate at z=0.0, radius 0.48 -> leaves 0.04 mm gap to die at z=1.0.
          addSolid(id, BRepPrimAPI_MakeSphere(gp_Pnt(cx, cy, 0.48), 0.48).Shape());
        }
        else
        {
          // Cleanly touches both substrate (z=0.0) and die (z=1.0).
          addSolid(id, BRepPrimAPI_MakeSphere(gp_Pnt(cx, cy, 0.5), 0.5).Shape());
        }
      }
    }
    // Add a non-box, non-sphere cylinder sitting cleanly on the substrate outside the die.
    const TopoDS_Shape cleanCyl = BRepPrimAPI_MakeCylinder(
      gp_Ax2(gp_Pnt(20.0, 20.0, 0.0), gp_Dir(0.0, 0.0, 1.0)), 0.4, 1.0).Shape();
    addSolid("clean-via", cleanCyl);

    repository->replace({}, bgaDoc, {}, std::move(bgaShapes));
    const auto bgaReport = service.checkDocumentBrep(bgaDoc.revision);
    std::size_t bgaOverlaps = 0;
    std::size_t bgaGaps = 0;
    bool foundExpectedOverlap = false;
    bool foundExpectedGap = false;
    for (const auto& issue : bgaReport.issues)
    {
      if (issue.code == "GEO_SOLID_OVERLAP")
      {
        ++bgaOverlaps;
        if (issue.targetIds.size() == 2
            && ((issue.targetIds[0] == "substrate" && issue.targetIds[1] == "ball-3-4")
                || (issue.targetIds[0] == "ball-3-4" && issue.targetIds[1] == "substrate"))
            && issue.measuredValue && *issue.measuredValue > 1.0e-3)
        {
          foundExpectedOverlap = true;
        }
      }
      else if (issue.code == "GEO_INTERFACE_GAP")
      {
        ++bgaGaps;
        if (issue.targetIds.size() == 2
            && ((issue.targetIds[0] == "die" && issue.targetIds[1] == "ball-7-2")
                || (issue.targetIds[0] == "ball-7-2" && issue.targetIds[1] == "die"))
            && issue.measuredValue && std::abs(*issue.measuredValue - 0.04) < 1.0e-4)
        {
          foundExpectedGap = true;
        }
      }
    }
    if (bgaReport.status != GeometryValidationReportStatus::Completed
        || bgaOverlaps != 1 || !foundExpectedOverlap
        || bgaGaps != 1 || !foundExpectedGap)
    {
      std::cerr << "Dense BGA array check must flag only the 1 overlap and 1 gap (got overlaps="
                << bgaOverlaps << ", gaps=" << bgaGaps << ")\n";
      return 1;
    }
  }

  // Rotated 45-degree touching boxes (non-axis-aligned planar separating plane) + rotated overlap.
  {
    gp_Trsf rot;
    rot.SetRotation(gp_Ax1(gp_Pnt(0.0, 0.0, 0.0), gp_Dir(0.0, 0.0, 1.0)), 3.14159265358979323846 / 4.0);
    const TopoDS_Shape rotA = BRepBuilderAPI_Transform(
      BRepPrimAPI_MakeBox(gp_Pnt(0.0, 0.0, 0.0), gp_Pnt(4.0, 4.0, 4.0)).Shape(), rot, true).Shape();
    const TopoDS_Shape rotTouch = BRepBuilderAPI_Transform(
      BRepPrimAPI_MakeBox(gp_Pnt(4.0, 0.0, 0.0), gp_Pnt(8.0, 4.0, 4.0)).Shape(), rot, true).Shape();
    const TopoDS_Shape rotOverlap = BRepBuilderAPI_Transform(
      BRepPrimAPI_MakeBox(gp_Pnt(0.0, 3.0, 0.0), gp_Pnt(4.0, 7.0, 4.0)).Shape(), rot, true).Shape();

    GeometryDocument rotDoc;
    rotDoc.revision = revision + 6;
    for (const auto* id : {"rot-a", "rot-touch", "rot-overlap"})
    {
      GeometryEntity e;
      e.id = id;
      e.kind = GeometryKind::Solid;
      rotDoc.entities.push_back(e);
    }
    repository->replace({}, rotDoc, {}, {
      {"rot-a", rotA}, {"rot-touch", rotTouch}, {"rot-overlap", rotOverlap}});
    const auto rotReport = service.checkDocumentBrep(rotDoc.revision);
    std::size_t rotOverlaps = 0;
    std::size_t rotGaps = 0;
    bool foundRotOverlap = false;
    for (const auto& issue : rotReport.issues)
    {
      if (issue.code == "GEO_SOLID_OVERLAP")
      {
        ++rotOverlaps;
        if (issue.targetIds.size() == 2
            && ((issue.targetIds[0] == "rot-a" && issue.targetIds[1] == "rot-overlap")
                || (issue.targetIds[0] == "rot-overlap" && issue.targetIds[1] == "rot-a"))
            && issue.measuredValue && std::abs(*issue.measuredValue - 16.0) < 1.0e-3)
        {
          foundRotOverlap = true;
        }
      }
      else if (issue.code == "GEO_INTERFACE_GAP")
      {
        ++rotGaps;
      }
    }
    if (rotReport.status != GeometryValidationReportStatus::Completed
        || rotOverlaps != 1 || !foundRotOverlap || rotGaps != 0)
    {
      std::cerr << "Rotated touching boxes must pass separating-plane check without false overlap\n";
      return 1;
    }
  }

  // High pole-count along a single B-Spline axis (40x4 = 160 total poles <= 512,
  // but nu = 40 > 32) must skip automatic deep BOP check with GEO_DEEP_CHECK_SKIPPED.
  {
    constexpr int kUPoles = 40;
    constexpr int kVPoles = 4;
    NCollection_Array2<gp_Pnt> poles(1, kUPoles, 1, kVPoles);
    for (int i = 1; i <= kUPoles; ++i)
    {
      for (int j = 1; j <= kVPoles; ++j)
      {
        poles.SetValue(i, j, gp_Pnt(static_cast<double>(i), static_cast<double>(j), 0.0));
      }
    }
    constexpr int kUKnots = 38;
    NCollection_Array1<double> uKnots(1, kUKnots);
    NCollection_Array1<int> uMults(1, kUKnots);
    for (int i = 1; i <= kUKnots; ++i)
    {
      uKnots.SetValue(i, static_cast<double>(i - 1) / static_cast<double>(kUKnots - 1));
      uMults.SetValue(i, (i == 1 || i == kUKnots) ? 4 : 1);
    }
    NCollection_Array1<double> vKnots(1, 2);
    NCollection_Array1<int> vMults(1, 2);
    vKnots.SetValue(1, 0.0);
    vKnots.SetValue(2, 1.0);
    vMults.SetValue(1, 4);
    vMults.SetValue(2, 4);

    occ::handle<Geom_BSplineSurface> bspline =
      new Geom_BSplineSurface(poles, uKnots, vKnots, uMults, vMults, 3, 3);
    TopoDS_Shell bsShell;
    builder.MakeShell(bsShell);
    builder.Add(bsShell, BRepBuilderAPI_MakeFace(bspline, 1.0e-6).Face());
    TopoDS_Solid bsSolid;
    builder.MakeSolid(bsSolid);
    builder.Add(bsSolid, bsShell);

    GeometryDocument bsDoc;
    bsDoc.revision = revision + 7;
    GeometryEntity bsEntity;
    bsEntity.id = "dense-axis-bspline";
    bsEntity.kind = GeometryKind::Solid;
    bsDoc.entities.push_back(bsEntity);
    repository->replace({}, bsDoc, {}, {{"dense-axis-bspline", bsSolid}});
    const auto bsReport = service.checkDocumentBrep(bsDoc.revision);
    const bool foundSkipped = std::any_of(bsReport.issues.cbegin(), bsReport.issues.cend(),
      [](const GeometryIssue& issue) {
        return issue.code == "GEO_DEEP_CHECK_SKIPPED"
            && issue.severity == GeometryIssueSeverity::Info
            && issue.targetId == "dense-axis-bspline"
            && issue.measuredValue && *issue.measuredValue == 40.0;
      });
    if (bsReport.status != GeometryValidationReportStatus::Completed || !foundSkipped)
    {
      std::cerr << "Single high-pole-axis B-Spline face must trigger GEO_DEEP_CHECK_SKIPPED\n";
      return 1;
    }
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
