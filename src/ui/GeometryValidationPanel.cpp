#include "ui/GeometryValidationPanel.h"

#include "geometry/IGeometryValidationService.h"

#include <QAbstractTableModel>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableView>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <utility>

namespace cceda::ui
{
class GeometryValidationPanel::ReportModel final : public QAbstractTableModel
{
public:
  using QAbstractTableModel::QAbstractTableModel;

  void setReport(domain::GeometryValidationReport report)
  {
    beginResetModel();
    report_ = std::move(report);
    endResetModel();
  }

  const domain::SolidBrepCheckResult& check(int row) const
  {
    return report_.solidChecks[static_cast<std::size_t>(row)];
  }

  int rowCount(const QModelIndex& parent) const override
  {
    return parent.isValid() ? 0 : static_cast<int>(report_.solidChecks.size());
  }

  int columnCount(const QModelIndex& parent) const override
  {
    return parent.isValid() ? 0 : 3;
  }

  QVariant headerData(int section, Qt::Orientation orientation, int role) const override
  {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
      return {};
    }
    switch (section)
    {
    case 0: return GeometryValidationPanel::tr("Solid ID");
    case 1: return GeometryValidationPanel::tr("B-Rep status");
    case 2: return GeometryValidationPanel::tr("Issue code");
    default: return {};
    }
  }

  QVariant data(const QModelIndex& index, int role) const override
  {
    if (!index.isValid() || (role != Qt::DisplayRole && role != Qt::ToolTipRole))
    {
      return {};
    }
    const auto& result = check(index.row());
    if (index.column() == 0)
    {
      return QString::fromStdString(result.targetId);
    }
    if (index.column() == 2)
    {
      return result.issue ? QString::fromStdString(result.issue->code) : QString{};
    }
    using Status = domain::SolidBrepCheckStatus;
    switch (result.status)
    {
    case Status::Valid: return GeometryValidationPanel::tr("Valid");
    case Status::Invalid: return GeometryValidationPanel::tr("Invalid B-Rep");
    case Status::TargetNotFound: return GeometryValidationPanel::tr("Solid shape missing");
    case Status::UnsupportedTarget: return GeometryValidationPanel::tr("Unsupported shape");
    default: return GeometryValidationPanel::tr("Check unavailable");
    }
  }

private:
  domain::GeometryValidationReport report_;
};

class GeometryValidationPanel::IssueModel final : public QAbstractTableModel
{
public:
  using QAbstractTableModel::QAbstractTableModel;

  void setIssues(std::vector<domain::GeometryIssue> issues)
  {
    beginResetModel();
    issues_ = std::move(issues);
    endResetModel();
  }

  const domain::GeometryIssue& issue(int row) const
  {
    return issues_[static_cast<std::size_t>(row)];
  }

  int rowCount(const QModelIndex& parent) const override
  {
    return parent.isValid() ? 0 : static_cast<int>(issues_.size());
  }

  int columnCount(const QModelIndex& parent) const override
  {
    return parent.isValid() ? 0 : 4;
  }

  QVariant headerData(int section, Qt::Orientation orientation, int role) const override
  {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
      return {};
    }
    switch (section)
    {
    case 0: return GeometryValidationPanel::tr("Code");
    case 1: return GeometryValidationPanel::tr("Severity");
    case 2: return GeometryValidationPanel::tr("Target ID");
    case 3: return GeometryValidationPanel::tr("Measured value");
    default: return {};
    }
  }

  QVariant data(const QModelIndex& index, int role) const override
  {
    if (!index.isValid() || (role != Qt::DisplayRole && role != Qt::ToolTipRole))
    {
      return {};
    }
    const auto& entry = issue(index.row());
    switch (index.column())
    {
    case 0: return QString::fromStdString(entry.code);
    case 1:
      switch (entry.severity)
      {
      case domain::GeometryIssueSeverity::Info: return GeometryValidationPanel::tr("Info");
      case domain::GeometryIssueSeverity::Warning: return GeometryValidationPanel::tr("Warning");
      case domain::GeometryIssueSeverity::Error: return GeometryValidationPanel::tr("Error");
      case domain::GeometryIssueSeverity::Fatal: return GeometryValidationPanel::tr("Fatal");
      default: return {};
      }
    case 2:
      if (entry.targetIds.size() > 1)
      {
        QStringList joined;
        joined.reserve(static_cast<qsizetype>(entry.targetIds.size()));
        for (const auto& id : entry.targetIds)
        {
          joined.append(QString::fromStdString(id));
        }
        return joined.join(", ");
      }
      return entry.targetId.empty()
        ? GeometryValidationPanel::tr("Document")
        : QString::fromStdString(entry.targetId);
    case 3: return entry.measuredValue
      ? QVariant(QString::number(*entry.measuredValue, 'g', 8))
      : QVariant(QString{});
    default: return {};
    }
  }

private:
  std::vector<domain::GeometryIssue> issues_;
};

GeometryValidationPanel::GeometryValidationPanel(
  std::shared_ptr<const geometry::IGeometryValidationService> service, QWidget* parent)
  : QWidget(parent), service_(std::move(service))
{
  auto* layout = new QVBoxLayout(this);
  auto* headerLayout = new QHBoxLayout();
  status_ = new QLabel(tr("No geometry loaded"), this);
  status_->setObjectName("geometryValidationStatus");
  status_->setWordWrap(true);
  headerLayout->addWidget(status_, 1);

  autoHealButton_ = new QPushButton(tr("Auto-Heal Safe"), this);
  autoHealButton_->setObjectName("autoHealSafeButton");
  autoHealButton_->setEnabled(false);
  repairSelectedButton_ = new QPushButton(tr("Repair Issue..."), this);
  repairSelectedButton_->setObjectName("repairIssueButton");
  repairSelectedButton_->setEnabled(false);
  undoRepairButton_ = new QPushButton(tr("Undo Repair"), this);
  undoRepairButton_->setObjectName("undoRepairButton");
  undoRepairButton_->setEnabled(false);
  redoRepairButton_ = new QPushButton(tr("Redo Repair"), this);
  redoRepairButton_->setObjectName("redoRepairButton");
  redoRepairButton_->setEnabled(false);
  headerLayout->addWidget(autoHealButton_);
  headerLayout->addWidget(repairSelectedButton_);
  headerLayout->addWidget(undoRepairButton_);
  headerLayout->addWidget(redoRepairButton_);
  layout->addLayout(headerLayout);

  solidTable_ = new QTableView(this);
  solidTable_->setObjectName("geometryValidationTable");
  solidTable_->setAccessibleName(tr("Solid B-Rep results"));
  solidTable_->setAccessibleDescription(tr("Activate a row to locate the Solid in the model."));
  model_ = new ReportModel(solidTable_);
  solidTable_->setModel(model_);
  solidTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  solidTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  solidTable_->setAlternatingRowColors(true);
  solidTable_->verticalHeader()->hide();
  solidTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  solidTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  solidTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  layout->addWidget(solidTable_);

  issuesTable_ = new QTableView(this);
  issuesTable_->setObjectName("geometryIssuesTable");
  issuesTable_->setAccessibleName(tr("Geometry diagnostic issues"));
  issuesTable_->setAccessibleDescription(tr("Activate a row to locate the target in the model."));
  issueModel_ = new IssueModel(issuesTable_);
  issuesTable_->setModel(issueModel_);
  issuesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  issuesTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  issuesTable_->setAlternatingRowColors(true);
  issuesTable_->verticalHeader()->hide();
  issuesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
  issuesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
  issuesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
  issuesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
  issuesTable_->setColumnWidth(0, 190);
  issuesTable_->setColumnWidth(1, 90);
  issuesTable_->setColumnWidth(3, 110);
  issuesTable_->setVisible(false);
  layout->addWidget(issuesTable_);

  connect(solidTable_, &QTableView::activated, this, [this](const QModelIndex& index) {
    const auto& check = model_->check(index.row());
    if (check.revision == revision_)
    {
      emit solidActivated(check.revision, check.targetId);
    }
  });
  connect(issuesTable_, &QTableView::activated, this, [this](const QModelIndex& index) {
    const auto& entry = issueModel_->issue(index.row());
    if (!entry.targetId.empty() && revision_ != 0)
    {
      emit solidActivated(revision_, entry.targetId);
    }
  });
  connect(solidTable_->selectionModel(), &QItemSelectionModel::currentRowChanged,
          this, [this](const QModelIndex& current) {
            if (current.isValid() && issuesTable_ && issuesTable_->selectionModel())
            {
              const QSignalBlocker blocker(issuesTable_->selectionModel());
              issuesTable_->clearSelection();
              issuesTable_->setCurrentIndex({});
            }
            updateRepairButtons();
          });
  connect(issuesTable_->selectionModel(), &QItemSelectionModel::currentRowChanged,
          this, [this](const QModelIndex& current) {
            if (current.isValid() && solidTable_ && solidTable_->selectionModel())
            {
              const QSignalBlocker blocker(solidTable_->selectionModel());
              solidTable_->clearSelection();
              solidTable_->setCurrentIndex({});
            }
            updateRepairButtons();
          });
  connect(autoHealButton_, &QPushButton::clicked, this, [this] {
    if (revision_ != 0 && latestReport_.revision == revision_
        && latestReport_.status == domain::GeometryValidationReportStatus::Completed)
    {
      emit autoHealRequested(revision_, latestReport_);
    }
  });
  connect(repairSelectedButton_, &QPushButton::clicked, this, [this] {
    if (const auto issue = selectedIssue(); revision_ != 0 && issue.has_value())
    {
      emit repairIssueRequested(revision_, *issue);
    }
  });
  connect(undoRepairButton_, &QPushButton::clicked, this, [this] { emit undoRepairRequested(); });
  connect(redoRepairButton_, &QPushButton::clicked, this, [this] { emit redoRepairRequested(); });
  connect(&watcher_, &QFutureWatcher<domain::GeometryValidationReport>::finished,
          this, &GeometryValidationPanel::checkFinished);
}

void GeometryValidationPanel::setUndoRedoState(bool canUndo, bool canRedo)
{
  canUndo_ = canUndo;
  canRedo_ = canRedo;
  updateRepairButtons();
}

void GeometryValidationPanel::setHealingBusy(bool busy)
{
  healingBusy_ = busy;
  updateRepairButtons();
}

std::optional<domain::GeometryValidationReport> GeometryValidationPanel::latestReport() const
{
  if (revision_ != 0 && latestReport_.revision == revision_
      && latestReport_.status == domain::GeometryValidationReportStatus::Completed)
  {
    return latestReport_;
  }
  return std::nullopt;
}

std::optional<domain::GeometryIssue> GeometryValidationPanel::selectedIssue() const
{
  if (issuesTable_ && issuesTable_->currentIndex().isValid())
  {
    const int row = issuesTable_->currentIndex().row();
    if (row >= 0 && row < issueModel_->rowCount({}))
    {
      return issueModel_->issue(row);
    }
  }
  if (solidTable_ && solidTable_->currentIndex().isValid())
  {
    const int row = solidTable_->currentIndex().row();
    if (row >= 0 && row < model_->rowCount({}))
    {
      return model_->check(row).issue;
    }
  }
  return std::nullopt;
}

void GeometryValidationPanel::updateRepairButtons()
{
  const bool ready = !healingBusy_ && !checking_ && revision_ != 0
    && latestReport_.revision == revision_
    && latestReport_.status == domain::GeometryValidationReportStatus::Completed;
  const bool hasSafe = ready && std::any_of(
    latestReport_.issues.cbegin(), latestReport_.issues.cend(),
    [](const domain::GeometryIssue& issue) {
      return issue.repairability == domain::GeometryIssueRepairability::SafeAutomatic;
    });
  bool hasRepairableSelection = false;
  if (ready)
  {
    if (const auto issue = selectedIssue(); issue.has_value())
    {
      hasRepairableSelection =
        issue->repairability != domain::GeometryIssueRepairability::None;
    }
  }
  autoHealButton_->setEnabled(hasSafe);
  repairSelectedButton_->setEnabled(hasRepairableSelection);
  undoRepairButton_->setEnabled(!healingBusy_ && !checking_ && canUndo_);
  redoRepairButton_->setEnabled(!healingBusy_ && !checking_ && canRedo_);
}

void GeometryValidationPanel::checkGeometry(domain::GeometryRevision revision)
{
  revision_ = revision;
  latestReport_ = {};
  model_->setReport({});
  issueModel_->setIssues({});
  issuesTable_->setVisible(false);
  updateRepairButtons();
  if (revision_ == 0)
  {
    status_->setText(tr("No geometry loaded"));
  }
  else if (!service_)
  {
    status_->setText(tr("B-Rep validation is unavailable"));
  }
  else
  {
    status_->setText(tr("Checking Solid B-Reps for revision %1…").arg(revision_));
  }

  if (checking_)
  {
    // Project reopen can replace geometry with the same numeric revision.
    geometryReplaced_ = true;
    return;
  }
  startCheck();
}

void GeometryValidationPanel::startCheck()
{
  if (revision_ == 0 || !service_)
  {
    return;
  }
  checking_ = true;
  watcher_.setFuture(QtConcurrent::run([service = service_, revision = revision_] {
    try
    {
      return service->checkDocumentBrep(revision);
    }
    catch (...)
    {
      return domain::GeometryValidationReport{revision};
    }
  }));
}

void GeometryValidationPanel::checkFinished()
{
  auto report = watcher_.future().takeResult();
  checking_ = false;
  if (std::exchange(geometryReplaced_, false))
  {
    startCheck();
    return;
  }
  using ReportStatus = domain::GeometryValidationReportStatus;
  if (report.revision != revision_ || report.status == ReportStatus::RevisionMismatch)
  {
    status_->setText(tr("Geometry changed before the B-Rep check finished"));
    updateRepairButtons();
    return;
  }
  if (report.status != ReportStatus::Completed)
  {
    status_->setText(tr("B-Rep validation is unavailable for revision %1").arg(revision_));
    updateRepairButtons();
    return;
  }
  latestReport_ = report;
  emit validationReportUpdated(revision_, latestReport_);
  if (report.solidChecks.empty() && report.issues.empty())
  {
    status_->setText(tr("No indexed Solids in revision %1").arg(revision_));
    updateRepairButtons();
    return;
  }

  std::size_t valid = 0;
  std::size_t invalid = 0;
  for (const auto& check : report.solidChecks)
  {
    valid += check.status == domain::SolidBrepCheckStatus::Valid;
    invalid += check.status == domain::SolidBrepCheckStatus::Invalid;
  }
  const std::size_t issueCount = report.issues.size();
  issuesTable_->setVisible(issueCount > 0);
  issueModel_->setIssues(report.issues);
  if (report.solidChecks.empty())
  {
    status_->setText(tr("No indexed Solids in revision %1 · %2 diagnostic issue(s)")
      .arg(revision_).arg(issueCount));
  }
  else
  {
    status_->setText(tr("B-Rep revision %1 · %2 valid · %3 invalid · %4 without a result · %5 issue(s)")
      .arg(revision_).arg(valid).arg(invalid)
      .arg(report.solidChecks.size() - valid - invalid)
      .arg(issueCount));
  }
  model_->setReport(std::move(report));
  updateRepairButtons();
}
}
