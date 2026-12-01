#include "ui/MeshingTaskPanel.h"

#include <QApplication>
#include <QAccessible>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QToolButton>

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{
int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}
}

int main(int argc, char* argv[])
{
  QApplication application(argc, argv);
  cceda::ui::MeshingTaskPanel panel;

  auto* generate = panel.findChild<QPushButton*>("generateMeshButton");
  auto* optimizeMesh = panel.findChild<QPushButton*>("optimizeMeshButton");
  auto* cancel = panel.findChild<QPushButton*>("cancelMeshButton");
  auto* minimum = panel.findChild<QDoubleSpinBox*>("minimumMeshSize");
  auto* maximum = panel.findChild<QDoubleSpinBox*>("maximumMeshSize");
  auto* mode = panel.findChild<QComboBox*>("meshGenerationMode");
  auto* progress = panel.findChild<QProgressBar*>("meshingProgress");
  auto* advanced = panel.findChild<QToolButton*>("advancedMeshingSettings");
  auto* curvature = panel.findChild<QSpinBox*>("curvatureElementsPerCircle");
  auto* algorithm = panel.findChild<QComboBox*>("meshGenerationAlgorithm");
  auto* optimize = panel.findChild<QCheckBox*>("optimizeTetrahedra");
  auto* automaticRetry = panel.findChild<QCheckBox*>("automaticMeshRetry");
  auto* maximumAttempts = panel.findChild<QSpinBox*>("maximumMeshAttempts");
  auto* threads = panel.findChild<QSpinBox*>("maximumMeshingThreads");
  auto* maximumMinutes = panel.findChild<QSpinBox*>("maximumMeshingMinutes");
  auto* maximumMemory = panel.findChild<QSpinBox*>("maximumMeshingMemoryMiB");
  auto* optBackend = panel.findChild<QComboBox*>("meshOptimizationBackend");
  auto* optMode = panel.findChild<QComboBox*>("meshOptimizationMode");
  auto* reset = panel.findChild<QPushButton*>("resetMeshingDefaults");
  auto* status = panel.findChild<QLabel*>("meshingStatus");
  auto* summary = panel.findChild<QLabel*>("meshingSummary");

  expect(generate && optimizeMesh && cancel && minimum && maximum && mode && progress && status && summary
      && advanced && curvature && algorithm && optimize && automaticRetry
      && maximumAttempts && threads && maximumMinutes
      && maximumMemory && optBackend && optMode && reset,
         "the meshing panel exposes its accessible task controls");
  if (!generate || !optimizeMesh || !cancel || !minimum || !maximum || !mode || !progress || !status || !summary
      || !advanced || !curvature || !algorithm || !optimize || !automaticRetry
      || !maximumAttempts || !threads || !maximumMinutes
      || !maximumMemory || !optBackend || !optMode || !reset)
  {
    return EXIT_FAILURE;
  }

  panel.setGeometryAvailable(false);
  expect(!generate->isEnabled(), "mesh generation is disabled without geometry");
  expect(!optimizeMesh->isEnabled(), "mesh optimization is disabled without a ready mesh");
  expect(!cancel->isEnabled(), "cancellation is disabled while idle");

  int generateRequests = 0;
  int optimizeRequests = 0;
  int cancelRequests = 0;
  QObject::connect(&panel, &cceda::ui::MeshingTaskPanel::generateRequested, &panel,
                   [&] { ++generateRequests; });
  QObject::connect(&panel, &cceda::ui::MeshingTaskPanel::optimizeRequested, &panel,
                   [&] { ++optimizeRequests; });
  QObject::connect(&panel, &cceda::ui::MeshingTaskPanel::cancelRequested, &panel,
                   [&] { ++cancelRequests; });

  panel.setGeometryAvailable(true);
  expect(!advanced->isChecked() && curvature->value() == 0
      && panel.mode() == cceda::domain::MeshGenerationMode::IndependentSolids
      && !optimize->isChecked() && threads->value() == 0
      && algorithm->currentData().toInt()
        == static_cast<int>(cceda::domain::MeshGenerationAlgorithm::Delaunay)
      && !automaticRetry->isChecked() && maximumAttempts->value() == 2
      && !maximumAttempts->isEnabled()
      && maximumMinutes->value() == 0 && maximumMemory->value() == 0,
    "advanced settings start at the versioned defaults");
  advanced->click();
  expect(advanced->isChecked(), "advanced settings can be disclosed");
  minimum->setValue(0.25);
  maximum->setValue(2.0);
  curvature->setValue(24);
  algorithm->setCurrentIndex(1);
  optimize->setChecked(true);
  automaticRetry->setChecked(true);
  maximumAttempts->setValue(2);
  threads->setValue(6);
  maximumMinutes->setValue(15);
  maximumMemory->setValue(4096);
  mode->setCurrentIndex(1);
  generate->click();
  expect(generateRequests == 1, "enabled generate control publishes one request");
  const auto configured = panel.settings();
  expect(configured.minimumSizeMm == 0.25 && configured.maximumSizeMm == 2.0
      && configured.curvatureElementsPerCircle == 24
      && configured.optimizeTetrahedra && configured.maximumThreads == 6
      && configured.algorithm == cceda::domain::MeshGenerationAlgorithm::Hxt,
    "the panel exposes the complete typed settings contract");
  expect(panel.mode() == cceda::domain::MeshGenerationMode::ConformalMultiRegion,
    "the panel exposes the conformal generation mode");
  const auto configuredRetry = panel.retryPolicy();
  expect(configuredRetry.automaticRetry && configuredRetry.maximumAttempts == 2,
    "the panel exposes the bounded automatic retry policy");
  const auto configuredLimits = panel.resourceLimits();
  expect(configuredLimits.maximumElapsedMilliseconds == 15ULL * 60ULL * 1000ULL
      && configuredLimits.maximumWorkingSetBytes
        == 4096ULL * 1024ULL * 1024ULL,
    "the panel converts resource limits to the domain contract");
  expect(panel.optimizationBackend() == cceda::domain::MeshOptimizationBackend::Native
      && panel.optimizationMode() == cceda::domain::MeshOptimizationMode::Standard,
    "optimizer controls default to Native backend and Standard mode");
  optBackend->setCurrentIndex(
    optBackend->findData(static_cast<int>(cceda::domain::MeshOptimizationBackend::Gmsh)));
  optMode->setCurrentIndex(
    optMode->findData(static_cast<int>(cceda::domain::MeshOptimizationMode::MultiPass)));
  expect(panel.optimizationBackend() == cceda::domain::MeshOptimizationBackend::Gmsh
      && panel.optimizationMode() == cceda::domain::MeshOptimizationMode::MultiPass,
    "optimizer controls expose Gmsh backend and MultiPass mode selection");
  reset->click();
  expect(panel.optimizationBackend() == cceda::domain::MeshOptimizationBackend::Native
      && panel.optimizationMode() == cceda::domain::MeshOptimizationMode::Standard,
    "reset restores optimizer backend and mode defaults");
  const auto defaults = panel.settings();
  expect(defaults.minimumSizeMm == 0.0 && defaults.maximumSizeMm == 0.0
      && defaults.curvatureElementsPerCircle == 0
      && !defaults.optimizeTetrahedra && defaults.maximumThreads == 0
      && defaults.algorithm == cceda::domain::MeshGenerationAlgorithm::Delaunay,
    "reset restores every versioned meshing default");
  expect(panel.mode() == cceda::domain::MeshGenerationMode::IndependentSolids,
    "reset restores independent-solid mode");
  const auto defaultRetry = panel.retryPolicy();
  expect(!defaultRetry.automaticRetry && defaultRetry.maximumAttempts == 2,
    "reset disables automatic retry and restores its bounded attempt default");
  const auto defaultLimits = panel.resourceLimits();
  expect(defaultLimits.maximumElapsedMilliseconds == 0
      && defaultLimits.maximumWorkingSetBytes == 0,
    "reset disables both explicit resource limits");
  minimum->setValue(3.0);
  maximum->setValue(2.0);
  generate->click();
  expect(generateRequests == 1, "invalid size ordering does not publish a generate request");
  expect(status->text().contains("size", Qt::CaseInsensitive),
         "invalid size ordering produces an inline validation message");

  panel.showPreparing();
  expect(!generate->isEnabled() && cancel->isEnabled(),
         "preparing disables generation and enables cancellation");
  expect(progress->minimum() == 0 && progress->maximum() == 0,
         "preparing uses an indeterminate progress state");

  cceda::application::MeshingJobProgress jobProgress;
  jobProgress.stage = "generating-volume";
  jobProgress.percent = 60;
  jobProgress.elapsedMilliseconds = 1'500;
  jobProgress.workingSetBytes = 64ULL * 1024ULL * 1024ULL;
  jobProgress.attemptNumber = 2;
  jobProgress.maximumAttempts = 2;
  panel.showProgress(jobProgress);
  expect(progress->minimum() == 0 && progress->maximum() == 100 && progress->value() == 60,
         "determinate Worker progress is displayed");
  expect(status->text().contains("volume", Qt::CaseInsensitive),
         "stable Worker stages receive readable UI text");
  expect(summary->text().contains("1.50") && summary->text().contains("64.0")
      && summary->text().contains("2"),
    "live progress exposes attempt, elapsed time, and working set");
  jobProgress.stage = "converting-mesh";
  jobProgress.percent = 50;
  panel.showProgress(jobProgress);
  expect(progress->value() == 60, "out-of-order Worker percentages do not regress progress");
  expect(status->text().contains("convert", Qt::CaseInsensitive),
         "mesh conversion receives readable UI text");

  cancel->click();
  expect(cancelRequests == 1, "enabled cancel control publishes one request");
  panel.showCancelling();
  expect(!cancel->isEnabled(), "repeated cancellation is disabled");

  cceda::application::ExperimentalMeshingJobResult result;
  result.committedMeshRevision = 7;
  result.nodeCount = 100;
  result.triangleCount = 80;
  result.tetrahedronCount = 40;
  result.elapsedMilliseconds = 2'750;
  result.peakWorkingSetBytes = 96ULL * 1024ULL * 1024ULL;
  result.attemptCount = 2;
  panel.showSucceeded(result);
  expect(generate->isEnabled() && !cancel->isEnabled(),
         "successful completion restores the idle controls");
  expect(status->text().contains("ready", Qt::CaseInsensitive),
         "successful completion reports a ready mesh");
  expect(summary->text().contains("7") && summary->text().contains("100") &&
             summary->text().contains("80") && summary->text().contains("40"),
         "success summary exposes revision and element counts");
  expect(summary->text().contains("2.75") && summary->text().contains("96.0")
      && summary->text().contains("2 attempts"),
    "success summary exposes attempts, elapsed time, and peak working set");
  panel.setGenerationBlocked(true);
  expect(!generate->isEnabled() && summary->text().contains("100"),
         "presentation preparation blocks regeneration without clearing the success summary");
  panel.setGenerationBlocked(false);
  expect(generate->isEnabled(), "generation is restored after presentation preparation");
  const auto* statusAccessible = QAccessible::queryAccessibleInterface(status);
  const auto* summaryAccessible = QAccessible::queryAccessibleInterface(summary);
  expect(statusAccessible &&
           statusAccessible->text(QAccessible::Name).contains("ready", Qt::CaseInsensitive),
         "assistive technology receives the dynamic terminal status");
  expect(summaryAccessible && summaryAccessible->text(QAccessible::Name).contains("100"),
         "assistive technology receives the dynamic result summary");

  panel.showFailure("MESH_OUTPUT_CORRUPT", "Verified output changed", 2);
  expect(generate->isEnabled() && !cancel->isEnabled(), "failure restores controls for a retry");
  expect(status->text().contains("failed", Qt::CaseInsensitive) &&
             summary->text().contains("Verified output changed")
             && summary->text().contains("2 attempts"),
         "failure presents a concise terminal state and detail");

  using namespace cceda::domain;
  MeshGenerationSettings restored;
  restored.minimumSizeMm = 0.012345678;
  restored.maximumSizeMm = 5.5;
  restored.algorithm = MeshGenerationAlgorithm::Hxt;
  panel.applySettings(MeshGenerationMode::ConformalMultiRegion, restored,
    MeshingResourceLimits{125432, 1048577}, MeshingRetryPolicy{true, 1});
  expect(panel.settings().minimumSizeMm == restored.minimumSizeMm
      && panel.settings().algorithm == MeshGenerationAlgorithm::Hxt
      && panel.mode() == MeshGenerationMode::ConformalMultiRegion
      && panel.resourceLimits().maximumElapsedMilliseconds == 125432
      && panel.resourceLimits().maximumWorkingSetBytes == 1048577
      && panel.retryPolicy().maximumAttempts == 1,
    "restored settings retain their exact values behind rounded controls");
  maximumMinutes->setValue(4);
  expect(panel.resourceLimits().maximumElapsedMilliseconds == 240000
      && panel.resourceLimits().maximumWorkingSetBytes == 1048577,
    "editing a restored limit updates only its corresponding exact value");
  auto* sizeEditor = maximum->findChild<QLineEdit*>();
  if (sizeEditor) { sizeEditor->setText("6.25 mm"); }
  expect(sizeEditor && panel.settings().maximumSizeMm == 5.5,
    "uncommitted spin box input is pending before a save shortcut");
  panel.commitSettingsEdits();
  expect(panel.settings().maximumSizeMm == 6.25
      && panel.settings().minimumSizeMm == restored.minimumSizeMm,
    "save explicitly captures pending text and preserves other exact settings");
  panel.resetTaskResult();
  expect(progress->value() == 0 && summary->text().isEmpty(),
    "opening a geometry-only project clears the previous task result");

  // Optimize button state transitions and before/after presentation
  panel.setGeometryAvailable(true);
  panel.setMeshReady(false);
  expect(!optimizeMesh->isEnabled(), "optimize button stays disabled when mesh is not ready");

  panel.setMeshReady(true);
  expect(optimizeMesh->isEnabled(), "optimize button is enabled when a ready mesh exists");
  optimizeMesh->click();
  expect(optimizeRequests == 1, "clicking optimize emits optimizeRequested");

  panel.setExportBlocked(true);
  expect(!optimizeMesh->isEnabled() && generate->isEnabled(),
    "active export disables optimize without disabling generation");
  panel.setExportBlocked(false);
  expect(optimizeMesh->isEnabled(), "finishing export re-enables optimize");

  panel.setGenerationBlocked(true);
  expect(!optimizeMesh->isEnabled(), "presentation preparation blocks optimize");
  panel.setGenerationBlocked(false);
  expect(optimizeMesh->isEnabled(), "clearing presentation block restores optimize");

  panel.showOptimizingPreparing();
  expect(!optimizeMesh->isEnabled() && !generate->isEnabled() && cancel->isEnabled(),
    "preparing optimization disables generate/optimize and enables cancel");

  auto makeOptSummary = [](cceda::domain::MeshRevision rev, double minDihedral,
      double minJacobian, double maxAspect, std::uint64_t issues) {
    cceda::domain::MeshOptimizationQualitySummary q;
    q.meshRevision = rev;
    q.sourceGeometryRevision = 1;
    q.validForCommit = true;
    q.triangleCount = 80;
    q.tetrahedronCount = 40;
    q.totalIssueCount = issues;
    q.numericSummaries = {
      {cceda::domain::MeshOptimizationMetric::TriangleArea, 80, 0.1, 1.0, 0.5},
      {cceda::domain::MeshOptimizationMetric::TriangleAspectRatio, 80, 1.0, 2.0, 1.4},
      {cceda::domain::MeshOptimizationMetric::TriangleMinimumAngle, 80, 35.0, 60.0, 48.0},
      {cceda::domain::MeshOptimizationMetric::TriangleMaximumAngle, 80, 60.0, 100.0, 80.0},
      {cceda::domain::MeshOptimizationMetric::TetrahedronSignedVolume, 40, 0.05, 0.4, 0.2},
      {cceda::domain::MeshOptimizationMetric::TetrahedronAspectRatio, 40, 1.1, maxAspect, 2.0},
      {cceda::domain::MeshOptimizationMetric::TetrahedronMinimumDihedralAngle, 40, minDihedral, 70.0, 40.0},
      {cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian, 40, minJacobian, 0.98, 0.70},
    };
    return q;
  };

  cceda::application::MeshOptimizationJobResult optSuccess;
  optSuccess.jobId = "opt-1";
  optSuccess.nodeCount = 100;
  optSuccess.triangleCount = 80;
  optSuccess.tetrahedronCount = 40;
  optSuccess.elapsedMilliseconds = 450;
  optSuccess.peakWorkingSetBytes = 48ULL * 1024ULL * 1024ULL;
  optSuccess.optimization.request = {7, 1, cceda::domain::MeshOptimizationMode::Standard, 0};
  optSuccess.optimization.originalQuality = makeOptSummary(7, 12.5, 0.18, 6.2, 0);
  optSuccess.optimization.optimizedQuality = makeOptSummary(8, 22.0, 0.42, 3.1, 0);
  optSuccess.optimization.resultingMeshRevision = 8;
  optSuccess.optimization.rolledBack = false;
  panel.showOptimizationResult(optSuccess);
  expect(optimizeMesh->isEnabled() && !cancel->isEnabled(),
    "successful optimization restores idle controls");
  expect(status->text().contains("optimized", Qt::CaseInsensitive),
    "successful optimization updates status text");
  expect(summary->text().contains("7 -> 8")
      && summary->text().contains("12.5") && summary->text().contains("22.0"),
    "successful optimization displays revision and before/after quality comparison");

  cceda::application::MeshOptimizationJobResult optRollback = optSuccess;
  optRollback.optimization.optimizedQuality = makeOptSummary(0, 3.5, 0.05, 11.0, 1);
  optRollback.optimization.resultingMeshRevision = 7;
  optRollback.optimization.rolledBack = true;
  optRollback.optimization.rollbackReason =
    "Optimization increased mesh quality issue count and was rolled back";
  panel.showOptimizationResult(optRollback);
  expect(optimizeMesh->isEnabled() && !cancel->isEnabled(),
    "rolled back optimization restores idle controls");
  expect(status->text().contains("rolled back", Qt::CaseInsensitive),
    "rolled back optimization reports rollback status");
  expect(summary->text().contains("rolled back", Qt::CaseInsensitive)
      && summary->text().contains("7"),
    "rolled back optimization displays rollback reason and preserved revision");

  auto* mismatch = panel.findChild<QLabel*>("meshingSettingsMismatch");
  auto* historyToggle = panel.findChild<QToolButton*>("taskHistoryToggle");
  auto* historyTable = panel.findChild<QTableWidget*>("meshingTaskHistoryTable");
  expect(mismatch && historyToggle && historyTable,
    "meshing panel exposes settings mismatch indicator and task history view");
  if (mismatch && historyToggle && historyTable)
  {
    expect(mismatch->isHidden(), "settings mismatch starts hidden");
    panel.setSettingsMismatch(true);
    expect(!mismatch->isHidden(), "settings mismatch shows when mesh is ready and settings diverged");
    panel.setSettingsMismatch(false);
    expect(mismatch->isHidden(), "settings mismatch hides when cleared");

    cceda::domain::MeshTaskHistory history;
    cceda::domain::MeshJobSummary first;
    first.jobId = "mesh-001";
    first.kind = cceda::domain::MeshJobKind::Generate;
    first.startedAtUtc = "2026-11-27T10:00:00.000Z";
    first.finishedAtUtc = "2026-11-27T10:00:01.000Z";
    first.sourceGeometryRevision = 1;
    first.resultingMeshRevision = 1;
    first.outcome = cceda::domain::MeshJobOutcome::Succeeded;
    first.triangleCount = 80;
    first.tetrahedronCount = 40;
    first.elapsedMilliseconds = 1000;
    first.peakWorkingSetBytes = 32ULL * 1024ULL * 1024ULL;
    cceda::domain::appendMeshJobSummary(history, first);

    cceda::domain::MeshJobSummary second = first;
    second.jobId = "opt-002";
    second.kind = cceda::domain::MeshJobKind::Optimize;
    second.resultingMeshRevision = 1;
    second.outcome = cceda::domain::MeshJobOutcome::RolledBack;
    second.errorCode = "MESH_OPTIMIZATION_ROLLED_BACK";
    cceda::domain::appendMeshJobSummary(history, second);

    panel.setTaskHistory(history);
    expect(historyToggle->text().contains("2")
        && historyTable->rowCount() == 2
        && historyTable->item(0, 0)->text() == "opt-002"
        && historyTable->item(1, 0)->text() == "mesh-001",
      "task history lists recent jobs newest-first without exposing raw mesh arrays");
  }

  auto* localToggle = panel.findChild<QToolButton*>("localSizingToggle");
  auto* localSize = panel.findChild<QDoubleSpinBox*>("localSizingTargetSize");
  auto* localTransition = panel.findChild<QDoubleSpinBox*>("localSizingTransitionDistance");
  auto* addLocal = panel.findChild<QPushButton*>("addLocalSizingButton");
  auto* removeLocal = panel.findChild<QPushButton*>("removeLocalSizingButton");
  auto* clearLocal = panel.findChild<QPushButton*>("clearLocalSizingButton");
  auto* localTable = panel.findChild<QTableWidget*>("localSizingTable");
  expect(localToggle && localSize && localTransition && addLocal && removeLocal
      && clearLocal && localTable,
    "meshing panel exposes local sizing constraint controls");
  if (localToggle && localSize && localTransition && addLocal && removeLocal
      && clearLocal && localTable)
  {
    int localSettingsChanges = 0;
    QString activatedTarget;
    QObject::connect(&panel, &cceda::ui::MeshingTaskPanel::settingsChanged,
      &panel, [&] { ++localSettingsChanges; });
    QObject::connect(&panel, &cceda::ui::MeshingTaskPanel::constraintTargetActivated,
      &panel, [&](const QString& id) { activatedTarget = id; });

    expect(!addLocal->isEnabled() && !removeLocal->isEnabled() && !clearLocal->isEnabled(),
      "local sizing actions start disabled until a Solid/Face target is selected");

    localToggle->click();
    panel.setSelectedGeometryTarget(
      cceda::domain::MeshConstraintTargetKind::Face,
      "rev1/solid:1/face:2",
      "TopFace");
    expect(addLocal->isEnabled(), "selecting a Face enables Add / Update");

    localSize->setValue(0.15);
    localTransition->setValue(0.6);
    addLocal->click();
    expect(localSettingsChanges == 1
        && localTable->rowCount() == 1
        && localToggle->text().contains("1")
        && panel.localConstraints().size() == 1
        && panel.localConstraints().front().targetKind == cceda::domain::MeshConstraintTargetKind::Face
        && panel.localConstraints().front().targetGeometryId == "rev1/solid:1/face:2"
        && panel.localConstraints().front().targetSizeMm == 0.15
        && panel.localConstraints().front().transitionDistanceMm == 0.6
        && panel.localConstraints().front().enabled,
      "adding a Face local sizing constraint updates the table and emits settingsChanged");

    // Toggle active checkbox off
    localTable->item(0, 0)->setCheckState(Qt::Unchecked);
    expect(localSettingsChanges == 2 && !panel.localConstraints().front().enabled,
      "unchecking a local constraint row disables it and emits settingsChanged");

    // Double-click activates target location
    emit localTable->cellDoubleClicked(0, 2);
    expect(activatedTarget == "rev1/solid:1/face:2",
      "activating a local sizing row emits constraintTargetActivated");

    // Add a Solid constraint and verify canonical ordering (Solid before Face)
    panel.setSelectedGeometryTarget(
      cceda::domain::MeshConstraintTargetKind::Solid,
      "rev1/solid:1",
      "DieSolid");
    localSize->setValue(0.25);
    localTransition->setValue(0.0);
    addLocal->click();
    expect(panel.localConstraints().size() == 2
        && panel.localConstraints()[0].targetKind == cceda::domain::MeshConstraintTargetKind::Solid
        && panel.localConstraints()[1].targetKind == cceda::domain::MeshConstraintTargetKind::Face,
      "local sizing list stays canonically ordered");

    // Remove selected row
    localTable->selectRow(0);
    expect(removeLocal->isEnabled(), "selecting a constraint row enables Remove");
    removeLocal->click();
    expect(panel.localConstraints().size() == 1
        && panel.localConstraints().front().targetKind == cceda::domain::MeshConstraintTargetKind::Face,
      "Remove deletes only the selected constraint");

    // Clear all constraints
    clearLocal->click();
    expect(panel.localConstraints().empty() && localTable->rowCount() == 0
        && localToggle->text().contains("0"),
      "Clear removes all local sizing constraints");
  }

  // Pre-mesh edge healing guidance banner (non-blocking)
  {
    auto* guidanceBanner = panel.findChild<QWidget*>("meshingEdgeGuidanceBanner");
    auto* guidanceLabel = panel.findChild<QLabel*>("meshingEdgeGuidanceLabel");
    auto* autoHealBtn = panel.findChild<QPushButton*>("meshingAutoHealSafeButton");
    expect(guidanceBanner && guidanceLabel && autoHealBtn,
      "pre-mesh edge guidance banner controls exist");
    if (guidanceBanner && guidanceLabel && autoHealBtn)
    {
      expect(guidanceBanner->isHidden(), "edge guidance banner starts hidden");
      int autoHealRequests = 0;
      QObject::connect(&panel, &cceda::ui::MeshingTaskPanel::autoHealSafeRequested,
        &panel, [&] { ++autoHealRequests; });

      panel.setGeometryEdgeGuidance(2, 5);
      expect(!guidanceBanner->isHidden()
          && guidanceLabel->text().contains("2")
          && guidanceLabel->text().contains("5")
          && !autoHealBtn->isHidden() && autoHealBtn->isEnabled()
          && generate->isEnabled(),
        "degenerated + small edges show non-blocking guidance and Auto-Heal Safe button");
      autoHealBtn->click();
      expect(autoHealRequests == 1,
        "clicking Auto-Heal Safe in edge guidance emits autoHealSafeRequested");

      panel.setGeometryEdgeGuidance(0, 4);
      expect(!guidanceBanner->isHidden()
          && guidanceLabel->text().contains("4")
          && autoHealBtn->isHidden()
          && generate->isEnabled(),
        "small-edge-only guidance stays non-blocking without Auto-Heal Safe button");

      panel.setGeometryEdgeGuidance(0, 0);
      expect(guidanceBanner->isHidden(),
        "zero edge diagnostics hides the guidance banner");
    }
  }

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
