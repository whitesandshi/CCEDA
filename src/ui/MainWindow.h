#pragma once

#include "application/MeshExportJobController.h"
#include "application/MeshingJobController.h"
#include "domain/GeometryDocument.h"
#include "domain/MeshTaskHistory.h"
#include "geometry/IGeometryHealingService.h"
#include "geometry/IGeometrySnapshotService.h"
#include "persistence/ProjectPackage.h"
#include "visualization/IViewportController.h"

#include <QFutureWatcher>
#include <QMainWindow>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QAction;
class QCloseEvent;
class QDockWidget;
class QPlainTextEdit;
class QProgressDialog;
class QTableWidget;
class QTabWidget;
class QTemporaryDir;
class QTreeView;

namespace cceda::geometry
{
class IGeometryQueryService;
class IGeometryService;
class IGeometryValidationService;
}

namespace cceda::ui
{
class OccViewportWidget;
class GeometryTreeModel;
class GeometryValidationPanel;
class MeshingTaskPanel;
class NamedGroupsPanel;
class QualityInspectionPanel;

class MainWindow final : public QMainWindow
{
  Q_OBJECT

public:
  MainWindow(std::shared_ptr<geometry::IGeometryService> geometryService,
             std::shared_ptr<geometry::IProjectGeometryStorage> geometryStorage,
             std::shared_ptr<geometry::IGeometrySnapshotService> snapshotService,
             std::shared_ptr<const geometry::IGeometryValidationService> validationService,
             std::shared_ptr<const geometry::IGeometryQueryService> queryService,
             std::shared_ptr<visualization::IViewportController> viewportController,
             application::MeshingRuntimeConfiguration meshingConfiguration,
             std::shared_ptr<application::IMeshExporter> meshExporter,
             std::shared_ptr<application::IStagedFilePublisher> filePublisher,
             std::shared_ptr<geometry::IGeometryHealingService> healingService = {},
             QWidget* parent = nullptr);
  ~MainWindow() override;

  void openStepPath(const QString& path);
  void openProjectPath(const QString& path);

protected:
  void closeEvent(QCloseEvent* event) override;

private:
  void createActions();
  void createDocks(std::shared_ptr<const geometry::IGeometryValidationService> validationService);
  void openStepDialog();
  void startStepImport(const QString& path);
  void openProjectDialog();
  void confirmProjectReplacement(std::function<void()> continuation);
  void startProjectOpen(const QString& path);
  bool startProjectSave(bool saveAs);
  void projectOpened();
  void projectSaved();
  void beginProjectOperation(const QString& path, const QString& label);
  void endProjectOperation();
  [[nodiscard]] bool projectCommandsAvailable() const;
  void updateProjectActions();
  void setProjectDirty(bool dirty);
  struct DisplayTimings
  {
    std::optional<double> modelTreePopulateMs;
    std::optional<double> viewportDisplayMs;
    std::optional<double> totalMs;
  };

  void displayProjectGeometry(DisplayTimings* timings = nullptr);
  void logStepImportTimings(const persistence::ProjectImportResult& imported,
                            const DisplayTimings& displayTimings,
                            double totalMs);
  void displayAcceptedQuality(std::shared_ptr<const application::AcceptedMeshQuality> quality);
  void exportCurrentMeshDialog();
  void meshExportFinished(const application::MeshExportResult& result);
  void updateMeshExportAction();
  void importFinished();
  void populateModel(const domain::GeometryDocument& document);
  void startMeshing(std::vector<std::string> excludedSolidIds = {});
  void startMeshOptimization();
  void snapshotFinished();
  void cancelMeshing();
  void meshingSucceeded(const application::ExperimentalMeshingJobResult& result);
  void optimizationCompleted(const application::MeshOptimizationJobResult& result);
  void prepareCurrentMeshPresentation();
  void meshPresentationFinished();
  void locateMeshElement(
    domain::MeshRevision meshRevision,
    domain::MeshElementId elementId);
  void setIssueElementsOnly(
    domain::MeshRevision meshRevision, bool enabled);
  void meshingFailed(const application::MeshingJobFailure& failure);
  void meshingCancelled(const application::MeshingJobCancellation& cancellation);
  void recordMeshTaskSummary(domain::MeshJobSummary summary);
  void updateSettingsMismatchMarkers();
  [[nodiscard]] persistence::StoredMeshSettings currentPanelMeshSettings() const;
  void finishMeshingTask();
  [[nodiscard]] bool hasMeshableGeometry() const;
  void showEntity(int entityIndex);
  void locateSolid(domain::GeometryRevision revision, const std::string& targetId);
  void selectTreeGeometryId(const QString& geometryId);
  void autoHealSafeIssues(
    domain::GeometryRevision revision,
    const domain::GeometryValidationReport& report);
  void repairSelectedIssue(
    domain::GeometryRevision revision,
    const domain::GeometryIssue& issue);
  void runHealingPlan(const domain::HealingPlan& plan, bool confirmed);
  void undoGeometryRepair();
  void redoGeometryRepair();
  void healingCommitFinished();
  void healingUndoRedoFinished();
  void applyGeometryHealingOutcome(
    domain::HealingOperationStatus status,
    const std::optional<domain::HealingOperation>& operation,
    std::optional<domain::GeometryDocument> newDocument,
    const std::string& detail,
    const QString& actionLabel);
  void updateHealingActions();
  void appendLog(const QString& message);

  std::shared_ptr<geometry::IGeometryService> geometryService_;
  std::shared_ptr<geometry::IProjectGeometryStorage> geometryStorage_;
  std::shared_ptr<geometry::IGeometrySnapshotService> snapshotService_;
  std::shared_ptr<geometry::IGeometryHealingService> healingService_;
  std::shared_ptr<const geometry::IGeometryQueryService> queryService_;
  std::shared_ptr<visualization::IViewportController> viewportController_;
  application::MeshingRuntimeConfiguration meshingConfiguration_;
  domain::ProjectState projectState_;
  domain::GeometryDocument document_;
  std::unique_ptr<application::MeshingJobController> meshingController_;
  std::unique_ptr<application::MeshExportJobController> meshExportController_;
  std::unique_ptr<QTemporaryDir> snapshotDirectory_;

  OccViewportWidget* viewport_ = nullptr;
  QDockWidget* modelDock_ = nullptr;
  QDockWidget* propertiesDock_ = nullptr;
  QDockWidget* outputDock_ = nullptr;
  QTreeView* modelTree_ = nullptr;
  GeometryTreeModel* model_ = nullptr;
  QTableWidget* properties_ = nullptr;
  MeshingTaskPanel* meshingPanel_ = nullptr;
  NamedGroupsPanel* namedGroupsPanel_ = nullptr;
  QualityInspectionPanel* qualityPanel_ = nullptr;
  QTabWidget* outputTabs_ = nullptr;
  GeometryValidationPanel* geometryValidationPanel_ = nullptr;
  QPlainTextEdit* log_ = nullptr;
  QProgressDialog* importProgress_ = nullptr;
  QAction* generateMeshAction_ = nullptr;
  QAction* optimizeMeshAction_ = nullptr;
  QAction* cancelMeshAction_ = nullptr;
  QAction* meshSurfaceAction_ = nullptr;
  QAction* geometryShadedAction_ = nullptr;
  QAction* geometryWireframeAction_ = nullptr;
  QAction* geometryTransparentAction_ = nullptr;
  QAction* exportMeshAction_ = nullptr;
  QAction* importStepAction_ = nullptr;
  QAction* openProjectAction_ = nullptr;
  QAction* saveProjectAction_ = nullptr;
  QAction* saveProjectAsAction_ = nullptr;
  QAction* undoRepairAction_ = nullptr;
  QAction* redoRepairAction_ = nullptr;
  QFutureWatcher<persistence::ProjectImportResult> importWatcher_;
  QFutureWatcher<persistence::ProjectOpenResult> projectOpenWatcher_;
  QFutureWatcher<QString> projectSaveWatcher_;
  QFutureWatcher<geometry::GeometrySnapshotResult> snapshotWatcher_;
  QFutureWatcher<visualization::PreparedMeshPresentationPtr> meshPresentationWatcher_;
  QFutureWatcher<geometry::HealingCommitResult> healingCommitWatcher_;
  QFutureWatcher<geometry::HealingUndoRedoResult> healingUndoRedoWatcher_;
  QProgressDialog* meshExportProgress_ = nullptr;
  QProgressDialog* projectProgress_ = nullptr;
  persistence::ProjectIdentity projectIdentity_;
  persistence::ProjectSource projectSource_;
  QString projectPath_;
  QString pendingProjectPath_;
  std::function<void()> afterProjectSave_;
  QString pendingMeshExportPath_;
  QString pendingMeshJobId_;
  QString pendingMeshStartedAtUtc_;
  std::string pendingMeshSettingsDigest_;
  domain::MeshJobKind pendingMeshJobKind_ = domain::MeshJobKind::Generate;
  std::optional<persistence::StoredMeshSettings> pendingMeshSettings_;
  std::optional<persistence::StoredMeshSettings> committedMeshSettings_;
  std::optional<std::vector<domain::MeshConstraint>> pendingMeshConstraints_;
  std::optional<std::vector<domain::MeshConstraint>> committedMeshConstraints_;
  domain::MeshTaskHistory meshTaskHistory_;
  std::vector<std::string> pendingExcludedSolidIds_;
  QString lastMeshingStage_;
  std::shared_ptr<const application::AcceptedMeshQuality> acceptedQuality_;
  std::vector<domain::MeshElementId> meshIssueElementIds_;
  bool meshingActive_ = false;
  bool meshPresentationPending_ = false;
  bool healingActive_ = false;
  bool projectDirty_ = false;
  bool closeConfirmed_ = false;
  bool snapshotCancellationRequested_ = false;
  std::optional<std::chrono::steady_clock::time_point> stepImportStartedAt_;
};
}
