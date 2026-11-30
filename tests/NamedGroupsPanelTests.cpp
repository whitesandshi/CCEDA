#include "ui/NamedGroupsPanel.h"

#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>

#include <cassert>

using namespace cceda::domain;
using namespace cceda::ui;

int main(int argc, char** argv)
{
  QApplication app(argc, argv);
  NamedGroupsPanel panel;

  auto* kindCombo = panel.findChild<QComboBox*>("namedGroupKindCombo");
  auto* nameEdit = panel.findChild<QLineEdit*>("namedGroupNameEdit");
  auto* addButton = panel.findChild<QPushButton*>("addNamedGroupButton");
  auto* removeButton = panel.findChild<QPushButton*>("removeNamedGroupButton");
  auto* clearButton = panel.findChild<QPushButton*>("clearNamedGroupsButton");
  auto* table = panel.findChild<QTableWidget*>("namedGroupsTable");
  assert(kindCombo && nameEdit && addButton && removeButton && clearButton && table);

  assert(!addButton->isEnabled());
  assert(!removeButton->isEnabled());
  assert(!clearButton->isEnabled());

  int changedCount = 0;
  QObject::connect(&panel, &NamedGroupsPanel::groupsChanged, [&]() {
    ++changedCount;
  });

  // Select Solid and create a Material group.
  panel.setSelectedGeometryTarget(MeshNamedGroupKind::Material, "solid-1", "Die_1");
  nameEdit->setText("Copper_Die");
  assert(addButton->isEnabled());
  addButton->click();
  assert(changedCount == 1);
  assert(table->rowCount() == 1);

  // Add a second Solid to the same Material group.
  panel.setSelectedGeometryTarget(MeshNamedGroupKind::Material, "solid-2", "Die_2");
  addButton->click();
  assert(changedCount == 2);
  assert(table->rowCount() == 1);
  const auto groupsAfterAdd = panel.namedGroups();
  assert(groupsAfterAdd.size() == 1);
  assert(groupsAfterAdd[0].targetGeometryIds
    == (std::vector<std::string>{"solid-1", "solid-2"}));

  // Select Face and create a Boundary group.
  panel.setSelectedGeometryTarget(MeshNamedGroupKind::Boundary, "face-5", "Top_Face");
  nameEdit->setText("Heater_Top");
  assert(addButton->isEnabled());
  addButton->click();
  assert(changedCount == 3);
  assert(table->rowCount() == 2);

  // Double-click activation emits target IDs.
  std::vector<std::string> activatedTargets;
  QObject::connect(&panel, &NamedGroupsPanel::groupTargetsActivated,
    [&](const std::vector<std::string>& ids) {
      activatedTargets = ids;
    });
  emit table->cellDoubleClicked(1, 0);
  assert(activatedTargets == (std::vector<std::string>{"face-5"}));

  // Remove selected row.
  table->selectRow(0);
  assert(removeButton->isEnabled());
  removeButton->click();
  assert(changedCount == 4);
  assert(panel.namedGroups().size() == 1);

  // Clear remaining groups.
  clearButton->click();
  assert(changedCount == 5);
  assert(panel.namedGroups().empty());

  return 0;
}
