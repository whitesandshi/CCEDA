#include "geometry/OccGeometryHealingService.h"

#include "geometry/OccGeometryRepository.h"
#include "geometry/OccXcafHelpers.h"

#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepTools_History.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Builder.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <QUuid>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeExtend_Status.hxx>
#include <ShapeFix_FixSmallFace.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Solid.hxx>
#include <Standard_Failure.hxx>
#include <TDF_Label.hxx>
#include <TDF_Tool.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::geometry
{
namespace
{
std::string newOperationUuid()
{
  return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

std::string ownerPartIdFromTarget(
  const std::string& targetId,
  const domain::GeometryDocument& document)
{
  // Subshape IDs are formatted as: geometry/<rev>/<ownerId>/<kind>/<index>
  const std::string prefix = "geometry/";
  if (targetId.rfind(prefix, 0) == 0)
  {
    const std::size_t firstSlash = prefix.size();
    const std::size_t secondSlash = targetId.find('/', firstSlash);
    if (secondSlash != std::string::npos)
    {
      const std::size_t restStart = secondSlash + 1;
      for (const char* marker : {"/solid/", "/shell/", "/face/", "/wire/", "/edge/", "/vertex/"})
      {
        const std::size_t pos = targetId.rfind(marker);
        if (pos != std::string::npos && pos >= restStart)
        {
          return targetId.substr(restStart, pos - restStart);
        }
      }
    }
  }
  for (const auto& binding : document.xcafLabels)
  {
    if (binding.geometryId == targetId)
    {
      return binding.geometryId;
    }
  }
  return {};
}

std::vector<std::string> resolveDefinitionLabels(
  const std::vector<std::string>& targetIds,
  const domain::GeometryDocument& document)
{
  std::unordered_map<std::string, std::string> partToDefLabel;
  std::set<std::string> allPartDefLabels;
  std::unordered_set<std::string> parentIds;
  for (const auto& entity : document.entities)
  {
    if (!entity.parentId.empty())
    {
      parentIds.insert(entity.parentId);
    }
  }
  for (const auto& binding : document.xcafLabels)
  {
    partToDefLabel.emplace(binding.geometryId, binding.definitionLabel);
    if (parentIds.find(binding.geometryId) != parentIds.end())
    {
      // Check if this binding is a Part (non-Assembly) in document.entities.
    }
  }
  for (const auto& entity : document.entities)
  {
    if (entity.kind == domain::GeometryKind::Part)
    {
      const auto it = partToDefLabel.find(entity.id);
      if (it != partToDefLabel.end())
      {
        allPartDefLabels.insert(it->second);
      }
    }
  }

  if (targetIds.empty())
  {
    return {allPartDefLabels.begin(), allPartDefLabels.end()};
  }

  std::set<std::string> selected;
  for (const auto& targetId : targetIds)
  {
    const std::string owner = ownerPartIdFromTarget(targetId, document);
    const auto it = partToDefLabel.find(owner);
    if (it != partToDefLabel.end())
    {
      selected.insert(it->second);
      continue;
    }
    // If targetId refers to an assembly node, select descendant parts.
    const std::string childPrefix = targetId + "/";
    for (const auto& entity : document.entities)
    {
      if (entity.kind == domain::GeometryKind::Part &&
          (entity.id == targetId || entity.id.rfind(childPrefix, 0) == 0))
      {
        const auto defIt = partToDefLabel.find(entity.id);
        if (defIt != partToDefLabel.end())
        {
          selected.insert(defIt->second);
        }
      }
    }
  }
  return {selected.begin(), selected.end()};
}

std::pair<std::size_t, std::size_t> countValidAndTotalSolids(const domain::GeometryDocument& doc)
{
  std::size_t validSolids = 0;
  std::size_t totalSolids = 0;
  for (const auto& entity : doc.entities)
  {
    if (entity.kind == domain::GeometryKind::Solid)
    {
      ++totalSolids;
      if (entity.valid)
      {
        ++validSolids;
      }
    }
  }
  return {validSolids, totalSolids};
}

struct ActionApplyResult
{
  bool ok = false;
  bool changed = false;
  TopoDS_Shape shape;
  occ::handle<BRepTools_History> history;
  std::string detail;
};

ActionApplyResult applySingleActionToShape(
  const TopoDS_Shape& inputShape,
  const domain::HealingAction& action)
{
  ActionApplyResult result;
  if (inputShape.IsNull())
  {
    result.detail = "Target shape is null";
    return result;
  }

  const double tol = (std::isfinite(action.toleranceMm) && action.toleranceMm > 0.0)
    ? action.toleranceMm
    : 1.0e-3;

  try
  {
    TopoDS_Shape workShape = BRepBuilderAPI_Copy(inputShape, true, true).Shape();
    switch (action.kind)
    {
    case domain::HealingActionKind::FixTolerance:
    {
      ShapeFix_ShapeTolerance tolFixer;
      const double maxTol = (std::isfinite(action.toleranceMm) && action.toleranceMm > 0.0)
        ? action.toleranceMm
        : 0.05;
      const bool modified = tolFixer.LimitTolerance(workShape, 0.0, maxTol);
      result.ok = true;
      result.changed = modified;
      result.shape = workShape;
      return result;
    }
    case domain::HealingActionKind::FixDegeneratedEdges:
    case domain::HealingActionKind::FixShape:
    {
      occ::handle<ShapeBuild_ReShape> context = new ShapeBuild_ReShape();
      ShapeFix_Shape fixer(workShape);
      fixer.SetContext(context);
      fixer.SetPrecision(tol);
      fixer.SetMinTolerance(std::min(1.0e-7, tol));
      fixer.SetMaxTolerance(std::max(1.0e-2, tol * 10.0));
      if (action.kind == domain::HealingActionKind::FixDegeneratedEdges)
      {
        fixer.FixSolidMode() = 0;
        fixer.FixFreeShellMode() = 0;
        fixer.FixFreeFaceMode() = 0;
        fixer.FixFreeWireMode() = 1;
        fixer.FixWireTool()->FixDegeneratedMode() = 1;
      }
      const bool performed = fixer.Perform();
      const TopoDS_Shape fixed = fixer.Shape();
      if (fixed.IsNull())
      {
        result.detail = "ShapeFix_Shape produced a null shape";
        return result;
      }
      const bool anyDone = performed ||
        fixer.Status(ShapeExtend_DONE1) || fixer.Status(ShapeExtend_DONE2) ||
        fixer.Status(ShapeExtend_DONE3) || fixer.Status(ShapeExtend_DONE4) ||
        fixer.Status(ShapeExtend_DONE5) || fixer.Status(ShapeExtend_DONE6);
      result.ok = true;
      result.changed = anyDone;
      result.shape = fixed;
      result.history = context->History();
      return result;
    }
    case domain::HealingActionKind::SewFaces:
    {
      occ::handle<BRepTools_ReShape> context = new BRepTools_ReShape();
      BRepBuilderAPI_Sewing sewing(tol);
      sewing.SetContext(context);
      sewing.Add(workShape);
      sewing.Perform();
      const TopoDS_Shape sewed = sewing.SewedShape();
      if (sewed.IsNull())
      {
        result.detail = "Sewing produced a null shape";
        return result;
      }

      // If closed shells were produced outside solids, promote valid closed shells to solids.
      NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> shells;
      TopExp::MapShapes(sewed, TopAbs_SHELL, shells);
      TopoDS_Shape finalShape = sewed;
      if (shells.Extent() > 0 && sewed.ShapeType() != TopAbs_SOLID)
      {
        BRep_Builder builder;
        TopoDS_Compound compound;
        builder.MakeCompound(compound);
        std::size_t addedCount = 0;
        for (int i = 1; i <= shells.Extent(); ++i)
        {
          const TopoDS_Shell shell = TopoDS::Shell(shells.FindKey(i));
          BRepBuilderAPI_MakeSolid mkSolid(shell);
          if (mkSolid.IsDone())
          {
            ShapeFix_Solid fixSolid(mkSolid.Solid());
            fixSolid.Perform();
            const TopoDS_Shape candidate = fixSolid.Solid();
            if (!candidate.IsNull() && BRepCheck_Analyzer(candidate).IsValid())
            {
              builder.Add(compound, candidate);
              ++addedCount;
              continue;
            }
          }
          builder.Add(compound, shell);
          ++addedCount;
        }
        if (addedCount == 1)
        {
          TopoDS_Iterator it(compound);
          if (it.More())
          {
            finalShape = it.Value();
          }
        }
        else if (addedCount > 1)
        {
          finalShape = compound;
        }
      }

      result.history = context->History();
      result.ok = true;
      result.changed = true;
      result.shape = finalShape;
      return result;
    }
    case domain::HealingActionKind::SolidifyShells:
    {
      NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> shells;
      TopExp::MapShapes(workShape, TopAbs_SHELL, shells);
      if (shells.IsEmpty())
      {
        result.ok = true;
        result.changed = false;
        result.shape = workShape;
        return result;
      }
      BRep_Builder builder;
      TopoDS_Compound compound;
      builder.MakeCompound(compound);
      std::size_t count = 0;
      bool solidified = false;
      for (int i = 1; i <= shells.Extent(); ++i)
      {
        const TopoDS_Shell shell = TopoDS::Shell(shells.FindKey(i));
        BRepBuilderAPI_MakeSolid mkSolid(shell);
        if (mkSolid.IsDone())
        {
          ShapeFix_Solid fixSolid(mkSolid.Solid());
          fixSolid.Perform();
          const TopoDS_Shape solid = fixSolid.Solid();
          if (!solid.IsNull() && BRepCheck_Analyzer(solid).IsValid())
          {
            builder.Add(compound, solid);
            ++count;
            solidified = true;
            continue;
          }
        }
        builder.Add(compound, shell);
        ++count;
      }
      result.ok = true;
      result.changed = solidified;
      if (solidified)
      {
        if (count == 1)
        {
          TopoDS_Iterator it(compound);
          result.shape = it.More() ? it.Value() : TopoDS_Shape(compound);
        }
        else
        {
          result.shape = compound;
        }
      }
      else
      {
        result.shape = workShape;
      }
      return result;
    }
    case domain::HealingActionKind::RemoveSmallFeatures:
    {
      occ::handle<ShapeBuild_ReShape> context = new ShapeBuild_ReShape();
      ShapeFix_FixSmallFace fixer;
      fixer.SetContext(context);
      fixer.Init(workShape);
      fixer.SetPrecision(tol);
      fixer.Perform();
      const TopoDS_Shape fixed = fixer.FixShape();
      if (fixed.IsNull())
      {
        result.detail = "Small feature removal produced a null shape";
        return result;
      }
      result.ok = true;
      result.changed = !fixed.IsSame(workShape);
      result.shape = fixed;
      result.history = context->History();
      return result;
    }
    case domain::HealingActionKind::FragmentSolids:
    {
      NCollection_List<TopoDS_Shape> args;
      for (TopExp_Explorer exp(workShape, TopAbs_SOLID); exp.More(); exp.Next())
      {
        args.Append(exp.Current());
      }
      if (args.Extent() < 2)
      {
        result.ok = true;
        result.changed = false;
        result.shape = workShape;
        return result;
      }
      BRepAlgoAPI_Splitter splitter;
      splitter.SetArguments(args);
      splitter.SetNonDestructive(true);
      splitter.SetRunParallel(false);
      splitter.Build();
      if (!splitter.IsDone() || splitter.HasErrors() || splitter.Shape().IsNull())
      {
        result.detail = "Fragmentation failed";
        return result;
      }
      result.ok = true;
      result.changed = true;
      result.shape = splitter.Shape();
      result.history = splitter.History();
      return result;
    }
    }
  }
  catch (const Standard_Failure& ex)
  {
    result.detail = ex.what() ? ex.what() : "Open CASCADE healing failure";
    return result;
  }
  return result;
}

domain::IdMappingSummary buildIdMappingSummary(
  const OccTopologySnapshot& oldTopology,
  const OccPreparedGeometry& newPrepared,
  const std::vector<occ::handle<BRepTools_History>>& histories)
{
  domain::IdMappingSummary summary;

  // Build reverse index from TopoDS_Shape -> new geometryId.
  NCollection_DataMap<TopoDS_Shape, std::string, TopTools_ShapeMapHasher> newShapeIds;
  for (const auto& [newId, newShape] : newPrepared.topologyShapes)
  {
    if (!newShape.IsNull() && !newShapeIds.IsBound(newShape))
    {
      newShapeIds.Bind(newShape, newId);
    }
  }
  std::unordered_set<std::string> newAssemblyPartIds;
  for (const auto& entity : newPrepared.document.entities)
  {
    if (entity.kind == domain::GeometryKind::Assembly || entity.kind == domain::GeometryKind::Part)
    {
      newAssemblyPartIds.insert(entity.id);
    }
  }

  if (!oldTopology.document || !oldTopology.topologyShapes)
  {
    return summary;
  }

  for (const auto& entity : oldTopology.document->entities)
  {
    if (entity.kind == domain::GeometryKind::Assembly || entity.kind == domain::GeometryKind::Part)
    {
      if (newAssemblyPartIds.find(entity.id) != newAssemblyPartIds.end())
      {
        summary.mappings.push_back({entity.id, entity.id});
        ++summary.mappedCount;
      }
      else
      {
        summary.unmappedOldIds.push_back(entity.id);
      }
      continue;
    }

    const auto oldShapeIt = oldTopology.topologyShapes->find(entity.id);
    if (oldShapeIt == oldTopology.topologyShapes->end() || oldShapeIt->second.IsNull())
    {
      summary.unmappedOldIds.push_back(entity.id);
      continue;
    }
    const TopoDS_Shape& oldShape = oldShapeIt->second;

    std::string mappedNewId;
    if (newShapeIds.IsBound(oldShape))
    {
      mappedNewId = newShapeIds.Find(oldShape);
    }
    else
    {
      for (const auto& hist : histories)
      {
        if (hist.IsNull())
        {
          continue;
        }
        const NCollection_List<TopoDS_Shape>& modified = hist->Modified(oldShape);
        for (NCollection_List<TopoDS_Shape>::Iterator it(modified); it.More(); it.Next())
        {
          if (newShapeIds.IsBound(it.Value()))
          {
            mappedNewId = newShapeIds.Find(it.Value());
            break;
          }
        }
        if (!mappedNewId.empty())
        {
          break;
        }
      }
    }

    if (!mappedNewId.empty())
    {
      summary.mappings.push_back({entity.id, mappedNewId});
      ++summary.mappedCount;
    }
    else
    {
      summary.unmappedOldIds.push_back(entity.id);
    }
  }
  return summary;
}
}

OccGeometryHealingService::OccGeometryHealingService(
  std::shared_ptr<OccGeometryRepository> repository)
  : repository_(std::move(repository))
{
}

domain::HealingPlan OccGeometryHealingService::planSafeAutomatic(
  domain::GeometryRevision revision,
  const domain::GeometryValidationReport& report) const
{
  domain::HealingPlan plan;
  plan.targetRevision = revision;
  plan.classification = domain::HealingClassification::SafeAutomatic;
  plan.summaryKey = "geometry.healing.plan.safeAutomatic";

  if (revision == 0 || report.revision != revision ||
      report.status != domain::GeometryValidationReportStatus::Completed)
  {
    return plan;
  }

  std::vector<std::string> tolTargets;
  std::vector<std::string> degTargets;
  std::set<std::string> affectedSet;
  for (const auto& issue : report.issues)
  {
    if (issue.repairability != domain::GeometryIssueRepairability::SafeAutomatic)
    {
      continue;
    }
    if (issue.code == "GEO_EXCESSIVE_TOLERANCE")
    {
      if (!issue.targetId.empty())
      {
        tolTargets.push_back(issue.targetId);
        affectedSet.insert(issue.targetId);
      }
      plan.addressedIssueIds.push_back(issue.id);
    }
    else if (issue.code == "GEO_DEGENERATED_EDGE")
    {
      if (!issue.targetId.empty())
      {
        degTargets.push_back(issue.targetId);
        affectedSet.insert(issue.targetId);
      }
      plan.addressedIssueIds.push_back(issue.id);
    }
  }

  if (!tolTargets.empty())
  {
    plan.actions.push_back({domain::HealingActionKind::FixTolerance, std::move(tolTargets), 0.05});
  }
  if (!degTargets.empty())
  {
    plan.actions.push_back({domain::HealingActionKind::FixDegeneratedEdges, std::move(degTargets), 1.0e-3});
  }
  plan.estimatedAffectedIds.assign(affectedSet.begin(), affectedSet.end());
  return plan;
}

domain::HealingPlan OccGeometryHealingService::planRepair(
  domain::GeometryRevision revision,
  domain::HealingActionKind kind,
  const std::vector<std::string>& targetIds,
  double toleranceMm,
  const std::vector<std::string>& issueIds) const
{
  domain::HealingPlan plan;
  plan.targetRevision = revision;
  plan.classification = domain::healingClassificationFor(kind);
  plan.addressedIssueIds = issueIds;
  plan.estimatedAffectedIds = targetIds;
  plan.actions.push_back({kind, targetIds, toleranceMm});
  plan.summaryKey = plan.classification == domain::HealingClassification::SafeAutomatic
    ? "geometry.healing.plan.safe"
    : "geometry.healing.plan.needsConfirmation";
  return plan;
}

HealingCommitResult OccGeometryHealingService::commitPlan(
  const domain::HealingPlan& plan,
  bool confirmed)
{
  using domain::HealingOperationStatus;
  if (!plan.isValid())
  {
    return {HealingOperationStatus::InvalidPlan, std::nullopt, std::nullopt,
      "Healing plan must specify a positive revision and at least one action"};
  }
  if (plan.classification == domain::HealingClassification::NeedsConfirmation && !confirmed)
  {
    return {HealingOperationStatus::ConfirmationRequired, std::nullopt, std::nullopt,
      "Topology-changing healing requires explicit user confirmation"};
  }
  if (!repository_)
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "Geometry repository is unavailable"};
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const auto xcafSnap = repository_->xcafDocument(plan.targetRevision);
  if (!xcafSnap.document || xcafSnap.document->revision != plan.targetRevision || xcafSnap.xcaf.IsNull())
  {
    const auto currentDoc = repository_->domainDocumentPtr();
    if (currentDoc && currentDoc->revision != plan.targetRevision && currentDoc->revision > 0)
    {
      return {HealingOperationStatus::RevisionMismatch, std::nullopt, std::nullopt,
        "Geometry revision changed before healing could be committed"};
    }
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "No active XCAF geometry document is loaded"};
  }

  const auto oldTopology = repository_->topologySnapshot(plan.targetRevision);
  std::vector<std::uint8_t> beforeBytes;
  if (!serializeOccXcafToBytes(xcafSnap.xcaf, beforeBytes))
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not capture XCAF undo snapshot"};
  }

  const occ::handle<TDocStd_Document> tempDoc = deserializeOccXcafFromBytes(beforeBytes);
  if (tempDoc.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not create isolated temporary XCAF document"};
  }

  const occ::handle<XCAFDoc_ShapeTool> shapeTool =
    XCAFDoc_DocumentTool::ShapeTool(tempDoc->Main());
  if (shapeTool.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "XCAF shape tool is unavailable"};
  }

  bool anyChanged = false;
  std::vector<occ::handle<BRepTools_History>> histories;
  for (const auto& action : plan.actions)
  {
    const auto defLabels = resolveDefinitionLabels(action.targetIds, *xcafSnap.document);
    if (defLabels.empty())
    {
      return {HealingOperationStatus::InvalidPlan, std::nullopt, std::nullopt,
        "No matching part definitions were found for the healing target"};
    }

    for (const auto& defLabelStr : defLabels)
    {
      TDF_Label refLabel;
      TDF_Tool::Label(tempDoc->GetData(), defLabelStr.c_str(), refLabel, false);
      if (refLabel.IsNull())
      {
        return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
          "Target XCAF definition label was not found"};
      }
      const TopoDS_Shape origShape = XCAFDoc_ShapeTool::GetShape(refLabel);
      const auto applied = applySingleActionToShape(origShape, action);
      if (!applied.ok)
      {
        return {HealingOperationStatus::RolledBack, std::nullopt, std::nullopt,
          applied.detail.empty() ? "Healing operation failed and was rolled back" : applied.detail};
      }
      if (applied.changed)
      {
        shapeTool->SetShape(refLabel, applied.shape);
        anyChanged = true;
      }
      if (!applied.history.IsNull())
      {
        histories.push_back(applied.history);
      }
    }
  }

  if (!anyChanged)
  {
    return {HealingOperationStatus::NoChangesNeeded, std::nullopt, std::nullopt,
      "No geometry modifications were required"};
  }

  const domain::GeometryRevision nextRev = repository_->nextRevision();
  const auto prepared = describeOccXcafDocument(
    tempDoc, nextRev, xcafSnap.document->sourceName,
    xcafSnap.document->sourceLengthUnits, false);
  if (!prepared)
  {
    return {HealingOperationStatus::RolledBack, std::nullopt, std::nullopt,
      "Healing produced no displayable geometry; rolled back"};
  }

  const auto [beforeValidSolids, beforeTotalSolids] = countValidAndTotalSolids(*xcafSnap.document);
  const auto [afterValidSolids, afterTotalSolids] = countValidAndTotalSolids(prepared->document);
  if (afterValidSolids < beforeValidSolids ||
      (plan.classification == domain::HealingClassification::SafeAutomatic &&
       afterTotalSolids < beforeTotalSolids))
  {
    return {HealingOperationStatus::RolledBack, std::nullopt, std::nullopt,
      "Healing reduced solid B-Rep validity; original geometry preserved"};
  }

  std::vector<std::uint8_t> afterBytes;
  if (!serializeOccXcafToBytes(tempDoc, afterBytes))
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not serialize healed XCAF snapshot"};
  }

  domain::HealingOperation operation;
  operation.operationId = newOperationUuid();
  operation.actionKind = plan.actions.front().kind;
  operation.classification = plan.classification;
  operation.targetIds = plan.estimatedAffectedIds;
  operation.beforeRevision = plan.targetRevision;
  operation.afterRevision = nextRev;
  operation.addressedIssueIds = plan.addressedIssueIds;
  operation.mappingSummary = buildIdMappingSummary(oldTopology, *prepared, histories);
  operation.confirmed = confirmed;
  operation.succeeded = true;
  operation.resultSummary = "Committed geometry healing";

  if (history_.currentIndex < history_.operations.size())
  {
    history_.operations.resize(history_.currentIndex);
    snapshots_.resize(history_.currentIndex);
  }
  history_.operations.push_back(operation);
  snapshots_.push_back({operation.operationId, std::move(beforeBytes), std::move(afterBytes)});
  history_.currentIndex = history_.operations.size();

  auto committedDoc = prepared->document;
  repository_->replace(
    prepared->xcaf,
    std::move(prepared->document),
    std::move(prepared->records),
    std::move(prepared->topologyShapes),
    true);

  return {HealingOperationStatus::Succeeded, std::move(operation), std::move(committedDoc), {}};
}

HealingUndoRedoResult OccGeometryHealingService::undo(
  domain::GeometryRevision expectedCurrentRevision)
{
  using domain::HealingOperationStatus;
  if (!repository_)
  {
    return {HealingOperationStatus::Unavailable};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto currentDoc = repository_->domainDocument();
  if (currentDoc.revision == 0)
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt, "No geometry loaded"};
  }
  if (currentDoc.revision != expectedCurrentRevision)
  {
    return {HealingOperationStatus::RevisionMismatch, std::nullopt, std::nullopt,
      "Current geometry revision does not match undo request"};
  }
  if (!history_.canUndo() || history_.currentIndex > snapshots_.size())
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "No healing operation is available to undo"};
  }

  const std::size_t idx = history_.currentIndex - 1;
  const auto restoredXcaf = deserializeOccXcafFromBytes(snapshots_[idx].beforeXcafBytes);
  if (restoredXcaf.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not deserialize undo XCAF snapshot"};
  }

  const domain::GeometryRevision nextRev = repository_->nextRevision();
  const auto prepared = describeOccXcafDocument(
    restoredXcaf, nextRev, currentDoc.sourceName, currentDoc.sourceLengthUnits, false);
  if (!prepared)
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Restored undo snapshot has no displayable geometry"};
  }

  --history_.currentIndex;
  auto restoredDoc = prepared->document;
  repository_->replace(
    prepared->xcaf,
    std::move(prepared->document),
    std::move(prepared->records),
    std::move(prepared->topologyShapes),
    true);
  return {HealingOperationStatus::Succeeded, history_.operations[idx], std::move(restoredDoc), {}};
}

HealingUndoRedoResult OccGeometryHealingService::redo(
  domain::GeometryRevision expectedCurrentRevision)
{
  using domain::HealingOperationStatus;
  if (!repository_)
  {
    return {HealingOperationStatus::Unavailable};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto currentDocPtr = repository_->domainDocumentPtr();
  if (!currentDocPtr || currentDocPtr->revision == 0)
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt, "No geometry loaded"};
  }
  if (currentDocPtr->revision != expectedCurrentRevision)
  {
    return {HealingOperationStatus::RevisionMismatch, std::nullopt, std::nullopt,
      "Current geometry revision does not match redo request"};
  }
  if (!history_.canRedo() || history_.currentIndex >= snapshots_.size())
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "No healing operation is available to redo"};
  }

  const std::size_t idx = history_.currentIndex;
  const auto restoredXcaf = deserializeOccXcafFromBytes(snapshots_[idx].afterXcafBytes);
  if (restoredXcaf.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not deserialize redo XCAF snapshot"};
  }

  const domain::GeometryRevision nextRev = repository_->nextRevision();
  const auto prepared = describeOccXcafDocument(
    restoredXcaf, nextRev, currentDocPtr->sourceName, currentDocPtr->sourceLengthUnits, false);
  if (!prepared)
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Restored redo snapshot has no displayable geometry"};
  }

  ++history_.currentIndex;
  auto restoredDoc = prepared->document;
  repository_->replace(
    prepared->xcaf,
    std::move(prepared->document),
    std::move(prepared->records),
    std::move(prepared->topologyShapes),
    true);
  return {HealingOperationStatus::Succeeded, history_.operations[idx], std::move(restoredDoc), {}};
}

domain::HealingHistory OccGeometryHealingService::history() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return history_;
}

std::vector<HealingUndoSnapshot> OccGeometryHealingService::reachableSnapshots() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshots_;
}

void OccGeometryHealingService::clearHistory()
{
  std::lock_guard<std::mutex> lock(mutex_);
  history_ = {};
  snapshots_.clear();
}

void OccGeometryHealingService::restoreHistory(
  domain::HealingHistory history,
  std::vector<HealingUndoSnapshot> snapshots)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (history.operations.size() != snapshots.size() ||
      history.currentIndex > history.operations.size())
  {
    history_ = {};
    snapshots_.clear();
    return;
  }
  history_ = std::move(history);
  snapshots_ = std::move(snapshots);
}
}
