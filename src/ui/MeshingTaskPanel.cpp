#include "ui/MeshingTaskPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <array>
#include <type_traits>

namespace cceda::ui
{
namespace
{
constexpr std::uint64_t MillisecondsPerMinute = 60 * 1000;
constexpr std::uint64_t BytesPerMiB = 1024 * 1024;
}

MeshingTaskPanel::MeshingTaskPanel(QWidget* parent) : QWidget(parent)
{
  setObjectName("meshingTaskPanel");
  setAccessibleName(tr("Meshing task"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(8, 8, 8, 8);
  layout->setSpacing(8);

  edgeGuidanceBanner_ = new QWidget(this);
  edgeGuidanceBanner_->setObjectName("meshingEdgeGuidanceBanner");
  auto* guidanceLayout = new QHBoxLayout(edgeGuidanceBanner_);
  guidanceLayout->setContentsMargins(6, 4, 6, 4);
  guidanceLayout->setSpacing(8);
  edgeGuidanceLabel_ = new QLabel(edgeGuidanceBanner_);
  edgeGuidanceLabel_->setObjectName("meshingEdgeGuidanceLabel");
  edgeGuidanceLabel_->setWordWrap(true);
  edgeGuidanceLabel_->setStyleSheet(QStringLiteral("color: #b45309; font-weight: 600;"));
  autoHealSafeButton_ = new QPushButton(tr("Auto-Heal Safe"), edgeGuidanceBanner_);
  autoHealSafeButton_->setObjectName("meshingAutoHealSafeButton");
  autoHealSafeButton_->setAccessibleName(tr("Run safe automatic geometry healing before meshing"));
  autoHealSafeButton_->setVisible(false);
  connect(autoHealSafeButton_, &QPushButton::clicked, this, [this] {
    if (!busy_ && !generationBlocked_)
    {
      emit autoHealSafeRequested();
    }
  });
  guidanceLayout->addWidget(edgeGuidanceLabel_, 1);
  guidanceLayout->addWidget(autoHealSafeButton_, 0, Qt::AlignRight);
  edgeGuidanceBanner_->setVisible(false);
  layout->addWidget(edgeGuidanceBanner_);

  auto* settings = new QHBoxLayout;
  settings->setSpacing(8);

  auto* minimumLabel = new QLabel(tr("Minimum size:"), this);
  minimumSize_ = new QDoubleSpinBox(this);
  minimumSize_->setObjectName("minimumMeshSize");
  minimumSize_->setAccessibleName(tr("Minimum mesh size"));
  minimumSize_->setRange(0.0, 1'000'000.0);
  minimumSize_->setDecimals(6);
  minimumSize_->setSingleStep(0.1);
  minimumSize_->setSpecialValueText(tr("Automatic"));
  minimumSize_->setSuffix(tr(" mm"));
  minimumSize_->setKeyboardTracking(false);
  minimumLabel->setBuddy(minimumSize_);

  auto* maximumLabel = new QLabel(tr("Maximum size:"), this);
  maximumSize_ = new QDoubleSpinBox(this);
  maximumSize_->setObjectName("maximumMeshSize");
  maximumSize_->setAccessibleName(tr("Maximum mesh size"));
  maximumSize_->setRange(0.0, 1'000'000.0);
  maximumSize_->setDecimals(6);
  maximumSize_->setSingleStep(0.1);
  maximumSize_->setSpecialValueText(tr("Automatic"));
  maximumSize_->setSuffix(tr(" mm"));
  maximumSize_->setKeyboardTracking(false);
  maximumLabel->setBuddy(maximumSize_);

  auto* modeLabel = new QLabel(tr("Mode:"), this);
  mode_ = new QComboBox(this);
  mode_->setObjectName("meshGenerationMode");
  mode_->setAccessibleName(tr("Mesh generation mode"));
  mode_->addItem(tr("Independent solids"),
    static_cast<int>(domain::MeshGenerationMode::IndependentSolids));
  mode_->addItem(tr("Conformal multi-region"),
    static_cast<int>(domain::MeshGenerationMode::ConformalMultiRegion));
  modeLabel->setBuddy(mode_);

  generateButton_ =
      new QPushButton(style()->standardIcon(QStyle::SP_MediaPlay), tr("Generate Mesh"), this);
  generateButton_->setObjectName("generateMeshButton");
  generateButton_->setAccessibleName(tr("Generate mesh"));
  generateButton_->setToolTip(tr("Generate a volume mesh for the current geometry"));

  optimizeButton_ =
      new QPushButton(style()->standardIcon(QStyle::SP_DialogApplyButton), tr("Optimize Mesh"), this);
  optimizeButton_->setObjectName("optimizeMeshButton");
  optimizeButton_->setAccessibleName(tr("Optimize mesh"));
  optimizeButton_->setToolTip(tr("Optimize tetrahedral quality of the current mesh"));

  cancelButton_ =
      new QPushButton(style()->standardIcon(QStyle::SP_DialogCancelButton), tr("Cancel"), this);
  cancelButton_->setObjectName("cancelMeshButton");
  cancelButton_->setAccessibleName(tr("Cancel meshing"));
  cancelButton_->setToolTip(tr("Cancel the active meshing task"));

  settings->addWidget(minimumLabel);
  settings->addWidget(minimumSize_);
  settings->addSpacing(8);
  settings->addWidget(maximumLabel);
  settings->addWidget(maximumSize_);
  settings->addSpacing(8);
  settings->addWidget(modeLabel);
  settings->addWidget(mode_);
  settings->addStretch(1);
  settings->addWidget(generateButton_);
  settings->addWidget(optimizeButton_);
  settings->addWidget(cancelButton_);
  layout->addLayout(settings);

  advancedSettings_ = new QToolButton(this);
  advancedSettings_->setObjectName("advancedMeshingSettings");
  advancedSettings_->setText(tr("Advanced"));
  advancedSettings_->setAccessibleName(tr("Advanced meshing settings"));
  advancedSettings_->setCheckable(true);
  advancedSettings_->setArrowType(Qt::RightArrow);
  advancedSettings_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  layout->addWidget(advancedSettings_, 0, Qt::AlignLeft);

  advancedSettingsPanel_ = new QWidget(this);
  auto* advancedLayout = new QGridLayout(advancedSettingsPanel_);
  advancedLayout->setContentsMargins(20, 0, 0, 0);
  advancedLayout->setSpacing(8);

  auto* curvatureLabel = new QLabel(tr("Curvature:"), advancedSettingsPanel_);
  curvatureElements_ = new QSpinBox(advancedSettingsPanel_);
  curvatureElements_->setObjectName("curvatureElementsPerCircle");
  curvatureElements_->setAccessibleName(tr("Curvature elements per circle"));
  curvatureElements_->setRange(
    0, static_cast<int>(domain::MaximumCurvatureElementsPerCircle));
  curvatureElements_->setSpecialValueText(tr("Disabled"));
  curvatureElements_->setSuffix(tr(" / circle"));
  curvatureElements_->setKeyboardTracking(false);
  curvatureLabel->setBuddy(curvatureElements_);

  optimizeTetrahedra_ = new QCheckBox(
    tr("Optimize tetrahedra"), advancedSettingsPanel_);
  optimizeTetrahedra_->setObjectName("optimizeTetrahedra");
  optimizeTetrahedra_->setAccessibleName(tr("Optimize tetrahedra"));

  auto* algorithmLabel = new QLabel(tr("Algorithm:"), advancedSettingsPanel_);
  algorithm_ = new QComboBox(advancedSettingsPanel_);
  algorithm_->setObjectName("meshGenerationAlgorithm");
  algorithm_->setAccessibleName(tr("Volume mesh algorithm"));
  algorithm_->addItem(tr("Delaunay"),
    static_cast<int>(domain::MeshGenerationAlgorithm::Delaunay));
  algorithm_->addItem(tr("HXT"),
    static_cast<int>(domain::MeshGenerationAlgorithm::Hxt));
  algorithmLabel->setBuddy(algorithm_);

  automaticRetry_ = new QCheckBox(
    tr("Automatic retry"), advancedSettingsPanel_);
  automaticRetry_->setObjectName("automaticMeshRetry");
  automaticRetry_->setAccessibleName(tr("Automatic mesh retry"));

  auto* maximumAttemptsLabel = new QLabel(
    tr("Attempts:"), advancedSettingsPanel_);
  maximumAttempts_ = new QSpinBox(advancedSettingsPanel_);
  maximumAttempts_->setObjectName("maximumMeshAttempts");
  maximumAttempts_->setAccessibleName(tr("Maximum mesh attempts"));
  maximumAttempts_->setRange(
    1, static_cast<int>(domain::MaximumAutomaticMeshingAttempts));
  maximumAttempts_->setValue(
    static_cast<int>(domain::MaximumAutomaticMeshingAttempts));
  maximumAttempts_->setEnabled(false);
  maximumAttemptsLabel->setBuddy(maximumAttempts_);

  auto* threadsLabel = new QLabel(tr("Threads:"), advancedSettingsPanel_);
  maximumThreads_ = new QSpinBox(advancedSettingsPanel_);
  maximumThreads_->setObjectName("maximumMeshingThreads");
  maximumThreads_->setAccessibleName(tr("Maximum meshing threads"));
  maximumThreads_->setRange(0, static_cast<int>(domain::MaximumMeshingThreads));
  maximumThreads_->setSpecialValueText(tr("Automatic"));
  maximumThreads_->setKeyboardTracking(false);
  threadsLabel->setBuddy(maximumThreads_);

  auto* maximumMinutesLabel = new QLabel(tr("Time limit:"), advancedSettingsPanel_);
  maximumMinutes_ = new QSpinBox(advancedSettingsPanel_);
  maximumMinutes_->setObjectName("maximumMeshingMinutes");
  maximumMinutes_->setAccessibleName(tr("Maximum meshing time"));
  maximumMinutes_->setRange(0, 24 * 60);
  maximumMinutes_->setSpecialValueText(tr("Disabled"));
  maximumMinutes_->setSuffix(tr(" min"));
  maximumMinutes_->setKeyboardTracking(false);
  maximumMinutesLabel->setBuddy(maximumMinutes_);

  auto* maximumMemoryLabel = new QLabel(
    tr("Memory limit:"), advancedSettingsPanel_);
  maximumMemoryMiB_ = new QSpinBox(advancedSettingsPanel_);
  maximumMemoryMiB_->setObjectName("maximumMeshingMemoryMiB");
  maximumMemoryMiB_->setAccessibleName(tr("Maximum meshing working set"));
  maximumMemoryMiB_->setRange(0, 256 * 1024);
  maximumMemoryMiB_->setSpecialValueText(tr("Disabled"));
  maximumMemoryMiB_->setSuffix(tr(" MiB"));
  maximumMemoryMiB_->setKeyboardTracking(false);
  maximumMemoryLabel->setBuddy(maximumMemoryMiB_);

  auto* optimizerLabel = new QLabel(tr("Optimizer:"), advancedSettingsPanel_);
  optimizationBackend_ = new QComboBox(advancedSettingsPanel_);
  optimizationBackend_->setObjectName("meshOptimizationBackend");
  optimizationBackend_->setAccessibleName(tr("Mesh optimization backend"));
  optimizationBackend_->addItem(tr("Native (Smooth + Flips)"),
    static_cast<int>(domain::MeshOptimizationBackend::Native));
  optimizationBackend_->addItem(tr("Gmsh (Relocate3D)"),
    static_cast<int>(domain::MeshOptimizationBackend::Gmsh));
  optimizerLabel->setBuddy(optimizationBackend_);

  auto* optModeLabel = new QLabel(tr("Opt. mode:"), advancedSettingsPanel_);
  optimizationMode_ = new QComboBox(advancedSettingsPanel_);
  optimizationMode_->setObjectName("meshOptimizationMode");
  optimizationMode_->setAccessibleName(tr("Mesh optimization mode"));
  optimizationMode_->addItem(tr("Standard"),
    static_cast<int>(domain::MeshOptimizationMode::Standard));
  optimizationMode_->addItem(tr("Multi-pass"),
    static_cast<int>(domain::MeshOptimizationMode::MultiPass));
  optModeLabel->setBuddy(optimizationMode_);

  resetDefaultsButton_ = new QPushButton(
    style()->standardIcon(QStyle::SP_BrowserReload),
    tr("Reset Defaults"), advancedSettingsPanel_);
  resetDefaultsButton_->setObjectName("resetMeshingDefaults");
  resetDefaultsButton_->setAccessibleName(tr("Reset meshing defaults"));

  advancedLayout->addWidget(curvatureLabel, 0, 0);
  advancedLayout->addWidget(curvatureElements_, 0, 1);
  advancedLayout->addWidget(optimizeTetrahedra_, 0, 2);
  advancedLayout->addWidget(threadsLabel, 0, 3);
  advancedLayout->addWidget(maximumThreads_, 0, 4);
  advancedLayout->addWidget(algorithmLabel, 1, 0);
  advancedLayout->addWidget(algorithm_, 1, 1);
  advancedLayout->addWidget(automaticRetry_, 1, 2);
  advancedLayout->addWidget(maximumAttemptsLabel, 1, 3);
  advancedLayout->addWidget(maximumAttempts_, 1, 4);
  advancedLayout->addWidget(maximumMinutesLabel, 2, 0);
  advancedLayout->addWidget(maximumMinutes_, 2, 1);
  advancedLayout->addWidget(maximumMemoryLabel, 2, 2);
  advancedLayout->addWidget(maximumMemoryMiB_, 2, 3, 1, 2);
  advancedLayout->addWidget(optimizerLabel, 3, 0);
  advancedLayout->addWidget(optimizationBackend_, 3, 1);
  advancedLayout->addWidget(optModeLabel, 3, 2);
  advancedLayout->addWidget(optimizationMode_, 3, 3, 1, 2);
  advancedLayout->setColumnStretch(5, 1);
  advancedLayout->addWidget(resetDefaultsButton_, 0, 6, 4, 1);
  advancedSettingsPanel_->setVisible(false);
  layout->addWidget(advancedSettingsPanel_);

  initLocalConstraintsSection(this, layout);

  progress_ = new QProgressBar(this);
  progress_->setObjectName("meshingProgress");
  progress_->setAccessibleName(tr("Meshing progress"));
  progress_->setRange(0, 100);
  progress_->setValue(0);
  progress_->setTextVisible(true);
  layout->addWidget(progress_);

  status_ = new QLabel(tr("Import a meshable STEP model"), this);
  status_->setObjectName("meshingStatus");
  settingsMismatch_ = new QLabel(
    tr("Settings changed since the current mesh was generated; remesh to apply."), this);
  settingsMismatch_->setObjectName("meshingSettingsMismatch");
  settingsMismatch_->setWordWrap(true);
  settingsMismatch_->setStyleSheet(QStringLiteral("color: #b45309; font-weight: 600;"));
  settingsMismatch_->setVisible(false);
  summary_ = new QLabel(this);
  summary_->setObjectName("meshingSummary");
  summary_->setWordWrap(true);
  summary_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
  layout->addWidget(status_);
  layout->addWidget(settingsMismatch_);
  layout->addWidget(summary_);

  taskHistoryToggle_ = new QToolButton(this);
  taskHistoryToggle_->setObjectName("taskHistoryToggle");
  taskHistoryToggle_->setText(tr("Task History (0)"));
  taskHistoryToggle_->setAccessibleName(tr("Meshing task history"));
  taskHistoryToggle_->setCheckable(true);
  taskHistoryToggle_->setArrowType(Qt::RightArrow);
  taskHistoryToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  layout->addWidget(taskHistoryToggle_, 0, Qt::AlignLeft);

  taskHistoryTable_ = new QTableWidget(0, 7, this);
  taskHistoryTable_->setObjectName("meshingTaskHistoryTable");
  taskHistoryTable_->setAccessibleName(tr("Meshing job history summaries"));
  taskHistoryTable_->setHorizontalHeaderLabels({
    tr("Job ID"), tr("Kind"), tr("Outcome"), tr("Revisions"),
    tr("Elements"), tr("Time / Peak"), tr("Error")});
  taskHistoryTable_->setAlternatingRowColors(true);
  taskHistoryTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  taskHistoryTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  taskHistoryTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  taskHistoryTable_->verticalHeader()->hide();
  taskHistoryTable_->verticalHeader()->setDefaultSectionSize(22);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
  taskHistoryTable_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::Stretch);
  taskHistoryTable_->setVisible(false);
  layout->addWidget(taskHistoryTable_);

  connect(taskHistoryToggle_, &QToolButton::toggled, this, [this](bool expanded) {
    taskHistoryToggle_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    taskHistoryTable_->setVisible(expanded);
  });

  connect(generateButton_, &QPushButton::clicked, this, [this] { requestGeneration(); });
  connect(optimizeButton_, &QPushButton::clicked, this, &MeshingTaskPanel::optimizeRequested);
  connect(cancelButton_, &QPushButton::clicked, this, &MeshingTaskPanel::cancelRequested);
  connect(advancedSettings_, &QToolButton::toggled, this, [this](bool expanded) {
    advancedSettings_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    advancedSettingsPanel_->setVisible(expanded);
  });
  connect(resetDefaultsButton_, &QPushButton::clicked,
    this, [this] { resetDefaults(); });
  connect(automaticRetry_, &QCheckBox::toggled,
    maximumAttempts_, &QSpinBox::setEnabled);
  for (auto* combo : {mode_, algorithm_})
  {
    connect(combo, &QComboBox::currentIndexChanged, this, &MeshingTaskPanel::settingsChanged);
  }
  for (auto* spin : {curvatureElements_, maximumThreads_, maximumAttempts_})
  {
    connect(spin, &QSpinBox::valueChanged, this, &MeshingTaskPanel::settingsChanged);
  }
  for (auto* check : {optimizeTetrahedra_, automaticRetry_})
  {
    connect(check, &QCheckBox::toggled, this, &MeshingTaskPanel::settingsChanged);
  }
  const auto trackRoundedSetting = [this](auto* control, auto& exact) {
    using Control = std::remove_pointer_t<decltype(control)>;
    connect(control, &Control::valueChanged, this, [this, control, &exact] {
      exact.reset();
      control->setToolTip({});
      emit settingsChanged();
    });
  };
  trackRoundedSetting(minimumSize_, restoredMinimum_);
  trackRoundedSetting(maximumSize_, restoredMaximum_);
  trackRoundedSetting(maximumMinutes_, restoredElapsedLimit_);
  trackRoundedSetting(maximumMemoryMiB_, restoredMemoryLimit_);
  setBusy(false);
}

void MeshingTaskPanel::setGeometryAvailable(bool available)
{
  geometryAvailable_ = available;
  if (!busy_)
  {
    updateActionButtons();
    status_->setText(geometryAvailable_ ? tr("Ready to generate mesh")
                                        : tr("Import a meshable STEP model"));
    if (!geometryAvailable_)
    {
      summary_->clear();
    }
  }
}

void MeshingTaskPanel::setMeshReady(bool ready)
{
  meshReady_ = ready;
  if (!busy_)
  {
    updateActionButtons();
  }
}

void MeshingTaskPanel::setExportBlocked(bool blocked)
{
  exportBlocked_ = blocked;
  if (!busy_)
  {
    updateActionButtons();
  }
}

void MeshingTaskPanel::setSettingsMismatch(bool mismatched)
{
  if (settingsMismatch_ != nullptr)
  {
    settingsMismatch_->setVisible(mismatched && meshReady_);
  }
}

void MeshingTaskPanel::updateActionButtons()
{
  generateButton_->setEnabled(!busy_ && geometryAvailable_ && !generationBlocked_);
  optimizeButton_->setEnabled(
    !busy_ && meshReady_ && !generationBlocked_ && !exportBlocked_);
  cancelButton_->setEnabled(busy_);
  if (autoHealSafeButton_ != nullptr)
  {
    autoHealSafeButton_->setEnabled(!busy_ && !generationBlocked_);
  }
  updateLocalConstraintControls();
}

void MeshingTaskPanel::setGenerationBlocked(bool blocked)
{
  generationBlocked_ = blocked;
  if (!busy_)
  {
    updateActionButtons();
  }
}

void MeshingTaskPanel::commitSettingsEdits()
{
  const std::array<QAbstractSpinBox*, 9> controls{minimumSize_, maximumSize_,
    curvatureElements_, maximumAttempts_, maximumThreads_, maximumMinutes_, maximumMemoryMiB_,
    localTargetSize_, localTransitionDistance_};
  for (auto* control : controls)
  {
    if (control != nullptr) { control->interpretText(); }
  }
}

domain::MeshGenerationSettings MeshingTaskPanel::settings() const noexcept
{
  return {
    restoredMinimum_.value_or(minimumSize_->value()),
    restoredMaximum_.value_or(maximumSize_->value()),
    static_cast<std::uint32_t>(curvatureElements_->value()),
    optimizeTetrahedra_->isChecked(),
    static_cast<std::uint32_t>(maximumThreads_->value()),
    static_cast<domain::MeshGenerationAlgorithm>(
      algorithm_->currentData().toInt()),
  };
}

domain::MeshGenerationMode MeshingTaskPanel::mode() const noexcept
{
  const int value = mode_->currentData().toInt();
  return value == static_cast<int>(domain::MeshGenerationMode::ConformalMultiRegion)
    ? domain::MeshGenerationMode::ConformalMultiRegion
    : domain::MeshGenerationMode::IndependentSolids;
}

domain::MeshOptimizationBackend MeshingTaskPanel::optimizationBackend() const noexcept
{
  const int value = optimizationBackend_->currentData().toInt();
  return value == static_cast<int>(domain::MeshOptimizationBackend::Gmsh)
    ? domain::MeshOptimizationBackend::Gmsh
    : domain::MeshOptimizationBackend::Native;
}

domain::MeshOptimizationMode MeshingTaskPanel::optimizationMode() const noexcept
{
  const int value = optimizationMode_->currentData().toInt();
  return value == static_cast<int>(domain::MeshOptimizationMode::MultiPass)
    ? domain::MeshOptimizationMode::MultiPass
    : domain::MeshOptimizationMode::Standard;
}

domain::MeshingResourceLimits MeshingTaskPanel::resourceLimits() const noexcept
{
  return {
    restoredElapsedLimit_.value_or(maximumMinutes_->value() * MillisecondsPerMinute),
    restoredMemoryLimit_.value_or(maximumMemoryMiB_->value() * BytesPerMiB),
  };
}

domain::MeshingRetryPolicy MeshingTaskPanel::retryPolicy() const noexcept
{
  return {
    automaticRetry_->isChecked(),
    static_cast<std::uint32_t>(maximumAttempts_->value()),
  };
}

void MeshingTaskPanel::setBusy(bool busy)
{
  busy_ = busy;
  minimumSize_->setEnabled(!busy_);
  maximumSize_->setEnabled(!busy_);
  mode_->setEnabled(!busy_);
  advancedSettings_->setEnabled(!busy_);
  advancedSettingsPanel_->setEnabled(!busy_);
  if (localConstraintsToggle_ != nullptr) { localConstraintsToggle_->setEnabled(!busy_); }
  if (localConstraintsPanel_ != nullptr) { localConstraintsPanel_->setEnabled(!busy_); }
  if (autoHealSafeButton_ != nullptr) { autoHealSafeButton_->setEnabled(!busy_ && !generationBlocked_); }
  updateActionButtons();
}

void MeshingTaskPanel::setGeometryEdgeGuidance(
  std::size_t degeneratedEdgeCount, std::size_t smallEdgeCount)
{
  if (edgeGuidanceBanner_ == nullptr || edgeGuidanceLabel_ == nullptr
      || autoHealSafeButton_ == nullptr)
  {
    return;
  }
  if (degeneratedEdgeCount == 0 && smallEdgeCount == 0)
  {
    edgeGuidanceLabel_->clear();
    autoHealSafeButton_->setVisible(false);
    edgeGuidanceBanner_->setVisible(false);
    return;
  }

  if (degeneratedEdgeCount > 0 && smallEdgeCount > 0)
  {
    edgeGuidanceLabel_->setText(
      tr("Geometry diagnostics found %1 degenerated edge(s) and %2 small edge(s), which may create low-quality elements. Consider running Auto-Heal Safe or adjusting minimum mesh size.")
        .arg(static_cast<qulonglong>(degeneratedEdgeCount))
        .arg(static_cast<qulonglong>(smallEdgeCount)));
  }
  else if (degeneratedEdgeCount > 0)
  {
    edgeGuidanceLabel_->setText(
      tr("Geometry diagnostics found %1 degenerated edge(s). Consider running Auto-Heal Safe before meshing.")
        .arg(static_cast<qulonglong>(degeneratedEdgeCount)));
  }
  else
  {
    edgeGuidanceLabel_->setText(
      tr("Geometry diagnostics found %1 small edge(s), which may produce high-aspect-ratio elements. Consider adjusting minimum mesh size or repairing small features in the Issues panel.")
        .arg(static_cast<qulonglong>(smallEdgeCount)));
  }
  edgeGuidanceLabel_->setAccessibleName(edgeGuidanceLabel_->text());
  autoHealSafeButton_->setVisible(degeneratedEdgeCount > 0);
  autoHealSafeButton_->setEnabled(!busy_ && !generationBlocked_);
  edgeGuidanceBanner_->setVisible(true);
}

void MeshingTaskPanel::requestGeneration()
{
  if (!domain::isValidMeshGenerationSettings(settings()))
  {
    status_->setText(tr("Check mesh size settings"));
    summary_->setText(tr("Minimum size cannot exceed maximum size."));
    minimumSize_->setFocus(Qt::OtherFocusReason);
    return;
  }
  emit generateRequested();
}

void MeshingTaskPanel::resetDefaults()
{
  applySettings(domain::MeshGenerationMode::IndependentSolids, {}, {}, {});
  if (optimizationBackend_ != nullptr)
  {
    optimizationBackend_->setCurrentIndex(
      optimizationBackend_->findData(static_cast<int>(domain::MeshOptimizationBackend::Native)));
  }
  if (optimizationMode_ != nullptr)
  {
    optimizationMode_->setCurrentIndex(
      optimizationMode_->findData(static_cast<int>(domain::MeshOptimizationMode::Standard)));
  }
  emit settingsChanged();
}

void MeshingTaskPanel::applySettings(domain::MeshGenerationMode mode,
  const domain::MeshGenerationSettings& settings, const domain::MeshingResourceLimits& limits,
  const domain::MeshingRetryPolicy& retry)
{
  const QSignalBlocker blocker(this);
  mode_->setCurrentIndex(mode_->findData(static_cast<int>(mode)));
  algorithm_->setCurrentIndex(algorithm_->findData(static_cast<int>(settings.algorithm)));
  curvatureElements_->setValue(static_cast<int>(settings.curvatureElementsPerCircle));
  maximumThreads_->setValue(static_cast<int>(settings.maximumThreads));
  optimizeTetrahedra_->setChecked(settings.optimizeTetrahedra);
  automaticRetry_->setChecked(retry.automaticRetry);
  maximumAttempts_->setValue(static_cast<int>(retry.maximumAttempts));

  // Packages can store finer precision than the controls display. Keep each
  // exact value until its corresponding control is edited.
  const auto setSize = [this](QDoubleSpinBox* control, auto& exact, double value) {
    control->setValue(value);
    exact = control->value() == value ? std::nullopt : std::optional<double>(value);
    control->setToolTip(exact ? tr("Stored value: %1 mm").arg(value, 0, 'g', 17) : QString{});
  };
  const auto setLimit = [](QSpinBox* control, auto& exact, std::uint64_t value,
    std::uint64_t unit, const QString& tooltip) {
    const auto displayed = (value + unit - 1) / unit;
    control->setValue(static_cast<int>(displayed));
    exact = displayed * unit == value ? std::nullopt : std::optional<std::uint64_t>(value);
    control->setToolTip(exact ? tooltip : QString{});
  };
  setSize(minimumSize_, restoredMinimum_, settings.minimumSizeMm);
  setSize(maximumSize_, restoredMaximum_, settings.maximumSizeMm);
  setLimit(maximumMinutes_, restoredElapsedLimit_, limits.maximumElapsedMilliseconds,
    MillisecondsPerMinute, tr("Stored limit: %1 ms").arg(limits.maximumElapsedMilliseconds));
  setLimit(maximumMemoryMiB_, restoredMemoryLimit_, limits.maximumWorkingSetBytes,
    BytesPerMiB, tr("Stored limit: %1 bytes").arg(limits.maximumWorkingSetBytes));
}

void MeshingTaskPanel::resetTaskResult()
{
  meshReady_ = false;
  setSettingsMismatch(false);
  progress_->setRange(0, 100);
  progress_->setValue(0);
  summary_->clear();
  summary_->setToolTip({});
  setGeometryAvailable(geometryAvailable_);
}

void MeshingTaskPanel::showRestoredMesh(const domain::MeshModel& mesh,
  const application::AcceptedMeshQuality& quality)
{
  resetTaskResult();
  meshReady_ = true;
  updateActionButtons();
  progress_->setValue(100);
  status_->setText(tr("Mesh ready"));
  summary_->setText(tr("Revision %1 | %2 nodes | %3 triangles | %4 tetrahedra | Quality valid")
    .arg(mesh.meshRevision).arg(mesh.nodes.size()).arg(quality.triangleCount).arg(quality.tetrahedronCount));
}
}
