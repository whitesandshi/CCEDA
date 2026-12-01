#include "MainWindow.h"

#include "GeometryValidationPanel.h"
#include "MeshingTaskPanel.h"
#include "NamedGroupsPanel.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QAction>
#include <QMessageBox>
#include <QStatusBar>

#include <utility>

namespace cceda::ui
{
namespace
{
QString healingActionName(domain::HealingActionKind kind)
{
  using domain::HealingActionKind;
  switch (kind)
  {
  case HealingActionKind::FixTolerance:
    return MainWindow::tr("Limit Excessive Tolerances");
  case HealingActionKind::FixDegeneratedEdges:
    return MainWindow::tr("Repair Degenerated Edges");
  case HealingActionKind::FixShape:
    return MainWindow::tr("Shape Repair");
  case HealingActionKind::SewFaces:
    return MainWindow::tr("Sew Open Faces / Shells");
  case HealingActionKind::SolidifyShells:
    return MainWindow::tr("Solidify Closed Shells");
  case HealingActionKind::RemoveSmallFeatures:
    return MainWindow::tr("Remove Small Features");
  case HealingActionKind::FragmentSolids:
    return MainWindow::tr("Fragment / Imprint Solids");
  case HealingActionKind::RepairInvalidBrep:
    return MainWindow::tr("Repair Invalid B-Rep");
  }
  return MainWindow::tr("Geometry Repair");
}
}

void MainWindow::autoHealSafeIssues(
  domain::GeometryRevision revision,
  const domain::GeometryValidationReport& report)
{
  if (!healingService_ || healingActive_ || meshingActive_ || importProgress_ || projectProgress_
      || meshPresentationPending_ || revision == 0 || revision != document_.revision)
  {
    return;
  }
  const auto plan = healingService_->planSafeAutomatic(revision, report);
  if (!plan.isValid())
  {
    statusBar()->showMessage(tr("No safe automatic repairs apply to the current issues"));
    return;
  }
  runHealingPlan(plan, false);
}

void MainWindow::repairSelectedIssue(
  domain::GeometryRevision revision,
  const domain::GeometryIssue& issue)
{
  if (!healingService_ || healingActive_ || meshingActive_ || importProgress_ || projectProgress_
      || meshPresentationPending_ || revision == 0 || revision != document_.revision)
  {
    return;
  }

  domain::HealingActionKind kind = domain::HealingActionKind::FixShape;
  double toleranceMm = 1.0e-3;
  if (issue.code == "GEO_EXCESSIVE_TOLERANCE")
  {
    kind = domain::HealingActionKind::FixTolerance;
    toleranceMm = 0.05;
  }
  else if (issue.code == "GEO_DEGENERATED_EDGE")
  {
    kind = domain::HealingActionKind::FixDegeneratedEdges;
  }
  else if (issue.code == "GEO_OPEN_SHELL")
  {
    kind = domain::HealingActionKind::SewFaces;
  }
  else if (issue.code == "GEO_SMALL_EDGE" || issue.code == "GEO_SMALL_FACE")
  {
    kind = domain::HealingActionKind::RemoveSmallFeatures;
    toleranceMm = 1.0e-2;
  }
  else if (issue.code == "GEO_SOLID_OVERLAP" || issue.code == "GEO_INTERFACE_GAP")
  {
    kind = domain::HealingActionKind::FragmentSolids;
  }
  else if (issue.code == "GEO_INVALID_BREP")
  {
    kind = domain::HealingActionKind::RepairInvalidBrep;
    toleranceMm = 1.0e-2;
  }
  else
  {
    statusBar()->showMessage(tr("No automatic repair action is registered for %1")
      .arg(QString::fromStdString(issue.code)));
    return;
  }

  const auto targets = !issue.targetIds.empty()
    ? issue.targetIds
    : (issue.targetId.empty() ? std::vector<std::string>{} : std::vector<std::string>{issue.targetId});
  const std::vector<std::string> issueIds = issue.id.empty()
    ? std::vector<std::string>{}
    : std::vector<std::string>{issue.id};
  const auto plan = healingService_->planRepair(revision, kind, targets, toleranceMm, issueIds);
  if (!plan.isValid())
  {
    statusBar()->showMessage(tr("Could not build a repair plan for the selected issue"));
    return;
  }

  bool confirmed = false;
  if (plan.classification == domain::HealingClassification::NeedsConfirmation)
  {
    QString targetSummary;
    if (plan.estimatedAffectedIds.empty())
    {
      targetSummary = tr("All document parts");
    }
    else
    {
      QStringList names;
      for (const auto& id : plan.estimatedAffectedIds)
      {
        names.append(QString::fromStdString(id));
      }
      targetSummary = names.join(", ");
    }
    const auto answer = QMessageBox::question(
      this,
      tr("Confirm Topology Repair"),
      tr("Apply \"%1\" to:\n%2\n\nThis operation may change B-Rep topology, assign a new "
         "geometry revision, and mark any existing mesh stale. Continue?")
        .arg(healingActionName(kind), targetSummary),
      QMessageBox::Yes | QMessageBox::No,
      QMessageBox::No);
    if (answer != QMessageBox::Yes)
    {
      statusBar()->showMessage(tr("Geometry repair cancelled"));
      return;
    }
    confirmed = true;
  }
  runHealingPlan(plan, confirmed);
}

void MainWindow::runHealingPlan(const domain::HealingPlan& plan, bool confirmed)
{
  if (!healingService_ || healingActive_)
  {
    return;
  }
  healingActive_ = true;
  geometryValidationPanel_->setHealingBusy(true);
  updateProjectActions();
  updateHealingActions();
  generateMeshAction_->setEnabled(false);
  meshingPanel_->setGenerationBlocked(true);
  statusBar()->showMessage(tr("Applying geometry repair..."));
  appendLog(tr("Geometry repair started for revision %1").arg(plan.targetRevision));

  const auto service = healingService_;
  healingCommitWatcher_.setFuture(QtConcurrent::run([service, plan, confirmed] {
    try
    {
      return service->commitPlan(plan, confirmed);
    }
    catch (...)
    {
      return geometry::HealingCommitResult{
        domain::HealingOperationStatus::Failed, std::nullopt, std::nullopt,
        tr("Unexpected error during geometry repair").toStdString()};
    }
  }));
}

void MainWindow::undoGeometryRepair()
{
  if (!healingService_ || healingActive_ || meshingActive_ || importProgress_ || projectProgress_
      || meshPresentationPending_ || document_.revision == 0)
  {
    return;
  }
  healingActive_ = true;
  geometryValidationPanel_->setHealingBusy(true);
  updateProjectActions();
  updateHealingActions();
  generateMeshAction_->setEnabled(false);
  meshingPanel_->setGenerationBlocked(true);
  statusBar()->showMessage(tr("Undoing geometry repair..."));

  const auto service = healingService_;
  const auto revision = document_.revision;
  healingUndoRedoWatcher_.setFuture(QtConcurrent::run([service, revision] {
    try
    {
      return service->undo(revision);
    }
    catch (...)
    {
      return geometry::HealingUndoRedoResult{
        domain::HealingOperationStatus::Failed, std::nullopt, std::nullopt,
        tr("Unexpected error during undo").toStdString()};
    }
  }));
}

void MainWindow::redoGeometryRepair()
{
  if (!healingService_ || healingActive_ || meshingActive_ || importProgress_ || projectProgress_
      || meshPresentationPending_ || document_.revision == 0)
  {
    return;
  }
  healingActive_ = true;
  geometryValidationPanel_->setHealingBusy(true);
  updateProjectActions();
  updateHealingActions();
  generateMeshAction_->setEnabled(false);
  meshingPanel_->setGenerationBlocked(true);
  statusBar()->showMessage(tr("Redoing geometry repair..."));

  const auto service = healingService_;
  const auto revision = document_.revision;
  healingUndoRedoWatcher_.setFuture(QtConcurrent::run([service, revision] {
    try
    {
      return service->redo(revision);
    }
    catch (...)
    {
      return geometry::HealingUndoRedoResult{
        domain::HealingOperationStatus::Failed, std::nullopt, std::nullopt,
        tr("Unexpected error during redo").toStdString()};
    }
  }));
}

void MainWindow::healingCommitFinished()
{
  auto result = healingCommitWatcher_.future().takeResult();
  applyGeometryHealingOutcome(
    result.status,
    result.operation,
    std::move(result.document),
    result.detail,
    tr("Geometry Repair"));
}

void MainWindow::healingUndoRedoFinished()
{
  auto result = healingUndoRedoWatcher_.future().takeResult();
  applyGeometryHealingOutcome(
    result.status,
    result.operation,
    std::move(result.document),
    result.detail,
    tr("Geometry History"));
}

void MainWindow::applyGeometryHealingOutcome(
  domain::HealingOperationStatus status,
  const std::optional<domain::HealingOperation>& operation,
  std::optional<domain::GeometryDocument> newDocument,
  const std::string& detail,
  const QString& actionLabel)
{
  healingActive_ = false;
  geometryValidationPanel_->setHealingBusy(false);
  meshingPanel_->setGenerationBlocked(false);
  updateProjectActions();

  if (status == domain::HealingOperationStatus::Succeeded && newDocument)
  {
    document_ = std::move(*newDocument);
    projectState_.commitGeometryChange();
    if (meshingPanel_)
    {
      const auto currentConstraints = meshingPanel_->localConstraints();
      if (!currentConstraints.empty())
      {
        const domain::IdMappingSummary emptyMapping;
        const auto remapped = domain::remapMeshConstraints(
          currentConstraints,
          operation ? operation->mappingSummary : emptyMapping,
          document_);
        meshingPanel_->applyLocalConstraints(remapped.constraints);
        if (!remapped.droppedTargetIds.empty())
        {
          appendLog(tr("Local sizing constraints remapped: %1 retained, %2 dropped after geometry change")
            .arg(static_cast<qulonglong>(remapped.constraints.size()))
            .arg(static_cast<qulonglong>(remapped.droppedTargetIds.size())));
        }
      }
    }
    if (namedGroupsPanel_)
    {
      const auto currentGroups = namedGroupsPanel_->namedGroups();
      if (!currentGroups.empty())
      {
        const domain::IdMappingSummary emptyMapping;
        const auto remappedGroups = domain::remapMeshNamedGroups(
          currentGroups,
          operation ? operation->mappingSummary : emptyMapping,
          document_);
        namedGroupsPanel_->applyNamedGroups(remappedGroups.groups);
        if (!remappedGroups.droppedTargetIds.empty()
          || !remappedGroups.droppedGroupNames.empty())
        {
          appendLog(tr("Named groups remapped: %1 group(s) retained, %2 target(s) dropped, %3 empty group(s) removed")
            .arg(static_cast<qulonglong>(remappedGroups.groups.size()))
            .arg(static_cast<qulonglong>(remappedGroups.droppedTargetIds.size()))
            .arg(static_cast<qulonglong>(remappedGroups.droppedGroupNames.size())));
        }
      }
    }
    displayProjectGeometry();
    setProjectDirty(true);
    updateMeshExportAction();
    updateHealingActions();
    if (operation)
    {
      appendLog(tr("%1 succeeded (rev %2 -> %3, mapped %4, unmapped %5)")
        .arg(actionLabel)
        .arg(operation->beforeRevision)
        .arg(operation->afterRevision)
        .arg(operation->mappingSummary.mappedCount)
        .arg(operation->mappingSummary.unmappedOldIds.size()));
    }
    statusBar()->showMessage(tr("%1 applied (geometry revision %2)")
      .arg(actionLabel)
      .arg(document_.revision));
    return;
  }

  generateMeshAction_->setEnabled(hasMeshableGeometry());
  updateHealingActions();
  updateMeshExportAction();

  if (status == domain::HealingOperationStatus::NoChangesNeeded)
  {
    statusBar()->showMessage(tr("No geometry changes were required"));
    appendLog(tr("%1: no changes needed").arg(actionLabel));
    return;
  }

  const QString reason = detail.empty()
    ? tr("The geometry repair could not be applied; original geometry is preserved.")
    : QString::fromStdString(detail);
  appendLog(tr("%1 failed: %2").arg(actionLabel, reason));
  statusBar()->showMessage(tr("%1 failed").arg(actionLabel));
  QMessageBox::warning(this, actionLabel, reason);
}

void MainWindow::updateHealingActions()
{
  const bool canMutate = healingService_ && !healingActive_ && !meshingActive_
    && !importProgress_ && !projectProgress_ && !meshPresentationPending_;
  const auto hist = healingService_ ? healingService_->history() : domain::HealingHistory{};
  const bool canUndo = canMutate && hist.canUndo();
  const bool canRedo = canMutate && hist.canRedo();
  if (undoRepairAction_)
  {
    undoRepairAction_->setEnabled(canUndo);
  }
  if (redoRepairAction_)
  {
    redoRepairAction_->setEnabled(canRedo);
  }
  if (geometryValidationPanel_)
  {
    geometryValidationPanel_->setUndoRedoState(hist.canUndo(), hist.canRedo());
  }
}
}
