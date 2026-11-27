#include "geometry/OccGeometryHealingService.h"
#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryValidationService.h"
#include "geometry/OccXcafHelpers.h"

#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Application.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Vertex.hxx>
#include <UnitsMethods.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

#include <algorithm>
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

  return failures == 0 ? 0 : 1;
}
