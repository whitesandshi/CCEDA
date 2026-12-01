#include "MainWindow.h"

#include "GeometryValidationPanel.h"
#include "MeshingTaskPanel.h"
#include "QualityInspectionPanel.h"
#include "domain/MeshingValidationGate.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QDateTime>
#include <QDir>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>
#include <filesystem>
#include <unordered_set>
#include <utility>

namespace cceda::ui
{
namespace
{
void appendUniqueIds(std::vector<std::string>& destination,
                     const std::vector<std::string>& additions)
{
  std::unordered_set<std::string> seen(destination.begin(), destination.end());
  for (const std::string& id : additions)
  {
    if (!id.empty() && seen.insert(id).second)
    {
      destination.push_back(id);
    }
  }
}

QString formatTargetListSummary(const QStringList& ids, const QString& moreTemplate)
{
  constexpr int MaxListedTargets = 10;
  QStringList shown;
  const int shownCount = std::min<int>(static_cast<int>(ids.size()), MaxListedTargets);
  for (int i = 0; i < shownCount; ++i)
  {
    shown.append(ids[i]);
  }
  if (ids.size() > MaxListedTargets)
  {
    shown.append(moreTemplate.arg(static_cast<qulonglong>(ids.size() - MaxListedTargets)));
  }
  return shown.join(", ");
}
}

void MainWindow::startMeshing(std::vector<std::string> excludedSolidIds)
{
  if (meshingActive_ || importProgress_ || projectProgress_ || meshPresentationPending_ ||
      healingActive_ || snapshotService_ == nullptr || meshingController_ == nullptr)
  {
    return;
  }
  if (!hasMeshableGeometry())
  {
    meshingPanel_->showFailure(tr("MESH_GEOMETRY_UNAVAILABLE"),
                               tr("Import a valid, meshable STEP solid before generating a mesh."));
    return;
  }

  const auto gate = domain::evaluateMeshingValidationGate(
    document_,
    geometryValidationPanel_ ? geometryValidationPanel_->latestReport() : std::nullopt,
    meshingPanel_->mode());
  if (gate.status == domain::MeshingGateStatus::BlockedFatalIssue)
  {
    const QString detail = tr("Geometry validation reported a fatal issue. Repair the geometry before meshing.");
    meshingPanel_->showFailure("MESH_GEOMETRY_FATAL_ERROR", detail);
    appendLog(tr("MESH_GEOMETRY_FATAL_ERROR: %1").arg(detail));
    return;
  }
  if (gate.status == domain::MeshingGateStatus::BlockedConformalError)
  {
    const QString detail = tr("Conformal multi-region meshing is blocked by %1 geometry error(s). Repair the issues or switch to independent-Solid mode.")
      .arg(static_cast<qulonglong>(gate.blockedTargetIds.size()));
    meshingPanel_->showFailure("MESH_CONFORMAL_BLOCKED_BY_ERRORS", detail);
    appendLog(tr("MESH_CONFORMAL_BLOCKED_BY_ERRORS: %1").arg(detail));
    return;
  }
  if (gate.status == domain::MeshingGateStatus::BlockedNoMeshableSolids)
  {
    meshingPanel_->showFailure("MESH_GEOMETRY_UNAVAILABLE",
                               tr("No valid, unblocked meshable solids remain for meshing."));
    return;
  }
  if (gate.status == domain::MeshingGateStatus::ConfirmSkipBlockedSolids)
  {
    const std::unordered_set<std::string> alreadyExcluded(
      excludedSolidIds.cbegin(), excludedSolidIds.cend());
    const bool hasUnconfirmedBlocked = std::any_of(
      gate.blockedTargetIds.cbegin(), gate.blockedTargetIds.cend(),
      [&](const std::string& id) { return alreadyExcluded.count(id) == 0; });
    if (hasUnconfirmedBlocked)
    {
      constexpr std::size_t MaxListedTargets = 10;
      QStringList blockedNames;
      const std::size_t shownCount = std::min(gate.blockedTargetIds.size(), MaxListedTargets);
      for (std::size_t i = 0; i < shownCount; ++i)
      {
        blockedNames.append(QString::fromStdString(gate.blockedTargetIds[i]));
      }
      if (gate.blockedTargetIds.size() > MaxListedTargets)
      {
        blockedNames.append(tr("... (+%1 more)").arg(
          static_cast<qulonglong>(gate.blockedTargetIds.size() - MaxListedTargets)));
      }
      const std::unordered_set<std::string> blockedSet(
        gate.blockedTargetIds.cbegin(), gate.blockedTargetIds.cend());
      std::size_t remainingValidCount = 0;
      for (const domain::GeometryEntity& entity : document_.entities)
      {
        if (entity.kind == domain::GeometryKind::Solid
            && entity.valid && entity.meshable
            && blockedSet.count(entity.id) == 0
            && alreadyExcluded.count(entity.id) == 0)
        {
          ++remainingValidCount;
        }
      }
      const auto answer = QMessageBox::question(
        this,
        tr("Skip Blocked Solids?"),
        tr("Geometry validation blocked %1 target(s):\n%2\n\nSkip blocked solids and mesh the remaining %3 valid solid(s) in independent mode?")
          .arg(static_cast<qulonglong>(gate.blockedTargetIds.size()))
          .arg(blockedNames.join(", "))
          .arg(static_cast<qulonglong>(remainingValidCount)),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
      if (answer != QMessageBox::Yes)
      {
        statusBar()->showMessage(tr("Meshing cancelled before skipping blocked solids"));
        return;
      }
      appendUniqueIds(excludedSolidIds, gate.blockedTargetIds);
    }
  }

  if (gate.overlapWarningCount > 0)
  {
    appendLog(tr("Warning: %1 solid overlap issue(s) involving %2 solid(s) detected. Proceeding in independent-Solid mode; resolve overlaps before conformal meshing.")
      .arg(static_cast<qulonglong>(gate.overlapWarningCount))
      .arg(static_cast<qulonglong>(gate.overlapTargetIds.size())));
  }

  meshingPanel_->commitSettingsEdits();
  auto snapshotDirectory =
      std::make_unique<QTemporaryDir>(QDir(QDir::tempPath()).filePath("cceda-snapshot-XXXXXX"));
  if (!snapshotDirectory->isValid())
  {
    meshingPanel_->showFailure(tr("MESH_SNAPSHOT_DIRECTORY_FAILED"),
                               tr("Could not create a temporary geometry snapshot directory."));
    appendLog(tr("Meshing could not create a snapshot directory."));
    return;
  }

  pendingMeshJobId_ = "mesh-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
  pendingMeshStartedAtUtc_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  pendingMeshJobKind_ = domain::MeshJobKind::Generate;
  pendingMeshSettings_ = currentPanelMeshSettings();
  pendingMeshConstraints_ = meshingPanel_->localConstraints();
  pendingMeshSettingsDigest_ = persistence::computeMeshSettingsDigest(
    *pendingMeshSettings_, *pendingMeshConstraints_);
  pendingExcludedSolidIds_ = excludedSolidIds;
  snapshotDirectory_ = std::move(snapshotDirectory);
  snapshotCancellationRequested_ = false;
  lastMeshingStage_.clear();
  meshingActive_ = true;
  qualityPanel_->setColoringAvailable(false);
  updateMeshExportAction();
  generateMeshAction_->setEnabled(false);
  optimizeMeshAction_->setEnabled(false);
  cancelMeshAction_->setEnabled(true);
  outputTabs_->setCurrentWidget(meshingPanel_);
  meshingPanel_->showPreparing();
  statusBar()->showMessage(tr("Preparing geometry snapshot..."));
  appendLog(tr("Meshing started: %1").arg(pendingMeshJobId_));

  const geometry::GeometrySnapshotRequest request{
      projectState_.geometryRevision(),
      std::filesystem::path(snapshotDirectory_->path().toStdWString()),
      meshingConfiguration_.maximumGeometryBytes,
      meshingPanel_->mode(),
      std::move(excludedSolidIds),
  };
  const auto service = snapshotService_;
  snapshotWatcher_.setFuture(
      QtConcurrent::run([service, request] { return service->createSnapshot(request); }));
}

void MainWindow::startMeshOptimization()
{
  if (meshingActive_ || importProgress_ || projectProgress_ || meshPresentationPending_
      || healingActive_ || meshingController_ == nullptr
      || (meshExportController_ != nullptr && meshExportController_->isRunning()))
  {
    return;
  }
  if (projectState_.meshState() != domain::MeshState::Ready
      || projectState_.currentMesh() == nullptr
      || projectState_.meshRevision() == 0)
  {
    meshingPanel_->showFailure(tr("MESH_OPTIMIZATION_UNAVAILABLE"),
                               tr("Generate a valid current mesh before optimizing."));
    return;
  }

  meshingPanel_->commitSettingsEdits();
  pendingMeshJobId_ = "opt-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
  pendingMeshStartedAtUtc_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  pendingMeshJobKind_ = domain::MeshJobKind::Optimize;
  pendingMeshSettings_.reset();
  pendingMeshConstraints_.reset();
  pendingMeshSettingsDigest_ = persistence::computeMeshSettingsDigest(
    currentPanelMeshSettings(), meshingPanel_->localConstraints());
  snapshotCancellationRequested_ = false;
  lastMeshingStage_.clear();
  meshingActive_ = true;
  qualityPanel_->setColoringAvailable(false);
  updateMeshExportAction();
  generateMeshAction_->setEnabled(false);
  optimizeMeshAction_->setEnabled(false);
  cancelMeshAction_->setEnabled(true);
  outputTabs_->setCurrentWidget(meshingPanel_);
  meshingPanel_->showOptimizingPreparing();
  statusBar()->showMessage(tr("Preparing mesh optimization..."));
  appendLog(tr("Mesh optimization started: %1").arg(pendingMeshJobId_));

  const application::MeshOptimizationJobSubmission submission{
      pendingMeshJobId_,
      {
          projectState_.meshRevision(),
          projectState_.geometryRevision(),
          meshingPanel_->optimizationMode(),
          meshingPanel_->settings().maximumThreads,
          meshingPanel_->optimizationBackend(),
      },
      meshingPanel_->resourceLimits(),
  };
  if (const auto failure = meshingController_->optimize(submission))
  {
    meshingFailed(*failure);
  }
}

void MainWindow::optimizationCompleted(
  const application::MeshOptimizationJobResult& result)
{
  meshingPanel_->showOptimizationResult(result);
  domain::MeshJobSummary summary;
  summary.jobId = result.jobId.toStdString();
  summary.kind = domain::MeshJobKind::Optimize;
  summary.startedAtUtc = pendingMeshStartedAtUtc_.isEmpty()
    ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString()
    : pendingMeshStartedAtUtc_.toStdString();
  summary.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString();
  summary.sourceGeometryRevision = result.optimization.request.sourceGeometryRevision;
  summary.resultingMeshRevision = result.optimization.resultingMeshRevision;
  summary.outcome = result.optimization.rolledBack
    ? domain::MeshJobOutcome::RolledBack : domain::MeshJobOutcome::Succeeded;
  summary.settingsDigest = pendingMeshSettingsDigest_;
  summary.attemptCount = 1;
  summary.nodeCount = result.nodeCount;
  summary.triangleCount = result.triangleCount;
  summary.tetrahedronCount = result.tetrahedronCount;
  summary.elapsedMilliseconds = result.elapsedMilliseconds;
  summary.peakWorkingSetBytes = result.peakWorkingSetBytes;
  if (result.optimization.rolledBack)
  {
    summary.errorCode = "MESH_OPTIMIZATION_ROLLED_BACK";
  }
  recordMeshTaskSummary(std::move(summary));
  if (result.optimization.rolledBack)
  {
    const QString reason = result.optimization.rollbackReason.empty()
      ? tr("Optimization degraded mesh quality.")
      : QString::fromStdString(result.optimization.rollbackReason);
    statusBar()->showMessage(tr("Optimization rolled back: original mesh preserved"));
    appendLog(tr("Mesh optimization rolled back (revision %1 preserved): %2")
                  .arg(result.optimization.resultingMeshRevision)
                  .arg(reason));
    finishMeshingTask();
    return;
  }

  setProjectDirty(true);
  displayAcceptedQuality(result.quality);
  updateSettingsMismatchMarkers();
  appendLog(tr("Mesh optimized: revision %1 -> %2, %3 nodes, %4 triangles, %5 tetrahedra")
                .arg(result.optimization.request.targetMeshRevision)
                .arg(result.optimization.resultingMeshRevision)
                .arg(static_cast<qulonglong>(result.nodeCount))
                .arg(static_cast<qulonglong>(result.triangleCount))
                .arg(static_cast<qulonglong>(result.tetrahedronCount)));
  finishMeshingTask();
  prepareCurrentMeshPresentation();
}

void MainWindow::snapshotFinished()
{
  const geometry::GeometrySnapshotResult result = snapshotWatcher_.result();
  if (!meshingActive_)
  {
    return;
  }
  if (snapshotCancellationRequested_)
  {
    const application::MeshingJobCancellation cancellation{
        pendingMeshJobId_,
        projectState_.geometryRevision(),
        tr("User requested cancellation"),
        "preparing-snapshot",
        false,
    };
    meshingPanel_->showCancelled(cancellation);
    statusBar()->showMessage(tr("Meshing cancelled"));
    appendLog(tr("Meshing cancelled while preparing the geometry snapshot."));
    finishMeshingTask();
    return;
  }
  if (!result.succeeded())
  {
    const QString detail = result.detail.empty() ? tr("The geometry snapshot could not be created.")
                                                 : QString::fromStdString(result.detail);
    meshingPanel_->showFailure("MESH_GEOMETRY_SNAPSHOT_FAILED", detail);
    statusBar()->showMessage(tr("Meshing failed"));
    appendLog(tr("MESH_GEOMETRY_SNAPSHOT_FAILED: %1").arg(detail));
    finishMeshingTask();
    return;
  }

  const geometry::GeometrySnapshot& snapshot = *result.snapshot;
  if (snapshot.sourceGeometryRevision != projectState_.geometryRevision())
  {
    const QString detail = tr("Geometry changed while the mesh snapshot was being prepared.");
    meshingPanel_->showFailure("MESH_GEOMETRY_STALE", detail);
    statusBar()->showMessage(tr("Meshing stopped: geometry changed"));
    appendLog(tr("MESH_GEOMETRY_STALE: %1").arg(detail));
    finishMeshingTask();
    return;
  }

  const application::MeshingJobSubmission submission{
      pendingMeshJobId_,
      QString::fromStdWString(snapshot.geometryPath.wstring()),
      QString::fromStdWString(snapshot.geometryMapPath.wstring()),
      QString::fromStdString(snapshot.geometrySha256),
      QString::fromStdString(snapshot.geometryMapSha256),
      meshingPanel_->settings(),
      meshingPanel_->resourceLimits(),
      meshingPanel_->retryPolicy(),
      meshingPanel_->mode(),
      pendingMeshConstraints_.value_or(meshingPanel_->localConstraints()),
  };
  if (const auto failure = meshingController_->submit(submission))
  {
    meshingFailed(*failure);
    return;
  }
  appendLog(tr("Geometry snapshot verified and submitted to the meshing worker."));
}

void MainWindow::cancelMeshing()
{
  if (!meshingActive_)
  {
    return;
  }
  if (snapshotWatcher_.isRunning())
  {
    snapshotCancellationRequested_ = true;
    meshingPanel_->showCancelling();
    cancelMeshAction_->setEnabled(false);
    statusBar()->showMessage(tr("Cancelling meshing..."));
    appendLog(tr("Cancellation requested while preparing the geometry snapshot."));
    return;
  }
  if (meshingController_ == nullptr || !meshingController_->isRunning())
  {
    return;
  }

  if (const auto failure = meshingController_->cancel(tr("User requested cancellation"), 5'000))
  {
    appendLog(tr("%1: %2").arg(failure->code, failure->detail));
    statusBar()->showMessage(tr("Could not cancel the active meshing task"));
    cancelMeshAction_->setEnabled(meshingController_->isRunning());
  }
}

void MainWindow::meshingSucceeded(const application::ExperimentalMeshingJobResult& result)
{
  meshingPanel_->showSucceeded(result);
  if (pendingMeshSettings_)
  {
    committedMeshSettings_ = pendingMeshSettings_;
  }
  else
  {
    committedMeshSettings_ = currentPanelMeshSettings();
  }
  if (pendingMeshConstraints_)
  {
    committedMeshConstraints_ = pendingMeshConstraints_;
  }
  else
  {
    committedMeshConstraints_ = meshingPanel_->localConstraints();
  }
  domain::MeshJobSummary summary;
  summary.jobId = result.jobId.toStdString();
  summary.kind = domain::MeshJobKind::Generate;
  summary.startedAtUtc = pendingMeshStartedAtUtc_.isEmpty()
    ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString()
    : pendingMeshStartedAtUtc_.toStdString();
  summary.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString();
  summary.sourceGeometryRevision = result.sourceGeometryRevision;
  summary.resultingMeshRevision = result.committedMeshRevision;
  summary.outcome = domain::MeshJobOutcome::Succeeded;
  summary.settingsDigest = pendingMeshSettingsDigest_;
  summary.attemptCount = result.attemptCount;
  summary.nodeCount = result.nodeCount;
  summary.triangleCount = result.triangleCount;
  summary.tetrahedronCount = result.tetrahedronCount;
  summary.elapsedMilliseconds = result.elapsedMilliseconds;
  summary.peakWorkingSetBytes = result.peakWorkingSetBytes;
  recordMeshTaskSummary(std::move(summary));
  setProjectDirty(true);
  displayAcceptedQuality(result.quality);
  updateSettingsMismatchMarkers();
  appendLog(tr("Mesh committed: revision %1, %2 nodes, %3 triangles, %4 tetrahedra")
                .arg(result.committedMeshRevision)
                .arg(static_cast<qulonglong>(result.nodeCount))
                .arg(static_cast<qulonglong>(result.triangleCount))
                .arg(static_cast<qulonglong>(result.tetrahedronCount)));
  finishMeshingTask();
  prepareCurrentMeshPresentation();
}

void MainWindow::prepareCurrentMeshPresentation()
{
  if (meshPresentationPending_)
  {
    appendLog(tr("Mesh surface preparation is already running."));
    return;
  }

  const std::shared_ptr<const domain::MeshModel> mesh = projectState_.currentMeshHandle();
  auto coloring = qualityPanel_->coloringRequest();
  if (coloring && mesh && acceptedQuality_ && acceptedQuality_->elementMetrics
    && acceptedQuality_->meshRevision == mesh->meshRevision
    && acceptedQuality_->sourceGeometryRevision == mesh->sourceGeometryRevision)
  {
    coloring->cachedReport = acceptedQuality_->elementMetrics;
  }
  qualityPanel_->setColoringAvailable(false);
  qualityPanel_->setIssueOnlyDisplayAvailable(false);
  viewportController_->clearMeshPresentation();
  {
    const QSignalBlocker blocker(meshSurfaceAction_);
    meshSurfaceAction_->setChecked(false);
  }
  meshSurfaceAction_->setEnabled(false);
  if (mesh == nullptr)
  {
    statusBar()->showMessage(tr("Mesh committed, but no current mesh is available"));
    appendLog(tr("Mesh surface preparation skipped: current mesh is unavailable."));
    return;
  }

  generateMeshAction_->setEnabled(false);
  optimizeMeshAction_->setEnabled(false);
  meshingPanel_->setGenerationBlocked(true);
  statusBar()->showMessage(tr("Preparing mesh surface..."));
  appendLog(tr("Preparing mesh surface for revision %1.").arg(mesh->meshRevision));
  const auto controller = viewportController_;
  const std::vector<domain::MeshElementId> locatableElementIds =
    meshIssueElementIds_;
  meshPresentationPending_ = true;
  updateProjectActions();
  meshPresentationWatcher_.setFuture(QtConcurrent::run(
    [controller, mesh, locatableElementIds, coloring] {
      try
      {
        return controller->prepareMeshPresentation(
          *mesh, locatableElementIds, coloring);
      }
      catch (...)
      {
        return visualization::PreparedMeshPresentationPtr{};
      }
    }));
}

void MainWindow::locateMeshElement(
  domain::MeshRevision meshRevision,
  domain::MeshElementId elementId)
{
  const std::shared_ptr<const domain::MeshModel> mesh =
    projectState_.currentMeshHandle();
  if (projectState_.meshState() != domain::MeshState::Ready
    || mesh == nullptr
    || mesh->meshRevision != meshRevision
    || mesh->sourceGeometryRevision != projectState_.geometryRevision())
  {
    statusBar()->showMessage(tr("Cannot locate an issue from a stale mesh"));
    return;
  }
  if (!meshSurfaceAction_->isEnabled())
  {
    statusBar()->showMessage(tr("Mesh surface is not ready for issue location"));
    return;
  }
  if (!meshSurfaceAction_->isChecked())
  {
    meshSurfaceAction_->setChecked(true);
  }
  if (!viewportController_->highlightMeshElement(meshRevision, elementId))
  {
    statusBar()->showMessage(tr("The selected mesh element is unavailable"));
    return;
  }
  statusBar()->showMessage(
      tr("Located mesh element %1").arg(static_cast<qulonglong>(elementId)));
}

void MainWindow::setIssueElementsOnly(
  domain::MeshRevision meshRevision, bool enabled)
{
  const std::shared_ptr<const domain::MeshModel> mesh =
    projectState_.currentMeshHandle();
  if (projectState_.meshState() != domain::MeshState::Ready
    || mesh == nullptr
    || mesh->meshRevision != meshRevision
    || mesh->sourceGeometryRevision != projectState_.geometryRevision()
    || !meshSurfaceAction_->isEnabled())
  {
    qualityPanel_->setIssueOnlyDisplayAvailable(false);
    statusBar()->showMessage(tr("Cannot filter issues from a stale mesh"));
    return;
  }
  if (!meshSurfaceAction_->isChecked())
  {
    meshSurfaceAction_->setChecked(true);
  }
  if (!viewportController_->setIssueElementsOnly(meshRevision, enabled))
  {
    qualityPanel_->setIssueOnlyDisplayAvailable(false);
    statusBar()->showMessage(tr("Issue-only mesh display is unavailable"));
    return;
  }
  statusBar()->showMessage(enabled
    ? tr("Showing accepted issue elements only")
    : tr("Showing the complete committed mesh surface"));
}

void MainWindow::meshPresentationFinished()
{
  meshPresentationPending_ = false;
  updateMeshExportAction();
  meshingPanel_->setGenerationBlocked(false);
  generateMeshAction_->setEnabled(
    hasMeshableGeometry() && !meshingActive_ && !importWatcher_.isRunning());
  const visualization::PreparedMeshPresentationPtr prepared =
    meshPresentationWatcher_.result();
  qualityPanel_->setColoringAvailable(
    projectState_.meshState() == domain::MeshState::Ready && !importWatcher_.isRunning());
  if (prepared == nullptr)
  {
    qualityPanel_->showAppliedColoring(false);
    statusBar()->showMessage(tr("Mesh ready; surface display unavailable"));
    appendLog(tr("Mesh surface preparation failed; the committed mesh remains valid."));
    return;
  }

  const std::shared_ptr<const domain::MeshModel> currentMesh = projectState_.currentMeshHandle();
  if (projectState_.meshState() != domain::MeshState::Ready
    || currentMesh == nullptr
    || prepared->meshRevision() != currentMesh->meshRevision
    || prepared->sourceGeometryRevision() != projectState_.geometryRevision())
  {
    appendLog(tr("Discarded a stale prepared mesh surface."));
    return;
  }

  if (!viewportController_->displayMeshPresentation(prepared))
  {
    qualityPanel_->showAppliedColoring(false);
    statusBar()->showMessage(tr("Mesh ready; surface display unavailable"));
    appendLog(tr("The viewport rejected the prepared mesh surface."));
    return;
  }

  {
    const QSignalBlocker blocker(meshSurfaceAction_);
    meshSurfaceAction_->setChecked(true);
  }
  meshSurfaceAction_->setEnabled(true);
  qualityPanel_->showAppliedColoring(true);
  qualityPanel_->setIssueOnlyDisplayAvailable(
    prepared->locatableElementCount() > 0);
  statusBar()->showMessage(tr("Mesh ready: revision %1").arg(prepared->meshRevision()));
  appendLog(tr("Mesh surface displayed: %1 triangles.")
                .arg(static_cast<qulonglong>(prepared->triangleCount())));
}

void MainWindow::meshingFailed(const application::MeshingJobFailure& failure)
{
  const auto prevExcluded = pendingExcludedSolidIds_;
  const auto prevMode = pendingMeshSettings_
    ? pendingMeshSettings_->mode
    : meshingPanel_->mode();

  meshingPanel_->showFailure(
    failure.code, failure.detail, failure.attemptCount);
  if (document_.revision > 0 && !pendingMeshJobId_.isEmpty())
  {
    domain::MeshJobSummary summary;
    summary.jobId = failure.jobId.isEmpty()
      ? pendingMeshJobId_.toStdString() : failure.jobId.toStdString();
    summary.kind = pendingMeshJobKind_;
    summary.startedAtUtc = pendingMeshStartedAtUtc_.isEmpty()
      ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString()
      : pendingMeshStartedAtUtc_.toStdString();
    summary.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString();
    summary.sourceGeometryRevision = failure.sourceGeometryRevision > 0
      ? failure.sourceGeometryRevision : document_.revision;
    summary.outcome = failure.code == QLatin1String("MESH_WORKER_LOST")
      ? domain::MeshJobOutcome::WorkerLost : domain::MeshJobOutcome::Failed;
    summary.settingsDigest = pendingMeshSettingsDigest_;
    summary.attemptCount = failure.attemptCount;
    summary.errorCode = failure.code.toStdString();
    recordMeshTaskSummary(std::move(summary));
  }
  statusBar()->showMessage(tr("Meshing failed: %1").arg(failure.code));
  appendLog(tr("%1 [%2]: %3").arg(failure.code, failure.stage, failure.detail));
  finishMeshingTask();

  if (failure.code == QLatin1String("MESH_VOLUME_GENERATION_FAILED")
      && prevMode == domain::MeshGenerationMode::IndependentSolids
      && !failure.sourceGeometryIds.isEmpty()
      && !failure.succeededGeometryIds.isEmpty()
      && document_.revision > 0
      && document_.revision == failure.sourceGeometryRevision)
  {
    const QString failedSummary = formatTargetListSummary(
      failure.sourceGeometryIds, tr("... (+%1 more)"));
    const auto answer = QMessageBox::question(
      this,
      tr("Retain Successful Solids?"),
      tr("Volume meshing failed for %1 Solid(s):\n%2\n\nSkip failed solid(s) and re-run meshing for the remaining %3 healthy solid(s) in independent mode?")
        .arg(static_cast<qulonglong>(failure.sourceGeometryIds.size()))
        .arg(failedSummary)
        .arg(static_cast<qulonglong>(failure.succeededGeometryIds.size())),
      QMessageBox::Yes | QMessageBox::No,
      QMessageBox::No);
    if (answer == QMessageBox::Yes)
    {
      std::vector<std::string> mergedExcluded = prevExcluded;
      std::vector<std::string> failedIds;
      failedIds.reserve(static_cast<std::size_t>(failure.sourceGeometryIds.size()));
      for (const QString& id : failure.sourceGeometryIds)
      {
        failedIds.push_back(id.toStdString());
      }
      appendUniqueIds(mergedExcluded, failedIds);
      appendLog(tr("Retaining %1 healthy solid(s); excluding %2 failed solid(s).")
        .arg(static_cast<qulonglong>(failure.succeededGeometryIds.size()))
        .arg(static_cast<qulonglong>(failure.sourceGeometryIds.size())));
      startMeshing(std::move(mergedExcluded));
    }
  }
}

void MainWindow::meshingCancelled(const application::MeshingJobCancellation& cancellation)
{
  meshingPanel_->showCancelled(cancellation);
  if (document_.revision > 0 && !pendingMeshJobId_.isEmpty())
  {
    domain::MeshJobSummary summary;
    summary.jobId = cancellation.jobId.isEmpty()
      ? pendingMeshJobId_.toStdString() : cancellation.jobId.toStdString();
    summary.kind = pendingMeshJobKind_;
    summary.startedAtUtc = pendingMeshStartedAtUtc_.isEmpty()
      ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString()
      : pendingMeshStartedAtUtc_.toStdString();
    summary.finishedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString();
    summary.sourceGeometryRevision = cancellation.sourceGeometryRevision > 0
      ? cancellation.sourceGeometryRevision : document_.revision;
    summary.outcome = domain::MeshJobOutcome::Cancelled;
    summary.settingsDigest = pendingMeshSettingsDigest_;
    summary.attemptCount = 1;
    summary.errorCode = "MESH_CANCELLED";
    recordMeshTaskSummary(std::move(summary));
  }
  statusBar()->showMessage(tr("Meshing cancelled"));
  appendLog(tr("Meshing cancelled at %1: %2").arg(cancellation.stage, cancellation.reason));
  finishMeshingTask();
}

void MainWindow::recordMeshTaskSummary(domain::MeshJobSummary summary)
{
  domain::appendMeshJobSummary(meshTaskHistory_, std::move(summary));
  meshingPanel_->setTaskHistory(meshTaskHistory_);
}

persistence::StoredMeshSettings MainWindow::currentPanelMeshSettings() const
{
  return {
    meshingPanel_->mode(),
    meshingPanel_->settings(),
    meshingPanel_->resourceLimits(),
    meshingPanel_->retryPolicy(),
  };
}

void MainWindow::updateSettingsMismatchMarkers()
{
  const bool ready = projectState_.meshState() == domain::MeshState::Ready
    && committedMeshSettings_.has_value();
  const bool settingsDiffer = ready && (currentPanelMeshSettings() != *committedMeshSettings_);
  const bool constraintsDiffer = ready && committedMeshConstraints_.has_value()
    && (meshingPanel_->localConstraints() != *committedMeshConstraints_);
  const bool mismatched = settingsDiffer || constraintsDiffer;
  meshingPanel_->setSettingsMismatch(mismatched);
  qualityPanel_->setSettingsMismatch(mismatched);
}

void MainWindow::finishMeshingTask()
{
  meshingActive_ = false;
  qualityPanel_->setColoringAvailable(projectState_.meshState() == domain::MeshState::Ready
    && !importProgress_ && !meshPresentationPending_);
  snapshotCancellationRequested_ = false;
  generateMeshAction_->setEnabled(hasMeshableGeometry());
  cancelMeshAction_->setEnabled(false);
  snapshotDirectory_.reset();
  pendingMeshJobId_.clear();
  pendingMeshStartedAtUtc_.clear();
  pendingMeshSettingsDigest_.clear();
  pendingMeshSettings_.reset();
  pendingMeshConstraints_.reset();
  pendingExcludedSolidIds_.clear();
  lastMeshingStage_.clear();
  updateMeshExportAction();
}

bool MainWindow::hasMeshableGeometry() const
{
  return std::any_of(document_.entities.begin(), document_.entities.end(),
                     [](const domain::GeometryEntity& entity) {
                       return entity.kind == domain::GeometryKind::Solid && entity.valid &&
                              entity.meshable;
                     });
}
}
