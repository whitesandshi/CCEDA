#include "geometry/OccGeometryHealingService.h"
#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryValidationService.h"
#include "geometry/OccXcafHelpers.h"

#include <BRepBuilderAPI_Copy.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Geom2d_Curve.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Geom_Surface.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Application.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <UnitsMethods.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp_Vec2d.hxx>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>

namespace
{
using namespace cceda::domain;
using namespace cceda::geometry;

int failures = 0;

void expect(bool condition, const char* message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

occ::handle<TDocStd_Document> createBoxXcafDocument(const TopoDS_Shape& shape, const char* name)
{
  occ::handle<TDocStd_Document> doc = new TDocStd_Document("BinXCAF");
  doc->Open(new TDocStd_Application());
  XCAFDoc_DocumentTool::Set(doc->Main());
  XCAFDoc_DocumentTool::SetLengthUnit(doc, 1.0, UnitsMethods_LengthUnit_Millimeter);
  auto shapeTool = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
  const TDF_Label label = shapeTool->AddShape(shape, false);
  TDataStd_Name::Set(label, name);
  return doc;
}

void activateDoc(
  const std::shared_ptr<OccGeometryRepository>& repo,
  const occ::handle<TDocStd_Document>& xcaf,
  GeometryRevision revision,
  const char* sourceName)
{
  auto prepared = describeOccXcafDocument(xcaf, revision, sourceName);
  repo->replace(prepared->xcaf, std::move(prepared->document),
    std::move(prepared->records), std::move(prepared->topologyShapes));
}
}

int main()
{
  auto repository = std::make_shared<OccGeometryRepository>();
  OccGeometryValidationService validation(repository);
  OccGeometryHealingService healing(repository);

  // 1. Safe automatic healing: excessive vertex tolerance on a box.
  TopoDS_Shape tolerantBox = BRepPrimAPI_MakeBox(10.0, 10.0, 10.0).Shape();
  BRep_Builder builder;
  TopExp_Explorer vexp(tolerantBox, TopAbs_VERTEX);
  expect(vexp.More(), "Box must have vertices");
  builder.UpdateVertex(TopoDS::Vertex(vexp.Current()), 0.5);

  activateDoc(repository, createBoxXcafDocument(tolerantBox, "TolerantPart"), 1, "tolerant.step");
  const auto beforeReport = validation.checkDocumentBrep(1);
  expect(std::any_of(beforeReport.issues.cbegin(), beforeReport.issues.cend(),
    [](const GeometryIssue& i) { return i.code == "GEO_EXCESSIVE_TOLERANCE"; }),
    "Validation must report excessive tolerance before safe healing");

  const auto safePlan = healing.planSafeAutomatic(1, beforeReport);
  expect(safePlan.isValid(), "Safe automatic plan must be generated for excessive tolerance");
  expect(safePlan.classification == HealingClassification::SafeAutomatic,
    "Safe automatic plan must carry SafeAutomatic classification");

  const auto safeCommit = healing.commitPlan(safePlan, false);
  expect(safeCommit.status == HealingOperationStatus::Succeeded,
    "Safe automatic healing must commit without requiring extra confirmation");
  expect(safeCommit.document && safeCommit.document->revision == 2,
    "Committed healing must increment geometry revision");
  expect(safeCommit.operation && !safeCommit.operation->operationId.empty() &&
    safeCommit.operation->beforeRevision == 1 && safeCommit.operation->afterRevision == 2 &&
    safeCommit.operation->mappingSummary.mappedCount > 0,
    "Committed healing must record operation metadata and ID mapping summary");

  const auto afterReport = validation.checkDocumentBrep(2);
  expect(std::none_of(afterReport.issues.cbegin(), afterReport.issues.cend(),
    [](const GeometryIssue& i) { return i.code == "GEO_EXCESSIVE_TOLERANCE"; }),
    "Excessive tolerance issue must be resolved after safe healing");

  // 2. Undo and Redo of safe healing.
  expect(healing.history().canUndo() && !healing.history().canRedo(),
    "History must support undo after commit");
  const auto mismatchUndo = healing.undo(1);
  expect(mismatchUndo.status == HealingOperationStatus::RevisionMismatch,
    "Undo with stale revision must fail with RevisionMismatch");
  const auto undoRes = healing.undo(2);
  expect(undoRes.status == HealingOperationStatus::Succeeded &&
    undoRes.document && undoRes.document->revision == 3,
    "Undo must succeed and produce a new monotonic geometry revision");
  expect(!healing.history().canUndo() && healing.history().canRedo(),
    "History cursor must move backward on undo");

  const auto undoneReport = validation.checkDocumentBrep(3);
  expect(std::any_of(undoneReport.issues.cbegin(), undoneReport.issues.cend(),
    [](const GeometryIssue& i) { return i.code == "GEO_EXCESSIVE_TOLERANCE"; }),
    "Undo must restore the original tolerant geometry");

  const auto redoRes = healing.redo(3);
  expect(redoRes.status == HealingOperationStatus::Succeeded &&
    redoRes.document && redoRes.document->revision == 4,
    "Redo must succeed and produce a new monotonic geometry revision");
  const auto redoneReport = validation.checkDocumentBrep(4);
  expect(std::none_of(redoneReport.issues.cbegin(), redoneReport.issues.cend(),
    [](const GeometryIssue& i) { return i.code == "GEO_EXCESSIVE_TOLERANCE"; }),
    "Redo must restore the healed geometry");

  // 3. Confirmation-required healing: SewFaces on 6 separate faces of a box into 1 valid Solid.
  const TopoDS_Shape refBox = BRepPrimAPI_MakeBox(5.0, 5.0, 5.0).Shape();
  TopoDS_Compound looseFaces;
  builder.MakeCompound(looseFaces);
  for (TopExp_Explorer fexp(refBox, TopAbs_FACE); fexp.More(); fexp.Next())
  {
    builder.Add(looseFaces, fexp.Current());
  }
  healing.clearHistory();
  activateDoc(repository, createBoxXcafDocument(looseFaces, "OpenFacesPart"), 10, "faces.step");
  expect(repository->domainDocument().solidCount == 0,
    "Unsewed faces must start with 0 solids");

  const auto sewPlan = healing.planRepair(10, HealingActionKind::SewFaces, {}, 1.0e-3);
  expect(sewPlan.isValid() && sewPlan.classification == HealingClassification::NeedsConfirmation,
    "Sewing must require confirmation");
  const auto unconfirmed = healing.commitPlan(sewPlan, false);
  expect(unconfirmed.status == HealingOperationStatus::ConfirmationRequired &&
    repository->domainDocument().revision == 10,
    "Unconfirmed topology-changing plan must be rejected without mutating geometry");

  const auto sewCommit = healing.commitPlan(sewPlan, true);
  expect(sewCommit.status == HealingOperationStatus::Succeeded &&
    sewCommit.document && sewCommit.document->revision == 11 &&
    sewCommit.document->solidCount == 1,
    "Confirmed sewing must close and solidify the faces into 1 valid solid");

  // 4. Truncation of redo branch on new commit after undo.
  const auto undoSew = healing.undo(11);
  expect(undoSew.status == HealingOperationStatus::Succeeded &&
    undoSew.document && undoSew.document->solidCount == 0 &&
    healing.history().canRedo(),
    "Undoing sewing must restore 0 solids and enable redo");
  const auto secondPlan = healing.planRepair(12, HealingActionKind::FixShape, {}, 1.0e-3);
  const auto secondCommit = healing.commitPlan(secondPlan, false);
  expect(secondCommit.status == HealingOperationStatus::Succeeded ||
    secondCommit.status == HealingOperationStatus::NoChangesNeeded,
    "Follow-up healing check");
  if (secondCommit.status == HealingOperationStatus::Succeeded)
  {
    expect(!healing.history().canRedo() && healing.history().operations.size() == 1,
      "Committing after undo must truncate the redo branch");
  }

  // 5. RepairInvalidBrep: unwrap periodic RectangularTrimmedSurface with 2pi-shifted pcurves
  // and prune zero-thickness degenerate solid artifacts inside a multi-solid compound.
  {
    const TopoDS_Shape validCyl = BRepPrimAPI_MakeCylinder(10.0, 20.0).Solid();
    TopoDS_Shape trimmedCyl = BRepBuilderAPI_Copy(validCyl, true, true).Shape();
    constexpr double twoPi = 2.0 * 3.14159265358979323846;
    for (TopExp_Explorer fexp(trimmedCyl, TopAbs_FACE); fexp.More(); fexp.Next())
    {
      TopoDS_Face face = TopoDS::Face(fexp.Current());
      TopLoc_Location loc;
      const auto cyl = occ::down_cast<Geom_CylindricalSurface>(BRep_Tool::Surface(face, loc));
      if (cyl.IsNull())
      {
        continue;
      }
      const occ::handle<Geom_Surface> trimmedSurf =
        new Geom_RectangularTrimmedSurface(cyl, 1.5, 1.5 + twoPi, 0.0, 20.0);
      builder.UpdateFace(face, trimmedSurf, loc, BRep_Tool::Tolerance(face));
      for (TopExp_Explorer eexp(face, TopAbs_EDGE); eexp.More(); eexp.Next())
      {
        const TopoDS_Edge& edge = TopoDS::Edge(eexp.Current());
        double pf = 0.0, pl = 0.0;
        const occ::handle<Geom2d_Curve> pc = BRep_Tool::CurveOnSurface(edge, face, pf, pl);
        if (!pc.IsNull())
        {
          const auto shifted = occ::down_cast<Geom2d_Curve>(pc->Copy());
          shifted->Translate(gp_Vec2d(twoPi, 0.0));
          builder.UpdateEdge(edge, shifted, face, BRep_Tool::Tolerance(edge));
        }
      }
    }
    expect(!BRepCheck_Analyzer(trimmedCyl, true, true).IsValid(),
      "Corrupted periodic trimmed cylinder solid must fail BRepCheck_Analyzer");

    // Zero-thickness 2-face pancake solid artifact with distinct TFaces sharing the disk boundary edges.
    TopoDS_Face diskFace;
    for (TopExp_Explorer fexp(validCyl, TopAbs_FACE); fexp.More(); fexp.Next())
    {
      const TopoDS_Face candidate = TopoDS::Face(fexp.Current());
      TopLoc_Location loc;
      if (occ::down_cast<Geom_CylindricalSurface>(BRep_Tool::Surface(candidate, loc)).IsNull())
      {
        diskFace = TopoDS::Face(BRepBuilderAPI_Copy(candidate, true, true).Shape());
        break;
      }
    }
    expect(!diskFace.IsNull(), "Cylinder must contain a planar cap face");
    TopLoc_Location diskLoc;
    TopoDS_Face flippedDisk;
    builder.MakeFace(flippedDisk, BRep_Tool::Surface(diskFace, diskLoc), diskLoc,
      BRep_Tool::Tolerance(diskFace));
    for (TopoDS_Iterator wIt(diskFace, false, false); wIt.More(); wIt.Next())
    {
      builder.Add(flippedDisk, wIt.Value());
    }

    TopoDS_Shell pancakeShell;
    builder.MakeShell(pancakeShell);
    builder.Add(pancakeShell, diskFace);
    builder.Add(pancakeShell, flippedDisk);
    TopoDS_Solid pancakeSolid;
    builder.MakeSolid(pancakeSolid);
    builder.Add(pancakeSolid, pancakeShell);

    TopoDS_Compound osaCompound;
    builder.MakeCompound(osaCompound);
    builder.Add(osaCompound, trimmedCyl);
    builder.Add(osaCompound, pancakeSolid);

    healing.clearHistory();
    activateDoc(repository, createBoxXcafDocument(osaCompound, "TrimmedPart"), 20, "trimmed.step");
    const auto invalidReport = validation.checkDocumentBrep(20);
    expect(invalidReport.solidChecks.size() == 2,
      "Multi-solid invalid compound must report both solids");
    expect(std::any_of(invalidReport.issues.cbegin(), invalidReport.issues.cend(),
      [](const GeometryIssue& i) {
        return i.code == "GEO_INVALID_BREP"
          && i.repairability == GeometryIssueRepairability::NeedsConfirmation;
      }),
      "Closed invalid B-Rep solid must be flagged as NeedsConfirmation repairable");

    const auto invalidPlan = healing.planRepair(
      20, HealingActionKind::RepairInvalidBrep, {invalidReport.solidChecks.front().targetId}, 1.0e-2);
    expect(invalidPlan.isValid() && invalidPlan.classification == HealingClassification::NeedsConfirmation,
      "RepairInvalidBrep plan must require confirmation");
    expect(healing.commitPlan(invalidPlan, false).status == HealingOperationStatus::ConfirmationRequired,
      "Unconfirmed RepairInvalidBrep must be rejected");

    const auto repaired = healing.commitPlan(invalidPlan, true);
    expect(repaired.status == HealingOperationStatus::Succeeded
      && repaired.document && repaired.document->revision == 21
      && repaired.document->solidCount == 1,
      "Confirmed RepairInvalidBrep must fix the trimmed cylinder and prune the degenerate solid");

    const auto postReport = validation.checkDocumentBrep(21);
    expect(postReport.solidChecks.size() == 1
      && postReport.solidChecks.front().status == SolidBrepCheckStatus::Valid
      && std::none_of(postReport.issues.cbegin(), postReport.issues.cend(),
        [](const GeometryIssue& i) { return i.code == "GEO_INVALID_BREP"; }),
      "Repaired document must have 1 valid solid and no GEO_INVALID_BREP issues");

    const auto undoRepair = healing.undo(21);
    expect(undoRepair.status == HealingOperationStatus::Succeeded
      && undoRepair.document && undoRepair.document->solidCount == 2,
      "Undoing RepairInvalidBrep must restore both original invalid solids");
    const auto redoRepair = healing.redo(22);
    expect(redoRepair.status == HealingOperationStatus::Succeeded
      && redoRepair.document && redoRepair.document->solidCount == 1,
      "Redoing RepairInvalidBrep must restore the 1 repaired valid solid");
  }

  return failures == 0 ? 0 : 1;
}
