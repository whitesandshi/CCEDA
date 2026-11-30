#include "ui/NamedGroupsPanel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace cceda::ui
{
namespace
{
QString kindDisplayText(domain::MeshNamedGroupKind kind)
{
  return kind == domain::MeshNamedGroupKind::Boundary
    ? NamedGroupsPanel::tr("Boundary (Face)")
    : NamedGroupsPanel::tr("Material (Solid)");
}
}

NamedGroupsPanel::NamedGroupsPanel(QWidget* parent)
  : QWidget(parent)
{
  setObjectName("namedGroupsPanel");
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(6, 6, 6, 6);
  layout->setSpacing(6);

  auto* formRow = new QHBoxLayout();
  kindCombo_ = new QComboBox(this);
  kindCombo_->setObjectName("namedGroupKindCombo");
  kindCombo_->setAccessibleName(tr("Named group kind"));
  kindCombo_->addItem(tr("Material (Solid)"),
    static_cast<int>(domain::MeshNamedGroupKind::Material));
  kindCombo_->addItem(tr("Boundary (Face)"),
    static_cast<int>(domain::MeshNamedGroupKind::Boundary));
  formRow->addWidget(kindCombo_);

  nameEdit_ = new QLineEdit(this);
  nameEdit_->setObjectName("namedGroupNameEdit");
  nameEdit_->setAccessibleName(tr("Named group name"));
  nameEdit_->setPlaceholderText(tr("Group name (e.g. Copper_Die, Heater_Top)"));
  formRow->addWidget(nameEdit_, 1);

  addButton_ = new QPushButton(tr("Create / Add Target"), this);
  addButton_->setObjectName("addNamedGroupButton");
  formRow->addWidget(addButton_);

  removeButton_ = new QPushButton(tr("Remove"), this);
  removeButton_->setObjectName("removeNamedGroupButton");
  formRow->addWidget(removeButton_);

  clearButton_ = new QPushButton(tr("Clear"), this);
  clearButton_->setObjectName("clearNamedGroupsButton");
  formRow->addWidget(clearButton_);
  layout->addLayout(formRow);

  auto* infoRow = new QHBoxLayout();
  targetLabel_ = new QLabel(
    tr("Target: select a Solid or Face in the Model tree or 3D view"), this);
  targetLabel_->setObjectName("namedGroupTargetLabel");
  infoRow->addWidget(targetLabel_, 1);

  statusLabel_ = new QLabel(this);
  statusLabel_->setObjectName("namedGroupStatusLabel");
  infoRow->addWidget(statusLabel_);
  layout->addLayout(infoRow);

  table_ = new QTableWidget(0, 3, this);
  table_->setObjectName("namedGroupsTable");
  table_->setAccessibleName(tr("Named material and boundary groups table"));
  table_->setHorizontalHeaderLabels({tr("Name"), tr("Kind"), tr("Targets")});
  table_->setAlternatingRowColors(true);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->verticalHeader()->setVisible(false);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  layout->addWidget(table_, 1);

  connect(kindCombo_, &QComboBox::currentIndexChanged, this, [this]() {
    updateButtons();
  });
  connect(nameEdit_, &QLineEdit::textChanged, this, [this]() {
    statusLabel_->clear();
    updateButtons();
  });
  connect(addButton_, &QPushButton::clicked, this, &NamedGroupsPanel::addOrUpdateGroup);
  connect(removeButton_, &QPushButton::clicked, this, &NamedGroupsPanel::removeSelectedGroup);
  connect(clearButton_, &QPushButton::clicked, this, &NamedGroupsPanel::clearGroups);
  connect(table_, &QTableWidget::itemSelectionChanged, this, [this]() {
    updateButtons();
  });
  connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
    if (row >= 0 && static_cast<std::size_t>(row) < groups_.size())
    {
      emit groupTargetsActivated(groups_[static_cast<std::size_t>(row)].targetGeometryIds);
    }
  });

  updateButtons();
}

void NamedGroupsPanel::setSelectedGeometryTarget(
  std::optional<domain::MeshNamedGroupKind> kind,
  const std::string& geometryId,
  const QString& label)
{
  if (kind && domain::isValidMeshNamedGroupTargetId(geometryId))
  {
    selectedTargetKind_ = kind;
    selectedGeometryId_ = geometryId;
    selectedTargetLabel_ = label.isEmpty()
      ? QString::fromStdString(geometryId)
      : label;
    targetLabel_->setText(
      tr("Target: %1 (%2)")
        .arg(selectedTargetLabel_, kindDisplayText(*kind)));
    kindCombo_->setCurrentIndex(
      *kind == domain::MeshNamedGroupKind::Boundary ? 1 : 0);
  }
  else
  {
    selectedTargetKind_.reset();
    selectedGeometryId_.clear();
    selectedTargetLabel_.clear();
    targetLabel_->setText(
      tr("Target: select a Solid or Face in the Model tree or 3D view"));
  }
  statusLabel_->clear();
  updateButtons();
}

void NamedGroupsPanel::applyNamedGroups(
  const std::vector<domain::MeshNamedGroup>& groups)
{
  if (domain::isValidMeshNamedGroupList(groups))
  {
    groups_ = domain::canonicalizeMeshNamedGroups(groups);
  }
  else
  {
    groups_.clear();
  }
  refreshTable();
  updateButtons();
}

std::vector<domain::MeshNamedGroup> NamedGroupsPanel::namedGroups() const
{
  return domain::canonicalizeMeshNamedGroups(groups_);
}

void NamedGroupsPanel::setBusy(bool busy)
{
  busy_ = busy;
  kindCombo_->setEnabled(!busy_);
  nameEdit_->setEnabled(!busy_);
  table_->setEnabled(!busy_);
  updateButtons();
}

void NamedGroupsPanel::addOrUpdateGroup()
{
  const auto kind = static_cast<domain::MeshNamedGroupKind>(
    kindCombo_->currentData().toInt());
  const std::string name = nameEdit_->text().trimmed().toStdString();

  if (!domain::isValidMeshNamedGroupName(name))
  {
    statusLabel_->setText(tr("Invalid group name."));
    return;
  }
  if (!selectedTargetKind_ || *selectedTargetKind_ != kind
    || !domain::isValidMeshNamedGroupTargetId(selectedGeometryId_))
  {
    statusLabel_->setText(
      tr("Select a matching Solid (Material) or Face (Boundary) target."));
    return;
  }

  const auto existing = std::find_if(groups_.begin(), groups_.end(),
    [&](const domain::MeshNamedGroup& g) {
      return g.kind == kind && g.name == name;
    });
  if (existing != groups_.end())
  {
    if (std::find(existing->targetGeometryIds.begin(),
          existing->targetGeometryIds.end(), selectedGeometryId_)
        == existing->targetGeometryIds.end())
    {
      if (existing->targetGeometryIds.size()
          >= domain::MaximumMeshNamedGroupTargetsPerGroup)
      {
        statusLabel_->setText(tr("Maximum targets per group reached."));
        return;
      }
      existing->targetGeometryIds.push_back(selectedGeometryId_);
    }
  }
  else
  {
    if (groups_.size() >= domain::MaximumMeshNamedGroups)
    {
      statusLabel_->setText(tr("Maximum number of named groups reached."));
      return;
    }
    groups_.push_back(domain::MeshNamedGroup{
      name,
      kind,
      {selectedGeometryId_},
    });
  }

  groups_ = domain::canonicalizeMeshNamedGroups(std::move(groups_));
  refreshTable();
  updateButtons();
  emit groupsChanged();
}

void NamedGroupsPanel::removeSelectedGroup()
{
  const int row = table_->currentRow();
  if (row < 0 || static_cast<std::size_t>(row) >= groups_.size())
  {
    return;
  }
  groups_.erase(groups_.begin() + row);
  refreshTable();
  updateButtons();
  emit groupsChanged();
}

void NamedGroupsPanel::clearGroups()
{
  if (groups_.empty())
  {
    return;
  }
  groups_.clear();
  refreshTable();
  updateButtons();
  emit groupsChanged();
}

void NamedGroupsPanel::refreshTable()
{
  table_->clearContents();
  table_->setRowCount(static_cast<int>(groups_.size()));
  for (std::size_t idx = 0; idx < groups_.size(); ++idx)
  {
    const auto& group = groups_[idx];
    const int row = static_cast<int>(idx);
    table_->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(group.name)));
    table_->setItem(row, 1, new QTableWidgetItem(kindDisplayText(group.kind)));

    QStringList ids;
    for (const auto& id : group.targetGeometryIds)
    {
      ids.append(QString::fromStdString(id));
    }
    const QString summary = tr("%1 (%2)")
      .arg(static_cast<qulonglong>(group.targetGeometryIds.size()))
      .arg(ids.join(", "));
    table_->setItem(row, 2, new QTableWidgetItem(summary));
  }
}

void NamedGroupsPanel::updateButtons()
{
  const auto kind = static_cast<domain::MeshNamedGroupKind>(
    kindCombo_->currentData().toInt());
  const bool validName = domain::isValidMeshNamedGroupName(
    nameEdit_->text().trimmed().toStdString());
  const bool validTarget = selectedTargetKind_.has_value()
    && *selectedTargetKind_ == kind
    && domain::isValidMeshNamedGroupTargetId(selectedGeometryId_);
  addButton_->setEnabled(!busy_ && validName && validTarget);

  const int row = table_->currentRow();
  const bool hasSelection = row >= 0 && static_cast<std::size_t>(row) < groups_.size();
  removeButton_->setEnabled(!busy_ && hasSelection);
  clearButton_->setEnabled(!busy_ && !groups_.empty());
}
}
