#include "ui/MeshingTaskPanel.h"

#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QToolButton>

#include <algorithm>

namespace
{
QString stageText(const QString& stage)
{
  if (stage == "initializing")
    return cceda::ui::MeshingTaskPanel::tr("Initializing");
  if (stage == "loading-geometry")
    return cceda::ui::MeshingTaskPanel::tr("Loading geometry");
  if (stage == "loading-mesh")
    return cceda::ui::MeshingTaskPanel::tr("Loading mesh");
  if (stage == "preparing-topology")
    return cceda::ui::MeshingTaskPanel::tr("Preparing topology");
  if (stage == "generating-surface")
    return cceda::ui::MeshingTaskPanel::tr("Generating surface mesh");
  if (stage == "validating-surface")
    return cceda::ui::MeshingTaskPanel::tr("Validating surface mesh");
  if (stage == "generating-volume")
    return cceda::ui::MeshingTaskPanel::tr("Generating volume mesh");
  if (stage == "converting-mesh")
    return cceda::ui::MeshingTaskPanel::tr("Converting mesh");
  if (stage == "optimizing")
    return cceda::ui::MeshingTaskPanel::tr("Optimizing mesh");
  if (stage == "evaluating-quality")
    return cceda::ui::MeshingTaskPanel::tr("Evaluating quality");
  if (stage == "writing-result")
    return cceda::ui::MeshingTaskPanel::tr("Verifying result");
  if (stage == "retrying")
    return cceda::ui::MeshingTaskPanel::tr("Preparing fallback attempt");
  if (stage == "completed")
    return cceda::ui::MeshingTaskPanel::tr("Finalizing");
  return cceda::ui::MeshingTaskPanel::tr("Meshing");
}

QString secondsText(std::uint64_t elapsedMilliseconds)
{
  return QString::number(
    static_cast<double>(elapsedMilliseconds) / 1000.0, 'f', 2);
}

QString mebibytesText(std::uint64_t bytes)
{
  constexpr double BytesPerMebibyte = 1024.0 * 1024.0;
  return QString::number(static_cast<double>(bytes) / BytesPerMebibyte, 'f', 1);
}

QString formatWorstValue(
  const cceda::domain::MeshOptimizationQualitySummary& summary,
  cceda::domain::MeshOptimizationMetric metric,
  int precision)
{
  const auto* entry = cceda::domain::findOptimizationNumericSummary(summary, metric);
  if (entry == nullptr)
  {
    return QStringLiteral("-");
  }
  const std::optional<double> worst = cceda::domain::metricSummaryWorstValue(*entry);
  if (!worst.has_value())
  {
    return QStringLiteral("-");
  }
  return QString::number(*worst, 'f', precision);
}

QString optimizationComparisonText(
  const cceda::domain::MeshOptimizationQualitySummary& before,
  const cceda::domain::MeshOptimizationQualitySummary& after)
{
  using Metric = cceda::domain::MeshOptimizationMetric;
  return cceda::ui::MeshingTaskPanel::tr(
    "Min dihedral %1 -> %2 deg | Min Jacobian %3 -> %4 | Max tet aspect %5 -> %6 | Issues %7 -> %8")
    .arg(formatWorstValue(before, Metric::TetrahedronMinimumDihedralAngle, 1),
         formatWorstValue(after, Metric::TetrahedronMinimumDihedralAngle, 1),
         formatWorstValue(before, Metric::TetrahedronScaledJacobian, 3),
         formatWorstValue(after, Metric::TetrahedronScaledJacobian, 3),
         formatWorstValue(before, Metric::TetrahedronAspectRatio, 2),
         formatWorstValue(after, Metric::TetrahedronAspectRatio, 2))
    .arg(before.totalIssueCount)
    .arg(after.totalIssueCount);
}
}

namespace cceda::ui
{
void MeshingTaskPanel::showPreparing()
{
  setBusy(true);
  progress_->setRange(0, 0);
  status_->setText(tr("Preparing geometry snapshot"));
  summary_->clear();
}

void MeshingTaskPanel::showOptimizingPreparing()
{
  setBusy(true);
  progress_->setRange(0, 0);
  status_->setText(tr("Preparing mesh optimization"));
  summary_->clear();
}

void MeshingTaskPanel::showOptimizationResult(
  const application::MeshOptimizationJobResult& result)
{
  if (!result.optimization.rolledBack)
  {
    meshReady_ = true;
  }
  setBusy(false);
  progress_->setRange(0, 100);
  progress_->setValue(100);

  const QString comparison = optimizationComparisonText(
    result.optimization.originalQuality,
    result.optimization.optimizedQuality);
  if (result.optimization.rolledBack)
  {
    status_->setText(tr("Optimization rolled back"));
    const QString reason = result.optimization.rollbackReason.empty()
      ? tr("Optimization rolled back to preserve mesh quality")
      : QString::fromStdString(result.optimization.rollbackReason);
    summary_->setText(tr("Revision %1 preserved | %2 | %3 | %4 s | Peak %5 MiB")
      .arg(result.optimization.resultingMeshRevision)
      .arg(reason, comparison,
           secondsText(result.elapsedMilliseconds),
           mebibytesText(result.peakWorkingSetBytes)));
    return;
  }

  status_->setText(tr("Mesh optimized"));
  summary_->setText(tr("Revision %1 -> %2 | %3 nodes | %4 triangles | %5 tetrahedra "
                       "| %6 | %7 s | Peak %8 MiB")
    .arg(result.optimization.request.targetMeshRevision)
    .arg(result.optimization.resultingMeshRevision)
    .arg(result.nodeCount)
    .arg(result.triangleCount)
    .arg(result.tetrahedronCount)
    .arg(comparison,
         secondsText(result.elapsedMilliseconds),
         mebibytesText(result.peakWorkingSetBytes)));
}

void MeshingTaskPanel::showProgress(const application::MeshingJobProgress& progress)
{
  setBusy(true);
  if (progress.percent)
  {
    const int percent = std::clamp(*progress.percent, 0, 100);
    const int displayedPercent = progress_->maximum() > progress_->minimum()
                                     ? std::max(progress_->value(), percent)
                                     : percent;
    progress_->setRange(0, 100);
    progress_->setValue(displayedPercent);
  }
  else
  {
    progress_->setRange(0, 0);
  }
  status_->setText(stageText(progress.stage));
  summary_->setText(tr("Attempt %1 of %2 | Elapsed %3 s | Memory %4 MiB")
    .arg(progress.attemptNumber)
    .arg(progress.maximumAttempts)
    .arg(secondsText(progress.elapsedMilliseconds),
      mebibytesText(progress.workingSetBytes)));
}

void MeshingTaskPanel::showCancelling()
{
  setBusy(true);
  cancelButton_->setEnabled(false);
  status_->setText(tr("Cancelling meshing"));
}

void MeshingTaskPanel::showCancelled(const application::MeshingJobCancellation& cancellation)
{
  setBusy(false);
  progress_->setRange(0, 100);
  progress_->setValue(0);
  status_->setText(tr("Meshing cancelled"));
  summary_->setText(cancellation.reason);
}

void MeshingTaskPanel::showSucceeded(const application::ExperimentalMeshingJobResult& result)
{
  meshReady_ = true;
  setBusy(false);
  progress_->setRange(0, 100);
  progress_->setValue(100);
  status_->setText(tr("Mesh ready"));
  summary_->setText(tr("Revision %1 | %2 nodes | %3 triangles | %4 tetrahedra "
                       "| Quality valid | %5 s | Peak %6 MiB | %7 attempts")
                        .arg(result.committedMeshRevision)
                        .arg(result.nodeCount)
                        .arg(result.triangleCount)
                        .arg(result.tetrahedronCount)
                        .arg(secondsText(result.elapsedMilliseconds),
                          mebibytesText(result.peakWorkingSetBytes))
                        .arg(result.attemptCount));
}

void MeshingTaskPanel::showFailure(
  const QString& code, const QString& detail, std::uint32_t attemptCount)
{
  setBusy(false);
  progress_->setRange(0, 100);
  progress_->setValue(0);
  status_->setText(tr("Meshing failed"));
  const QString message = detail.isEmpty()
    ? tr("See the task log for details") : detail;
  summary_->setText(attemptCount > 0
    ? tr("%1 attempts | %2").arg(attemptCount).arg(message)
    : message);
  summary_->setToolTip(code);
}

void MeshingTaskPanel::setTaskHistory(const domain::MeshTaskHistory& history)
{
  if (taskHistoryToggle_ == nullptr || taskHistoryTable_ == nullptr)
  {
    return;
  }
  taskHistoryToggle_->setText(
    tr("Task History (%1)").arg(static_cast<qulonglong>(history.entries.size())));
  taskHistoryTable_->clearContents();
  taskHistoryTable_->setRowCount(static_cast<int>(history.entries.size()));

  const auto kindLabel = [](domain::MeshJobKind kind) {
    return kind == domain::MeshJobKind::Optimize
      ? MeshingTaskPanel::tr("Optimize") : MeshingTaskPanel::tr("Generate");
  };
  const auto outcomeLabel = [](domain::MeshJobOutcome outcome) {
    switch (outcome)
    {
    case domain::MeshJobOutcome::Succeeded: return MeshingTaskPanel::tr("Succeeded");
    case domain::MeshJobOutcome::RolledBack: return MeshingTaskPanel::tr("Rolled back");
    case domain::MeshJobOutcome::Cancelled: return MeshingTaskPanel::tr("Cancelled");
    case domain::MeshJobOutcome::WorkerLost: return MeshingTaskPanel::tr("Worker lost");
    case domain::MeshJobOutcome::Failed:
    default: return MeshingTaskPanel::tr("Failed");
    }
  };

  for (std::size_t idx = 0; idx < history.entries.size(); ++idx)
  {
    // Newest entry first for rapid engineering inspection.
    const auto& entry = history.entries.at(history.entries.size() - 1 - idx);
    const int row = static_cast<int>(idx);
    const QString revisions = entry.resultingMeshRevision > 0
      ? tr("G%1 / M%2").arg(entry.sourceGeometryRevision).arg(entry.resultingMeshRevision)
      : tr("G%1").arg(entry.sourceGeometryRevision);
    const QString elements = entry.tetrahedronCount > 0 || entry.triangleCount > 0
      ? tr("%1 T / %2 Tet")
          .arg(static_cast<qulonglong>(entry.triangleCount))
          .arg(static_cast<qulonglong>(entry.tetrahedronCount))
      : QStringLiteral("-");
    const QString telemetry = tr("%1 s / %2 MiB")
      .arg(secondsText(entry.elapsedMilliseconds), mebibytesText(entry.peakWorkingSetBytes));

    taskHistoryTable_->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(entry.jobId)));
    taskHistoryTable_->setItem(row, 1, new QTableWidgetItem(kindLabel(entry.kind)));
    taskHistoryTable_->setItem(row, 2, new QTableWidgetItem(outcomeLabel(entry.outcome)));
    taskHistoryTable_->setItem(row, 3, new QTableWidgetItem(revisions));
    taskHistoryTable_->setItem(row, 4, new QTableWidgetItem(elements));
    taskHistoryTable_->setItem(row, 5, new QTableWidgetItem(telemetry));
    taskHistoryTable_->setItem(row, 6, new QTableWidgetItem(QString::fromStdString(entry.errorCode)));
  }
}
}
