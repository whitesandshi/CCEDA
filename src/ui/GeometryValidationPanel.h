#pragma once

#include "domain/GeometryValidation.h"

#include <QFutureWatcher>
#include <QWidget>

#include <memory>
#include <optional>

class QLabel;
class QPushButton;
class QTableView;

namespace cceda::geometry
{
class IGeometryValidationService;
}

namespace cceda::ui
{
class GeometryValidationPanel final : public QWidget
{
  Q_OBJECT

public:
  explicit GeometryValidationPanel(
    std::shared_ptr<const geometry::IGeometryValidationService> service,
    QWidget* parent = nullptr);

  void checkGeometry(domain::GeometryRevision revision);
  void setUndoRedoState(bool canUndo, bool canRedo);
  void setHealingBusy(bool busy);
  [[nodiscard]] std::optional<domain::GeometryValidationReport> latestReport() const;

signals:
  void solidActivated(cceda::domain::GeometryRevision revision, const std::string& targetId);
  void validationReportUpdated(
    cceda::domain::GeometryRevision revision,
    const cceda::domain::GeometryValidationReport& report);
  void autoHealRequested(
    cceda::domain::GeometryRevision revision,
    const cceda::domain::GeometryValidationReport& report);
  void repairIssueRequested(
    cceda::domain::GeometryRevision revision,
    const cceda::domain::GeometryIssue& issue);
  void undoRepairRequested();
  void redoRepairRequested();

private:
  class ReportModel;
  class IssueModel;
  void startCheck();
  void checkFinished();
  void updateRepairButtons();
  [[nodiscard]] std::optional<domain::GeometryIssue> selectedIssue() const;

  std::shared_ptr<const geometry::IGeometryValidationService> service_;
  QFutureWatcher<domain::GeometryValidationReport> watcher_;
  QLabel* status_ = nullptr;
  QPushButton* autoHealButton_ = nullptr;
  QPushButton* repairSelectedButton_ = nullptr;
  QPushButton* undoRepairButton_ = nullptr;
  QPushButton* redoRepairButton_ = nullptr;
  ReportModel* model_ = nullptr;
  IssueModel* issueModel_ = nullptr;
  QTableView* solidTable_ = nullptr;
  QTableView* issuesTable_ = nullptr;
  domain::GeometryValidationReport latestReport_;
  domain::GeometryRevision revision_ = 0;
  bool checking_ = false;
  bool geometryReplaced_ = false;
  bool healingBusy_ = false;
  bool canUndo_ = false;
  bool canRedo_ = false;
};
}
