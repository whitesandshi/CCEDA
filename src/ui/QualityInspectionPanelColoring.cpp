#include "ui/QualityInspectionPanel.h"

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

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
