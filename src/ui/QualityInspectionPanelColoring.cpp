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
void QualityInspectionPanel::createColoringControls(QVBoxLayout* layout)
{
  auto* form = new QFormLayout;
  coloringPreset_ = new QComboBox(this);
  coloringPreset_->setObjectName("qualityColorPreset");
  coloringPreset_->setAccessibleName(tr("Approved surface quality threshold preset"));
  coloringPreset_->addItem(tr("Custom thresholds"), QString{});
  for (const mesh_quality::MeshQualityThresholdPreset& preset
    : mesh_quality::approvedThresholdProfiles())
  {
    coloringPreset_->addItem(
      QString::fromStdString(preset.displayName), QString::fromStdString(preset.id));
  }
  coloringMetric_ = new QComboBox(this);
  coloringMetric_->setObjectName("qualityColorMetric");
  coloringMetric_->setAccessibleName(tr("Surface quality coloring"));
  coloringMetric_->addItem(tr("Uniform surface"), -1);
  using Metric = mesh_quality::MeshQualityMetric;
  for (const auto metric : {Metric::TriangleArea, Metric::TriangleAspectRatio,
         Metric::TriangleMinimumAngle, Metric::TriangleMaximumAngle,
         Metric::TriangleNormalConsistent})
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
    request.profile = *preset;
  }
  else
  {
    request.profile.id = "workbench-explicit/1";
    if (request.metric == mesh_quality::MeshQualityMetric::TriangleNormalConsistent)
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

void QualityInspectionPanel::setColoringAvailable(bool available)
{
  coloringAvailable_ = available && meshRevision_ > 0;
  updateColoringControls();
}

void QualityInspectionPanel::updateColoringControls()
{
  const int selected = coloringMetric_->currentData().toInt();
  const bool numeric = selected >= 0
    && selected != static_cast<int>(mesh_quality::MeshQualityMetric::TriangleNormalConsistent);
  coloringMetric_->setEnabled(coloringAvailable_);
  coloringPreset_->setEnabled(coloringAvailable_);
  warningBoundary_->setEnabled(coloringAvailable_ && numeric);
  criticalBoundary_->setEnabled(coloringAvailable_ && numeric);
  applyColoring_->setEnabled(coloringAvailable_ && (selected < 0 || coloringRequest().has_value()));
  const bool higher = numeric && mesh_quality::metricDirection(
    static_cast<mesh_quality::MeshQualityMetric>(selected)) == mesh_quality::MeshQualityDirection::HigherIsBetter;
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
