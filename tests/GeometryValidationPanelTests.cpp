#include "geometry/IGeometryValidationService.h"
#include "ui/GeometryValidationPanel.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QPushButton>
#include <QSemaphore>
#include <QTableView>
#include <QThread>

#include <atomic>
#include <iostream>

namespace
{
using namespace cceda::domain;

class ValidationService final : public cceda::geometry::IGeometryValidationService
{
public:
  SolidBrepCheckResult checkSolidBrep(GeometryRevision, const std::string&) const override
  {
    return {};
  }

  GeometryValidationReport checkDocumentBrep(GeometryRevision revision) const override
  {
    if (++calls == 1)
    {
      firstStarted.release();
      firstMayFinish.acquire();
      return {revision, GeometryValidationReportStatus::Completed,
              {{revision, "old-solid", SolidBrepCheckStatus::Valid}}};
    }
    if (revision == 8)
    {
      return {7, GeometryValidationReportStatus::Completed,
              {{7, "stale-solid", SolidBrepCheckStatus::Valid}}};
    }
    return {revision, GeometryValidationReportStatus::Completed,
            {{revision, "current-solid", SolidBrepCheckStatus::Invalid,
              GeometryIssue{"issue", "GEO_INVALID_BREP", GeometryIssueCategory::Validity,
                GeometryIssueSeverity::Error, "geometry.validation.invalidBrep",
                GeometryIssueRepairability::None, "current-solid"}},
             {revision, "unavailable-solid", SolidBrepCheckStatus::CheckUnavailable}},
            {GeometryIssue{"issue", "GEO_INVALID_BREP", GeometryIssueCategory::Validity,
               GeometryIssueSeverity::Error, "geometry.validation.invalidBrep",
               GeometryIssueRepairability::None, "current-solid"},
             GeometryIssue{"issue-shell", "GEO_OPEN_SHELL", GeometryIssueCategory::Topology,
               GeometryIssueSeverity::Error, "geometry.validation.openShell",
               GeometryIssueRepairability::NeedsConfirmation, "open-shell-1", 4.0},
             GeometryIssue{"issue-overlap", "GEO_SOLID_OVERLAP", GeometryIssueCategory::Intersection,
               GeometryIssueSeverity::Error, "geometry.validation.solidOverlap",
               GeometryIssueRepairability::NeedsConfirmation, "solid-a", 12.5,
               {"solid-a", "solid-b"}},
             GeometryIssue{"issue-tol", "GEO_EXCESSIVE_TOLERANCE", GeometryIssueCategory::Tolerance,
               GeometryIssueSeverity::Warning, "geometry.validation.excessiveTolerance",
               GeometryIssueRepairability::SafeAutomatic, "edge-1", 0.5}}};
  }

  mutable std::atomic<int> calls{0};
  mutable QSemaphore firstStarted;
  mutable QSemaphore firstMayFinish;
};

template<class Predicate>
bool waitFor(Predicate ready)
{
  QElapsedTimer timer;
  timer.start();
  while (!ready() && timer.elapsed() < 5000)
  {
    QApplication::processEvents();
    QThread::msleep(1);
  }
  return ready();
}
}

int main(int argc, char* argv[])
{
  QApplication app(argc, argv);
  auto service = std::make_shared<ValidationService>();
  cceda::ui::GeometryValidationPanel panel(service);
  auto* status = panel.findChild<QLabel*>("geometryValidationStatus");
  auto* table = panel.findChild<QTableView*>("geometryValidationTable");
  auto* issuesTable = panel.findChild<QTableView*>("geometryIssuesTable");
  if (!status || !table || !issuesTable || table->model()->rowCount() != 0)
  {
    std::cerr << "The panel must start with an empty report\n";
    return 1;
  }

  bool showedOldReport = false;
  QObject::connect(table->model(), &QAbstractItemModel::modelReset, &panel, [&] {
    showedOldReport |= table->model()->index(0, 0).data().toString() == "old-solid";
  });
  panel.checkGeometry(7);
  const bool firstStarted = service->firstStarted.tryAcquire(1, 5000);
  panel.checkGeometry(7);
  service->firstMayFinish.release();
  if (!firstStarted || !waitFor([&] { return table->model()->rowCount() == 2; }) ||
      showedOldReport || service->calls != 2 ||
      table->model()->index(0, 0).data().toString() != "current-solid" ||
      table->model()->index(0, 2).data().toString() != "GEO_INVALID_BREP" ||
      table->model()->index(1, 1).data().toString() != "Check unavailable")
  {
    std::cerr << "Only the latest project activation may publish its Solid outcomes\n";
    return 1;
  }

  bool located = false;
  QObject::connect(&panel, &cceda::ui::GeometryValidationPanel::solidActivated, &panel,
                   [&](GeometryRevision revision, const std::string& id) {
                     located = revision == 7 && id == "current-solid";
                   });
  table->activated(table->model()->index(0, 0));
  if (!located)
  {
    std::cerr << "Activating a row must identify the Solid and its report revision\n";
    return 1;
  }

  std::string activatedTarget;
  QObject::connect(&panel, &cceda::ui::GeometryValidationPanel::solidActivated, &panel,
                   [&](GeometryRevision revision, const std::string& id) {
                     if (revision == 7) { activatedTarget = id; }
                   });
  if (issuesTable->model()->rowCount() != 4 ||
      issuesTable->model()->index(1, 0).data().toString() != "GEO_OPEN_SHELL" ||
      issuesTable->model()->index(2, 0).data().toString() != "GEO_SOLID_OVERLAP" ||
      issuesTable->model()->index(2, 2).data().toString() != "solid-a, solid-b")
  {
    std::cerr << "Diagnostic issues table must expose all report issues\n";
    return 1;
  }
  auto* autoHealBtn = panel.findChild<QPushButton*>("autoHealSafeButton");
  auto* repairBtn = panel.findChild<QPushButton*>("repairIssueButton");
  auto* undoBtn = panel.findChild<QPushButton*>("undoRepairButton");
  auto* redoBtn = panel.findChild<QPushButton*>("redoRepairButton");
  if (!autoHealBtn || !repairBtn || !undoBtn || !redoBtn ||
      !autoHealBtn->isEnabled() || repairBtn->isEnabled() ||
      undoBtn->isEnabled() || redoBtn->isEnabled())
  {
    std::cerr << "Healing buttons must reflect SafeAutomatic availability and selection\n";
    return 1;
  }
  issuesTable->setCurrentIndex(issuesTable->model()->index(1, 0));
  if (!repairBtn->isEnabled())
  {
    std::cerr << "Selecting a repairable issue must enable Repair Issue\n";
    return 1;
  }
  bool autoHealEmitted = false;
  bool repairIssueEmitted = false;
  QObject::connect(&panel, &cceda::ui::GeometryValidationPanel::autoHealRequested, &panel,
    [&](GeometryRevision rev, const GeometryValidationReport&) {
      autoHealEmitted = rev == 7;
    });
  QObject::connect(&panel, &cceda::ui::GeometryValidationPanel::repairIssueRequested, &panel,
    [&](GeometryRevision rev, const GeometryIssue& issue) {
      repairIssueEmitted = rev == 7 && issue.code == "GEO_OPEN_SHELL";
    });
  autoHealBtn->click();
  repairBtn->click();
  panel.setUndoRedoState(true, false);
  if (!autoHealEmitted || !repairIssueEmitted || !undoBtn->isEnabled() || redoBtn->isEnabled())
  {
    std::cerr << "Healing actions and undo/redo states must propagate from the panel\n";
    return 1;
  }
  issuesTable->activated(issuesTable->model()->index(1, 0));
  if (activatedTarget != "open-shell-1")
  {
    std::cerr << "Activating a diagnostic issue must locate its target geometry ID\n";
    return 1;
  }

  panel.checkGeometry(8);
  if (table->model()->rowCount() != 0 ||
      !waitFor([&] { return status->text().contains("changed"); }) ||
      table->model()->rowCount() != 0)
  {
    std::cerr << "A mismatched result must leave the old report cleared\n";
    return 1;
  }
  panel.checkGeometry(0);
  return status->text() == "No geometry loaded" && table->model()->rowCount() == 0
    ? 0 : 1;
}
