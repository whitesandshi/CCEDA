#include "ui/MeshingTaskPanel.h"

#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace cceda::ui
{
namespace
{
QString constraintKindText(domain::MeshConstraintTargetKind kind)
{
  return kind == domain::MeshConstraintTargetKind::Face
    ? MeshingTaskPanel::tr("Face")
    : MeshingTaskPanel::tr("Solid");
}
} // namespace

void MeshingTaskPanel::initLocalConstraintsSection(
  QWidget* parent, QVBoxLayout* parentLayout)
{
  localConstraintsToggle_ = new QToolButton(parent);
  localConstraintsToggle_->setObjectName("localSizingToggle");
  localConstraintsToggle_->setText(tr("Local Sizing (0)"));
  localConstraintsToggle_->setAccessibleName(tr("Local mesh sizing constraints"));
  localConstraintsToggle_->setCheckable(true);
  localConstraintsToggle_->setArrowType(Qt::RightArrow);
  localConstraintsToggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  parentLayout->addWidget(localConstraintsToggle_, 0, Qt::AlignLeft);

  localConstraintsPanel_ = new QWidget(parent);
  localConstraintsPanel_->setObjectName("localSizingPanel");
  auto* sectionLayout = new QVBoxLayout(localConstraintsPanel_);
  sectionLayout->setContentsMargins(20, 0, 0, 0);
  sectionLayout->setSpacing(6);

  auto* controlsRow = new QHBoxLayout;
  controlsRow->setSpacing(8);

  localTargetLabel_ = new QLabel(
    tr("Select a Solid or Face in the model tree or 3D view"),
    localConstraintsPanel_);
  localTargetLabel_->setObjectName("localSizingTargetLabel");

  auto* sizeLabel = new QLabel(tr("Target size:"), localConstraintsPanel_);
  localTargetSize_ = new QDoubleSpinBox(localConstraintsPanel_);
  localTargetSize_->setObjectName("localSizingTargetSize");
  localTargetSize_->setAccessibleName(tr("Local target mesh size"));
  localTargetSize_->setRange(0.000001, domain::MaximumMeshSizeMm);
  localTargetSize_->setDecimals(6);
  localTargetSize_->setSingleStep(0.1);
  localTargetSize_->setValue(0.5);
  localTargetSize_->setSuffix(tr(" mm"));
  localTargetSize_->setKeyboardTracking(false);
  sizeLabel->setBuddy(localTargetSize_);

  auto* transitionLabel = new QLabel(tr("Transition:"), localConstraintsPanel_);
  localTransitionDistance_ = new QDoubleSpinBox(localConstraintsPanel_);
  localTransitionDistance_->setObjectName("localSizingTransitionDistance");
  localTransitionDistance_->setAccessibleName(tr("Local sizing transition distance"));
  localTransitionDistance_->setRange(0.0, domain::MaximumMeshSizeMm);
  localTransitionDistance_->setDecimals(6);
  localTransitionDistance_->setSingleStep(0.5);
  localTransitionDistance_->setValue(0.0);
  localTransitionDistance_->setSpecialValueText(tr("Direct"));
  localTransitionDistance_->setSuffix(tr(" mm"));
  localTransitionDistance_->setKeyboardTracking(false);
  transitionLabel->setBuddy(localTransitionDistance_);

  addLocalConstraintButton_ = new QPushButton(tr("Add / Update"), localConstraintsPanel_);
  addLocalConstraintButton_->setObjectName("addLocalSizingButton");
  addLocalConstraintButton_->setAccessibleName(tr("Add or update local sizing constraint"));

  removeLocalConstraintButton_ = new QPushButton(tr("Remove"), localConstraintsPanel_);
  removeLocalConstraintButton_->setObjectName("removeLocalSizingButton");
  removeLocalConstraintButton_->setAccessibleName(tr("Remove selected local sizing constraint"));

  clearLocalConstraintButton_ = new QPushButton(tr("Clear"), localConstraintsPanel_);
  clearLocalConstraintButton_->setObjectName("clearLocalSizingButton");
  clearLocalConstraintButton_->setAccessibleName(tr("Clear all local sizing constraints"));

  controlsRow->addWidget(localTargetLabel_, 1);
  controlsRow->addWidget(sizeLabel);
  controlsRow->addWidget(localTargetSize_);
  controlsRow->addWidget(transitionLabel);
  controlsRow->addWidget(localTransitionDistance_);
  controlsRow->addWidget(addLocalConstraintButton_);
  controlsRow->addWidget(removeLocalConstraintButton_);
  controlsRow->addWidget(clearLocalConstraintButton_);
  sectionLayout->addLayout(controlsRow);

  localConstraintsTable_ = new QTableWidget(0, 5, localConstraintsPanel_);
  localConstraintsTable_->setObjectName("localSizingTable");
  localConstraintsTable_->setAccessibleName(tr("Local mesh sizing constraints table"));
  localConstraintsTable_->setHorizontalHeaderLabels({
    tr("Active"), tr("Kind"), tr("Target"), tr("Target Size"), tr("Transition")});
  localConstraintsTable_->setAlternatingRowColors(true);
  localConstraintsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  localConstraintsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  localConstraintsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  localConstraintsTable_->verticalHeader()->hide();
  localConstraintsTable_->verticalHeader()->setDefaultSectionSize(22);
  localConstraintsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  localConstraintsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  localConstraintsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  localConstraintsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  localConstraintsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
  sectionLayout->addWidget(localConstraintsTable_);

  localConstraintsPanel_->setVisible(false);
  parentLayout->addWidget(localConstraintsPanel_);

  connect(localConstraintsToggle_, &QToolButton::toggled, this, [this](bool expanded) {
    localConstraintsToggle_->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    localConstraintsPanel_->setVisible(expanded);
  });
  connect(addLocalConstraintButton_, &QPushButton::clicked,
    this, [this] { addOrUpdateSelectedLocalConstraint(); });
  connect(removeLocalConstraintButton_, &QPushButton::clicked,
    this, [this] { removeSelectedLocalConstraint(); });
  connect(clearLocalConstraintButton_, &QPushButton::clicked,
    this, [this] { clearLocalConstraints(); });
  connect(localConstraintsTable_, &QTableWidget::itemSelectionChanged,
    this, [this] { updateLocalConstraintControls(); });
  connect(localConstraintsTable_, &QTableWidget::itemChanged,
    this, [this](QTableWidgetItem* item) {
      if (updatingConstraintsTable_ || item == nullptr || item->column() != 0)
      {
        return;
      }
      const int row = item->row();
      if (row < 0 || static_cast<std::size_t>(row) >= localConstraints_.size())
      {
        return;
      }
      const bool checked = item->checkState() == Qt::Checked;
      if (localConstraints_[static_cast<std::size_t>(row)].enabled != checked)
      {
        localConstraints_[static_cast<std::size_t>(row)].enabled = checked;
        emit settingsChanged();
      }
    });
  connect(localConstraintsTable_, &QTableWidget::cellDoubleClicked,
    this, [this](int row, int) {
      if (row >= 0 && static_cast<std::size_t>(row) < localConstraints_.size())
      {
        emit constraintTargetActivated(
          QString::fromStdString(localConstraints_[static_cast<std::size_t>(row)].targetGeometryId));
      }
    });

  updateLocalConstraintControls();
}

void MeshingTaskPanel::setSelectedGeometryTarget(
  std::optional<domain::MeshConstraintTargetKind> kind,
  const std::string& geometryId,
  const QString& displayName)
{
  if (kind && domain::isValidMeshConstraintTargetId(geometryId))
  {
    selectedTargetKind_ = kind;
    selectedTargetGeometryId_ = geometryId;
    selectedTargetDisplayName_ = displayName.isEmpty()
      ? QString::fromStdString(geometryId)
      : displayName;
    localTargetLabel_->setText(
      tr("%1: %2").arg(constraintKindText(*kind), selectedTargetDisplayName_));
    localTargetLabel_->setToolTip(QString::fromStdString(geometryId));

    const auto existing = std::find_if(
      localConstraints_.begin(), localConstraints_.end(),
      [&](const domain::MeshConstraint& c) {
        return c.targetKind == *kind && c.targetGeometryId == geometryId;
      });
    if (existing != localConstraints_.end())
    {
      const QSignalBlocker b1(localTargetSize_);
      const QSignalBlocker b2(localTransitionDistance_);
      localTargetSize_->setValue(existing->targetSizeMm);
      localTransitionDistance_->setValue(existing->transitionDistanceMm);
    }
  }
  else
  {
    selectedTargetKind_.reset();
    selectedTargetGeometryId_.clear();
    selectedTargetDisplayName_.clear();
    localTargetLabel_->setText(
      tr("Select a Solid or Face in the model tree or 3D view"));
    localTargetLabel_->setToolTip({});
  }
  updateLocalConstraintControls();
}

void MeshingTaskPanel::applyLocalConstraints(
  const std::vector<domain::MeshConstraint>& constraints)
{
  if (domain::isValidMeshConstraintList(constraints))
  {
    localConstraints_ = domain::canonicalizeMeshConstraints(constraints);
  }
  else
  {
    localConstraints_.clear();
  }
  refreshLocalConstraintsTable();
  updateLocalConstraintControls();
}

std::vector<domain::MeshConstraint> MeshingTaskPanel::localConstraints() const
{
  return domain::canonicalizeMeshConstraints(localConstraints_);
}

void MeshingTaskPanel::refreshLocalConstraintsTable()
{
  if (localConstraintsToggle_ == nullptr || localConstraintsTable_ == nullptr)
  {
    return;
  }
  updatingConstraintsTable_ = true;
  localConstraintsToggle_->setText(
    tr("Local Sizing (%1)").arg(static_cast<qulonglong>(localConstraints_.size())));
  localConstraintsTable_->clearContents();
  localConstraintsTable_->setRowCount(static_cast<int>(localConstraints_.size()));

  for (std::size_t idx = 0; idx < localConstraints_.size(); ++idx)
  {
    const auto& constraint = localConstraints_[idx];
    const int row = static_cast<int>(idx);

    auto* activeItem = new QTableWidgetItem;
    activeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
    activeItem->setCheckState(constraint.enabled ? Qt::Checked : Qt::Unchecked);
    localConstraintsTable_->setItem(row, 0, activeItem);

    localConstraintsTable_->setItem(
      row, 1, new QTableWidgetItem(constraintKindText(constraint.targetKind)));
    localConstraintsTable_->setItem(
      row, 2, new QTableWidgetItem(QString::fromStdString(constraint.targetGeometryId)));
    localConstraintsTable_->setItem(
      row, 3, new QTableWidgetItem(tr("%1 mm").arg(constraint.targetSizeMm, 0, 'g', 7)));
    localConstraintsTable_->setItem(
      row, 4, new QTableWidgetItem(
        constraint.transitionDistanceMm > 0.0
          ? tr("%1 mm").arg(constraint.transitionDistanceMm, 0, 'g', 7)
          : tr("Direct")));
  }
  updatingConstraintsTable_ = false;
}

void MeshingTaskPanel::updateLocalConstraintControls()
{
  if (addLocalConstraintButton_ == nullptr)
  {
    return;
  }
  const bool hasTarget = selectedTargetKind_.has_value()
    && !selectedTargetGeometryId_.empty();
  const bool hasSelectedRow = localConstraintsTable_ != nullptr
    && localConstraintsTable_->currentRow() >= 0
    && static_cast<std::size_t>(localConstraintsTable_->currentRow()) < localConstraints_.size();
  addLocalConstraintButton_->setEnabled(!busy_ && geometryAvailable_ && hasTarget);
  removeLocalConstraintButton_->setEnabled(!busy_ && hasSelectedRow);
  clearLocalConstraintButton_->setEnabled(!busy_ && !localConstraints_.empty());
}

void MeshingTaskPanel::addOrUpdateSelectedLocalConstraint()
{
  if (!selectedTargetKind_ || selectedTargetGeometryId_.empty())
  {
    return;
  }
  localTargetSize_->interpretText();
  localTransitionDistance_->interpretText();

  domain::MeshConstraint candidate{
    *selectedTargetKind_,
    selectedTargetGeometryId_,
    localTargetSize_->value(),
    localTransitionDistance_->value(),
    true,
  };
  if (!domain::isValidMeshConstraint(candidate))
  {
    status_->setText(tr("Check local mesh size settings"));
    return;
  }

  const auto existing = std::find_if(
    localConstraints_.begin(), localConstraints_.end(),
    [&](const domain::MeshConstraint& c) {
      return c.targetKind == candidate.targetKind
        && c.targetGeometryId == candidate.targetGeometryId;
    });
  if (existing != localConstraints_.end())
  {
    *existing = candidate;
  }
  else
  {
    if (localConstraints_.size() >= domain::MaximumMeshConstraints)
    {
      status_->setText(tr("Maximum local sizing constraint limit reached"));
      return;
    }
    localConstraints_.push_back(std::move(candidate));
  }
  localConstraints_ = domain::canonicalizeMeshConstraints(std::move(localConstraints_));
  refreshLocalConstraintsTable();
  updateLocalConstraintControls();
  emit settingsChanged();
}

void MeshingTaskPanel::removeSelectedLocalConstraint()
{
  if (localConstraintsTable_ == nullptr)
  {
    return;
  }
  const int row = localConstraintsTable_->currentRow();
  if (row < 0 || static_cast<std::size_t>(row) >= localConstraints_.size())
  {
    return;
  }
  localConstraints_.erase(localConstraints_.begin() + row);
  refreshLocalConstraintsTable();
  updateLocalConstraintControls();
  emit settingsChanged();
}

void MeshingTaskPanel::clearLocalConstraints()
{
  if (localConstraints_.empty())
  {
    return;
  }
  localConstraints_.clear();
  refreshLocalConstraintsTable();
  updateLocalConstraintControls();
  emit settingsChanged();
}
}
