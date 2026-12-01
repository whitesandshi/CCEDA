#include "ui/QualityInspectionPanel.h"

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace cceda::ui
{
bool isPresetThresholdMetric(mesh_quality::MeshQualityMetric metric) noexcept
{
  using Metric = mesh_quality::MeshQualityMetric;
  return metric == Metric::TriangleAspectRatio
    || metric == Metric::TriangleMinimumAngle
    || metric == Metric::TriangleMaximumAngle
    || metric == Metric::TetrahedronAspectRatio
    || metric == Metric::TetrahedronMinimumDihedralAngle
    || metric == Metric::TetrahedronScaledJacobian;
}

void QualityInspectionPanel::createColoringControls(QVBoxLayout* layout)
{
  auto* form = new QFormLayout;
  coloringPreset_ = new QComboBox(this);
  coloringPreset_->setObjectName("qualityColorPreset");
  coloringPreset_->setAccessibleName(tr("Approved quality threshold preset"));
  coloringPreset_->addItem(tr("Custom thresholds"), QString{});
  for (const mesh_quality::MeshQualityThresholdPreset& preset
    : mesh_quality::approvedThresholdProfiles())
  {
    QString label = QString::fromStdString(preset.displayName);
    if (preset.id == "surface-balanced/1")
    {
      label = tr("Surface balanced");
    }
    else if (preset.id == "surface-strict/1")
    {
      label = tr("Surface strict");
    }
    else if (preset.id == "volume-balanced/1")
    {
      label = tr("Volume balanced");
    }
    else if (preset.id == "volume-strict/1")
    {
      label = tr("Volume strict");
    }
    coloringPreset_->addItem(label, QString::fromStdString(preset.id));
  }
  coloringMetric_ = new QComboBox(this);
  coloringMetric_->setObjectName("qualityColorMetric");
  coloringMetric_->setAccessibleName(tr("Surface quality coloring"));
  coloringMetric_->addItem(tr("Uniform surface"), -1);
  using Metric = mesh_quality::MeshQualityMetric;
  for (const auto metric : {Metric::TriangleArea, Metric::TriangleAspectRatio,
         Metric::TriangleMinimumAngle, Metric::TriangleMaximumAngle,
         Metric::TriangleNormalConsistent,
         Metric::TetrahedronSignedVolume, Metric::TetrahedronAspectRatio,
         Metric::TetrahedronMinimumDihedralAngle, Metric::TetrahedronScaledJacobian})
  {
    const auto id = mesh_quality::stableMetricId(metric);
    coloringMetric_->addItem(QString::fromUtf8(id.data(), id.size()), static_cast<int>(metric));
  }
  warningBoundary_ = new QLineEdit(this);
  warningBoundary_->setObjectName("qualityWarningBoundary");
  criticalBoundary_ = new QLineEdit(this);
  criticalBoundary_->setObjectName("qualityCriticalBoundary");
  warningBoundary_->setPlaceholderText(tr("Enter boundary (decimal point)"));
  criticalBoundary_->setPlaceholderText(tr("Enter boundary (decimal point)"));
  form->addRow(tr("Threshold preset"), coloringPreset_);
  form->addRow(tr("Surface metric"), coloringMetric_);
  form->addRow(tr("Warning boundary"), warningBoundary_);
  form->addRow(tr("Critical boundary"), criticalBoundary_);
  layout->addLayout(form);
  applyColoring_ = new QPushButton(tr("Apply surface colors"), this);
  applyColoring_->setObjectName("applyQualityColors");
  layout->addWidget(applyColoring_);
  coloringLegend_ = new QLabel(this);
  coloringLegend_->setObjectName("qualityColorLegend");
  coloringLegend_->setWordWrap(true);
  layout->addWidget(coloringLegend_);
  connect(coloringMetric_, &QComboBox::currentIndexChanged, this, [this] {
    updateColoringThresholdFields();
    updateColoringControls();
  });
  connect(coloringPreset_, &QComboBox::currentIndexChanged, this, [this] {
    updateColoringThresholdFields();
    updateColoringControls();
  });
  connect(warningBoundary_, &QLineEdit::textChanged, this, [this] {
    if (!coloringPreset_->currentData().toString().isEmpty())
    {
      const QSignalBlocker blocker(coloringPreset_);
      coloringPreset_->setCurrentIndex(0);
    }
    updateColoringControls();
  });
  connect(criticalBoundary_, &QLineEdit::textChanged, this, [this] {
    if (!coloringPreset_->currentData().toString().isEmpty())
    {
      const QSignalBlocker blocker(coloringPreset_);
      coloringPreset_->setCurrentIndex(0);
    }
    updateColoringControls();
  });
  connect(applyColoring_, &QPushButton::clicked, this, [this] {
    if (applyColoring_->isEnabled())
    {
      emit coloringRequested(meshRevision_);
    }
  });
  updateColoringControls();
}

void QualityInspectionPanel::selectDefaultColoringPreset()
{
  const QSignalBlocker metricBlocker(coloringMetric_);
  const QSignalBlocker presetBlocker(coloringPreset_);
  const QSignalBlocker warningBlocker(warningBoundary_);
  const QSignalBlocker criticalBlocker(criticalBoundary_);

  if (currentQuality_ && currentQuality_->tetrahedronCount > 0)
  {
    const int presetIndex = coloringPreset_->findData(QStringLiteral("volume-balanced/1"));
    const int metricIndex = coloringMetric_->findData(
      static_cast<int>(mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian));
    if (presetIndex >= 0 && metricIndex >= 0)
    {
      coloringPreset_->setCurrentIndex(presetIndex);
      coloringMetric_->setCurrentIndex(metricIndex);
      updateColoringThresholdFields();
      updateColoringControls();
      return;
    }
  }
  else if (currentQuality_ && currentQuality_->triangleCount > 0)
  {
    const int presetIndex = coloringPreset_->findData(QStringLiteral("surface-balanced/1"));
    const int metricIndex = coloringMetric_->findData(
      static_cast<int>(mesh_quality::MeshQualityMetric::TriangleAspectRatio));
    if (presetIndex >= 0 && metricIndex >= 0)
    {
      coloringPreset_->setCurrentIndex(presetIndex);
      coloringMetric_->setCurrentIndex(metricIndex);
      updateColoringThresholdFields();
      updateColoringControls();
      return;
    }
  }

  coloringPreset_->setCurrentIndex(0);
  coloringMetric_->setCurrentIndex(0);
  warningBoundary_->clear();
  criticalBoundary_->clear();
  updateColoringControls();
}

void QualityInspectionPanel::updateColoringThresholdFields()
{
  std::optional<mesh_quality::MeshQualityThresholds> thresholds;
  const QString selectedPreset = coloringPreset_->currentData().toString();
  const int selectedMetric = coloringMetric_->currentData().toInt();
  if (!selectedPreset.isEmpty() && selectedMetric >= 0)
  {
    const auto profile = mesh_quality::findApprovedThresholdProfile(
      selectedPreset.toStdString());
    if (profile)
    {
      thresholds = mesh_quality::thresholdFor(
        *profile, static_cast<mesh_quality::MeshQualityMetric>(selectedMetric));
    }
  }

  const QSignalBlocker warningBlocker(warningBoundary_);
  const QSignalBlocker criticalBlocker(criticalBoundary_);
  warningBoundary_->clear();
  criticalBoundary_->clear();
  if (thresholds)
  {
    warningBoundary_->setText(QString::number(thresholds->warningBoundary));
    criticalBoundary_->setText(QString::number(thresholds->criticalBoundary));
  }
}

std::optional<visualization::MeshQualityColoringRequest>
QualityInspectionPanel::coloringRequest() const
{
  const int selected = coloringMetric_->currentData().toInt();
  if (selected < 0)
  {
    return std::nullopt;
  }
  visualization::MeshQualityColoringRequest request;
  request.metric = static_cast<mesh_quality::MeshQualityMetric>(selected);
  const QString selectedPreset = coloringPreset_->currentData().toString();
  if (!selectedPreset.isEmpty())
  {
    const auto preset = mesh_quality::findApprovedThresholdProfile(
      selectedPreset.toStdString());
    if (!preset)
    {
      return std::nullopt;
    }
    const auto direction = mesh_quality::metricDirection(request.metric);
    const bool needsNumeric = direction != mesh_quality::MeshQualityDirection::TrueRequired
      && direction != mesh_quality::MeshQualityDirection::PositiveRequired;
    if (needsNumeric && !mesh_quality::thresholdFor(*preset, request.metric).has_value())
    {
      return std::nullopt;
    }
    request.profile = *preset;
  }
  else
  {
    request.profile.id = "workbench-explicit/1";
    const auto direction = mesh_quality::metricDirection(request.metric);
    if (direction == mesh_quality::MeshQualityDirection::TrueRequired
      || direction == mesh_quality::MeshQualityDirection::PositiveRequired)
    {
      return request;
    }
    bool warningOk = false;
    bool criticalOk = false;
    const double warning = warningBoundary_->text().toDouble(&warningOk);
    const double critical = criticalBoundary_->text().toDouble(&criticalOk);
    if (!warningOk || !criticalOk || !std::isfinite(warning) || !std::isfinite(critical))
    {
      return std::nullopt;
    }
    request.profile.entries.push_back({request.metric, {warning, critical}});
  }
  return mesh_quality::validateThresholdProfile(request.profile)
    ? std::optional<visualization::MeshQualityColoringRequest>(request) : std::nullopt;
}

mesh_quality::MeshQualityColoringSelection
QualityInspectionPanel::coloringSelection() const
{
  const int selected = coloringMetric_->currentData().toInt();
  if (selected < 0)
  {
    return {};
  }
  mesh_quality::MeshQualityColoringSelection selection;
  selection.metric = static_cast<mesh_quality::MeshQualityMetric>(selected);
  const auto direction = mesh_quality::metricDirection(*selection.metric);
  if (direction == mesh_quality::MeshQualityDirection::TrueRequired
      || direction == mesh_quality::MeshQualityDirection::PositiveRequired)
  {
    return selection;
  }
  const QString selectedPreset = coloringPreset_->currentData().toString();
  if (!selectedPreset.isEmpty())
  {
    selection.presetId = selectedPreset.toStdString();
    return mesh_quality::isValidColoringSelection(selection)
      ? selection : mesh_quality::MeshQualityColoringSelection{};
  }
  bool warningOk = false;
  bool criticalOk = false;
  const double warning = warningBoundary_->text().toDouble(&warningOk);
  const double critical = criticalBoundary_->text().toDouble(&criticalOk);
  if (!warningOk || !criticalOk)
  {
    return {};
  }
  selection.customThresholds = mesh_quality::MeshQualityThresholds{warning, critical};
  return mesh_quality::isValidColoringSelection(selection)
    ? selection : mesh_quality::MeshQualityColoringSelection{};
}

void QualityInspectionPanel::applyColoringSelection(
  const mesh_quality::MeshQualityColoringSelection& selection)
{
  if (!mesh_quality::isValidColoringSelection(selection))
  {
    return;
  }
  const QSignalBlocker metricBlocker(coloringMetric_);
  const QSignalBlocker presetBlocker(coloringPreset_);
  const QSignalBlocker warningBlocker(warningBoundary_);
  const QSignalBlocker criticalBlocker(criticalBoundary_);

  if (!selection.metric.has_value())
  {
    coloringMetric_->setCurrentIndex(0);
    coloringPreset_->setCurrentIndex(0);
    warningBoundary_->clear();
    criticalBoundary_->clear();
    updateColoringControls();
    return;
  }

  const int metricIndex = coloringMetric_->findData(static_cast<int>(*selection.metric));
  if (metricIndex < 0)
  {
    return;
  }
  coloringMetric_->setCurrentIndex(metricIndex);

  if (!selection.presetId.empty())
  {
    const int presetIndex = coloringPreset_->findData(
      QString::fromStdString(selection.presetId));
    coloringPreset_->setCurrentIndex(presetIndex >= 0 ? presetIndex : 0);
    updateColoringThresholdFields();
  }
  else
  {
    coloringPreset_->setCurrentIndex(0);
    warningBoundary_->clear();
    criticalBoundary_->clear();
    if (selection.customThresholds.has_value())
    {
      warningBoundary_->setText(
        QString::number(selection.customThresholds->warningBoundary, 'g', 15));
      criticalBoundary_->setText(
        QString::number(selection.customThresholds->criticalBoundary, 'g', 15));
    }
  }
  updateColoringControls();
}

void QualityInspectionPanel::setColoringAvailable(bool available)
{
  coloringAvailable_ = available && meshRevision_ > 0;
  updateColoringControls();
}

void QualityInspectionPanel::updateColoringControls()
{
  const int selected = coloringMetric_->currentData().toInt();
  const auto metric = static_cast<mesh_quality::MeshQualityMetric>(selected);
  const auto direction = selected >= 0
    ? mesh_quality::metricDirection(metric)
    : mesh_quality::MeshQualityDirection::TrueRequired;
  const bool numeric = selected >= 0
    && direction != mesh_quality::MeshQualityDirection::TrueRequired
    && direction != mesh_quality::MeshQualityDirection::PositiveRequired;
  const bool presetCapable = selected < 0 || isPresetThresholdMetric(metric);
  if (!presetCapable && !coloringPreset_->currentData().toString().isEmpty())
  {
    const QSignalBlocker blocker(coloringPreset_);
    coloringPreset_->setCurrentIndex(0);
  }
  else if (selected >= 0 && !coloringPreset_->currentData().toString().isEmpty())
  {
    const auto profile = mesh_quality::findApprovedThresholdProfile(
      coloringPreset_->currentData().toString().toStdString());
    if (!profile || !mesh_quality::thresholdFor(*profile, metric).has_value())
    {
      const QSignalBlocker blocker(coloringPreset_);
      coloringPreset_->setCurrentIndex(0);
    }
  }
  coloringMetric_->setEnabled(coloringAvailable_);
  coloringPreset_->setEnabled(coloringAvailable_ && presetCapable);
  warningBoundary_->setEnabled(coloringAvailable_ && numeric);
  criticalBoundary_->setEnabled(coloringAvailable_ && numeric);
  applyColoring_->setEnabled(coloringAvailable_ && (selected < 0 || coloringRequest().has_value()));
  const bool higher = numeric && direction == mesh_quality::MeshQualityDirection::HigherIsBetter;
  applyColoring_->setToolTip(numeric
    ? (higher ? tr("Critical boundary must be less than warning boundary")
              : tr("Warning boundary must be less than critical boundary"))
    : QString{});
  updateThresholdViolationSummary();
}

void QualityInspectionPanel::updateThresholdViolationSummary()
{
  if (thresholdSummary_ == nullptr || optimizeMeshButton_ == nullptr)
  {
    return;
  }
  if (!currentQuality_)
  {
    thresholdSummary_->clear();
    thresholdSummary_->setVisible(false);
    optimizeMeshButton_->setVisible(false);
    optimizeMeshButton_->setEnabled(false);
    return;
  }

  std::optional<mesh_quality::MeshQualityThresholdProfile> activeProfile;
  QString profileLabel;
  if (const auto request = coloringRequest(); request && !request->profile.entries.empty())
  {
    activeProfile = request->profile;
    profileLabel = !coloringPreset_->currentData().toString().isEmpty()
      ? coloringPreset_->currentText()
      : coloringMetric_->currentText();
  }
  else if (currentQuality_->tetrahedronCount > 0)
  {
    activeProfile = mesh_quality::findApprovedThresholdProfile("volume-balanced/1");
    profileLabel = tr("Volume balanced");
  }
  else if (currentQuality_->triangleCount > 0)
  {
    activeProfile = mesh_quality::findApprovedThresholdProfile("surface-balanced/1");
    profileLabel = tr("Surface balanced");
  }

  if (!activeProfile || activeProfile->entries.empty())
  {
    thresholdSummary_->clear();
    thresholdSummary_->setVisible(false);
    optimizeMeshButton_->setVisible(false);
    optimizeMeshButton_->setEnabled(false);
    return;
  }

  if (currentQuality_->elementMetrics)
  {
    const auto summary = mesh_quality::summarizeProfileViolations(
      *currentQuality_->elementMetrics, *activeProfile);
    if (summary.criticalElementCount > 0)
    {
      thresholdSummary_->setStyleSheet(QStringLiteral("color: #b91c1c; font-weight: 600;"));
      thresholdSummary_->setText(
        tr("Quality thresholds (%1): %2 warning element(s), %3 critical element(s)")
          .arg(profileLabel)
          .arg(static_cast<qulonglong>(summary.warningElementCount))
          .arg(static_cast<qulonglong>(summary.criticalElementCount)));
    }
    else if (summary.warningElementCount > 0)
    {
      thresholdSummary_->setStyleSheet(QStringLiteral("color: #b45309; font-weight: 600;"));
      thresholdSummary_->setText(
        tr("Quality thresholds (%1): %2 warning element(s), 0 critical")
          .arg(profileLabel)
          .arg(static_cast<qulonglong>(summary.warningElementCount)));
    }
    else
    {
      thresholdSummary_->setStyleSheet(QStringLiteral("color: #15803d;"));
      thresholdSummary_->setText(
        tr("Quality thresholds (%1): all evaluated elements within thresholds")
          .arg(profileLabel));
    }
    thresholdSummary_->setAccessibleName(thresholdSummary_->text());
    thresholdSummary_->setVisible(true);
    const bool showOptimize = summary.criticalTetrahedronCount > 0;
    optimizeMeshButton_->setVisible(showOptimize);
    optimizeMeshButton_->setEnabled(showOptimize && coloringAvailable_);
    return;
  }

  // Fallback when only summary extrema are present (no per-element metrics cached).
  bool matchedAnySummary = false;
  bool hasWarning = false;
  bool hasCritical = false;
  bool hasCriticalTet = false;
  for (const auto& entry : activeProfile->entries)
  {
    const auto found = std::find_if(
      currentQuality_->numericSummaries.cbegin(),
      currentQuality_->numericSummaries.cend(),
      [metric = entry.metric](const application::AcceptedMeshQualityNumericSummary& s) {
        return s.metric == metric && s.sampleCount > 0;
      });
    if (found == currentQuality_->numericSummaries.cend())
    {
      continue;
    }
    const auto direction = mesh_quality::metricDirection(entry.metric);
    const std::optional<double> worstValue =
      direction == mesh_quality::MeshQualityDirection::HigherIsBetter
        ? found->minimum
        : found->maximum;
    if (!worstValue.has_value())
    {
      continue;
    }
    matchedAnySummary = true;
    const auto band = mesh_quality::classifyMetric(
      entry.metric, worstValue, std::nullopt, *activeProfile);
    if (band == mesh_quality::MeshQualityBand::Critical)
    {
      hasCritical = true;
      if (entry.metric == mesh_quality::MeshQualityMetric::TetrahedronAspectRatio
          || entry.metric == mesh_quality::MeshQualityMetric::TetrahedronMinimumDihedralAngle
          || entry.metric == mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian)
      {
        hasCriticalTet = true;
      }
    }
    else if (band == mesh_quality::MeshQualityBand::Warning)
    {
      hasWarning = true;
    }
  }

  if (!matchedAnySummary)
  {
    thresholdSummary_->clear();
    thresholdSummary_->setVisible(false);
    optimizeMeshButton_->setVisible(false);
    optimizeMeshButton_->setEnabled(false);
    return;
  }

  if (hasCritical)
  {
    thresholdSummary_->setStyleSheet(QStringLiteral("color: #b91c1c; font-weight: 600;"));
    thresholdSummary_->setText(
      tr("Quality thresholds (%1): summary extrema exceed critical thresholds")
        .arg(profileLabel));
  }
  else if (hasWarning)
  {
    thresholdSummary_->setStyleSheet(QStringLiteral("color: #b45309; font-weight: 600;"));
    thresholdSummary_->setText(
      tr("Quality thresholds (%1): summary extrema exceed warning thresholds")
        .arg(profileLabel));
  }
  else
  {
    thresholdSummary_->setStyleSheet(QStringLiteral("color: #15803d;"));
    thresholdSummary_->setText(
      tr("Quality thresholds (%1): summary extrema within thresholds")
        .arg(profileLabel));
  }
  thresholdSummary_->setAccessibleName(thresholdSummary_->text());
  thresholdSummary_->setVisible(true);
  const bool showOptimize = hasCriticalTet && currentQuality_->tetrahedronCount > 0;
  optimizeMeshButton_->setVisible(showOptimize);
  optimizeMeshButton_->setEnabled(showOptimize && coloringAvailable_);
}

void QualityInspectionPanel::showAppliedColoring(bool succeeded)
{
  if (!succeeded)
  {
    coloringLegend_->setText(tr("Surface display unavailable. Apply to retry."));
    return;
  }
  const auto request = coloringRequest();
  if (!request)
  {
    coloringLegend_->clear();
    return;
  }
  if (request->metric == mesh_quality::MeshQualityMetric::TriangleNormalConsistent)
  {
    coloringLegend_->setText(tr("Applied normal consistency — Green: consistent | Red: inconsistent | Gray: unavailable"));
    return;
  }
  if (request->metric == mesh_quality::MeshQualityMetric::TetrahedronSignedVolume)
  {
    coloringLegend_->setText(tr("Applied %1 — Green: positive | Red: non-positive | Gray: unavailable")
      .arg(coloringMetric_->currentText()));
    return;
  }
  const auto thresholds = mesh_quality::thresholdFor(
    request->profile, request->metric);
  if (!thresholds)
  {
    coloringLegend_->setText(tr("Applied %1 — Green: good | Red: critical | Gray: unavailable")
      .arg(coloringMetric_->currentText()));
    return;
  }
  const bool higher = mesh_quality::metricDirection(request->metric)
    == mesh_quality::MeshQualityDirection::HigherIsBetter;
  coloringLegend_->setText(tr("Applied %1 — Green: %2 %3 | Amber: between boundaries | Red: %4 %5 | Gray: unavailable")
    .arg(coloringMetric_->currentText(), higher ? ">=" : "<=")
    .arg(thresholds->warningBoundary).arg(higher ? "<" : ">")
    .arg(thresholds->criticalBoundary));
}
}
