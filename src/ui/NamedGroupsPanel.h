#pragma once

#include "domain/MeshNamedGroup.h"

#include <QWidget>

#include <optional>
#include <string>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace cceda::ui
{
class NamedGroupsPanel final : public QWidget
{
  Q_OBJECT

public:
  explicit NamedGroupsPanel(QWidget* parent = nullptr);

  void setSelectedGeometryTarget(
    std::optional<domain::MeshNamedGroupKind> kind,
    const std::string& geometryId,
    const QString& label);
  void applyNamedGroups(const std::vector<domain::MeshNamedGroup>& groups);
  [[nodiscard]] std::vector<domain::MeshNamedGroup> namedGroups() const;
  void setBusy(bool busy);

signals:
  void groupsChanged();
  void groupTargetsActivated(const std::vector<std::string>& targetGeometryIds);

private:
  void addOrUpdateGroup();
  void removeSelectedGroup();
  void clearGroups();
  void refreshTable();
  void updateButtons();

  QComboBox* kindCombo_ = nullptr;
  QLineEdit* nameEdit_ = nullptr;
  QLabel* targetLabel_ = nullptr;
  QLabel* statusLabel_ = nullptr;
  QPushButton* addButton_ = nullptr;
  QPushButton* removeButton_ = nullptr;
  QPushButton* clearButton_ = nullptr;
  QTableWidget* table_ = nullptr;

  std::optional<domain::MeshNamedGroupKind> selectedTargetKind_;
  std::string selectedGeometryId_;
  QString selectedTargetLabel_;
  std::vector<domain::MeshNamedGroup> groups_;
  bool busy_ = false;
};
}
