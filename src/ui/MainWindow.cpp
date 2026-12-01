#include "MainWindow.h"

#include "GeometryTreeModel.h"
#include "GeometryValidationPanel.h"
#include "MeshingTaskPanel.h"
#include "NamedGroupsPanel.h"
#include "QualityInspectionPanel.h"
#include "OccViewportWidget.h"
#include "geometry/IGeometryQueryService.h"
#include "geometry/IGeometryService.h"
#include "visualization/IViewportController.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QDebug>
#include <QDockWidget>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QStatusBar>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolBar>
#include <QTreeView>

#include <filesystem>
#include <utility>
namespace
{
QString kindName(cceda::domain::GeometryKind kind)
{
  using cceda::domain::GeometryKind;
  using cceda::ui::MainWindow;
  switch (kind)
  {
  case GeometryKind::Assembly:
    return MainWindow::tr("Assembly");
  case GeometryKind::Part:
    return MainWindow::tr("Part");
  case GeometryKind::Solid:
    return MainWindow::tr("Solid");
  case GeometryKind::Shell:
    return MainWindow::tr("Shell");
  case GeometryKind::Face:
    return MainWindow::tr("Face");
  case GeometryKind::Wire:
    return MainWindow::tr("Wire");
  case GeometryKind::Edge:
    return MainWindow::tr("Edge");
  case GeometryKind::Vertex:
    return MainWindow::tr("Vertex");
  default:
    return MainWindow::tr("Geometry");
  }
}

QString yesNo(bool value)
{
  return value ? cceda::ui::MainWindow::tr("Yes") : cceda::ui::MainWindow::tr("No");
}

QString surfaceTypeName(cceda::domain::GeometrySurfaceType type)
{
  using cceda::domain::GeometrySurfaceType;
  using cceda::ui::MainWindow;
  switch (type)
  {
  case GeometrySurfaceType::Plane: return MainWindow::tr("Plane");
  case GeometrySurfaceType::Cylinder: return MainWindow::tr("Cylinder");
  case GeometrySurfaceType::Cone: return MainWindow::tr("Cone");
  case GeometrySurfaceType::Sphere: return MainWindow::tr("Sphere");
  case GeometrySurfaceType::Torus: return MainWindow::tr("Torus");
  case GeometrySurfaceType::BezierSurface: return MainWindow::tr("BezierSurface");
  case GeometrySurfaceType::BSplineSurface: return MainWindow::tr("BSplineSurface");
  case GeometrySurfaceType::SurfaceOfRevolution: return MainWindow::tr("SurfaceOfRevolution");
  case GeometrySurfaceType::SurfaceOfExtrusion: return MainWindow::tr("SurfaceOfExtrusion");
  case GeometrySurfaceType::OffsetSurface: return MainWindow::tr("OffsetSurface");
  default: return MainWindow::tr("OtherSurface");
  }
}

QString curveTypeName(cceda::domain::GeometryCurveType type)
{
  using cceda::domain::GeometryCurveType;
  using cceda::ui::MainWindow;
  switch (type)
  {
  case GeometryCurveType::Line: return MainWindow::tr("Line");
  case GeometryCurveType::Circle: return MainWindow::tr("Circle");
  case GeometryCurveType::Ellipse: return MainWindow::tr("Ellipse");
  case GeometryCurveType::Hyperbola: return MainWindow::tr("Hyperbola");
  case GeometryCurveType::Parabola: return MainWindow::tr("Parabola");
  case GeometryCurveType::BezierCurve: return MainWindow::tr("BezierCurve");
  case GeometryCurveType::BSplineCurve: return MainWindow::tr("BSplineCurve");
  case GeometryCurveType::OffsetCurve: return MainWindow::tr("OffsetCurve");
  default: return MainWindow::tr("OtherCurve");
  }
}

QString orientationName(cceda::domain::GeometryOrientation orientation)
{
  using cceda::domain::GeometryOrientation;
  using cceda::ui::MainWindow;
  switch (orientation)
  {
  case GeometryOrientation::Reversed: return MainWindow::tr("Reversed");
  case GeometryOrientation::Internal: return MainWindow::tr("Internal");
  case GeometryOrientation::External: return MainWindow::tr("External");
  case GeometryOrientation::Forward:
  default: return MainWindow::tr("Forward");
  }
}

QString formatBounds(const cceda::domain::GeometryBounds& bounds)
{
  return QString("[%1, %2, %3] .. [%4, %5, %6]")
    .arg(QString::number(bounds.minX, 'g', 7), QString::number(bounds.minY, 'g', 7),
         QString::number(bounds.minZ, 'g', 7), QString::number(bounds.maxX, 'g', 7),
         QString::number(bounds.maxY, 'g', 7), QString::number(bounds.maxZ, 'g', 7));
}

template <typename T, typename Formatter>
QString formatField(const cceda::domain::PropertyField<T>& field, Formatter formatter)
{
  if (field.available)
  {
    return formatter(field.value);
  }
  return field.errorCode.empty()
    ? cceda::ui::MainWindow::tr("Unavailable")
    : cceda::ui::MainWindow::tr("Unavailable (%1)").arg(QString::fromStdString(field.errorCode));
}
}

namespace cceda::ui
{
MainWindow::MainWindow(std::shared_ptr<geometry::IGeometryService> geometryService,
                       std::shared_ptr<geometry::IProjectGeometryStorage> geometryStorage,
                       std::shared_ptr<geometry::IGeometrySnapshotService> snapshotService,
                       std::shared_ptr<const geometry::IGeometryValidationService> validationService,
                       std::shared_ptr<const geometry::IGeometryQueryService> queryService,
                       std::shared_ptr<visualization::IViewportController> viewportController,
                       application::MeshingRuntimeConfiguration meshingConfiguration,
                       std::shared_ptr<application::IMeshExporter> meshExporter,
                       std::shared_ptr<application::IStagedFilePublisher> filePublisher,
                       std::shared_ptr<geometry::IGeometryHealingService> healingService,
                       QWidget* parent)
    : QMainWindow(parent), geometryService_(std::move(geometryService)),
      geometryStorage_(std::move(geometryStorage)),
      snapshotService_(std::move(snapshotService)),
      healingService_(std::move(healingService)),
      queryService_(std::move(queryService)),
      viewportController_(std::move(viewportController)),
      meshingConfiguration_(std::move(meshingConfiguration)),
      projectIdentity_(persistence::newProjectIdentity())
{
  setObjectName("ccedaMainWindow");
  setProjectDirty(false);
  resize(1320, 840);

  viewport_ = new OccViewportWidget(viewportController_, this);
  setCentralWidget(viewport_);
  connect(viewport_, &OccViewportWidget::geometryPicked, this,
          &MainWindow::selectTreeGeometryId);
  meshExportController_ = std::make_unique<application::MeshExportJobController>(
      projectState_, std::move(meshExporter), std::move(filePublisher), this);
  createDocks(std::move(validationService));
  createActions();
  statusBar()->showMessage(tr("Ready"));

  meshingController_ = std::make_unique<application::MeshingJobController>(
      projectState_, meshingConfiguration_, this);
  connect(&importWatcher_, &QFutureWatcher<persistence::ProjectImportResult>::finished, this,
          [this] { importFinished(); });
  connect(&projectOpenWatcher_, &QFutureWatcher<persistence::ProjectOpenResult>::finished,
          this, [this] { projectOpened(); });
  connect(&projectSaveWatcher_, &QFutureWatcher<QString>::finished,
          this, [this] { projectSaved(); });
  connect(meshingPanel_, &MeshingTaskPanel::settingsChanged,
          this, [this] {
            setProjectDirty(true);
            updateSettingsMismatchMarkers();
          });
  connect(meshingPanel_, &MeshingTaskPanel::constraintTargetActivated,
          this, [this](const QString& geometryId) {
            selectTreeGeometryId(geometryId);
          });
  connect(meshingPanel_, &MeshingTaskPanel::autoHealSafeRequested,
          this, [this] {
            if (geometryValidationPanel_ == nullptr)
            {
              return;
            }
            const auto report = geometryValidationPanel_->latestReport();
            if (report && report->revision == document_.revision)
            {
              autoHealSafeIssues(document_.revision, *report);
            }
          });
  connect(namedGroupsPanel_, &NamedGroupsPanel::groupsChanged,
          this, [this] { setProjectDirty(true); });
  connect(namedGroupsPanel_, &NamedGroupsPanel::groupTargetsActivated,
          this, [this](const std::vector<std::string>& ids) {
            if (!ids.empty())
            {
              selectTreeGeometryId(QString::fromStdString(ids.front()));
            }
          });
  connect(&snapshotWatcher_, &QFutureWatcher<geometry::GeometrySnapshotResult>::finished, this,
          [this] { snapshotFinished(); });
  connect(&meshPresentationWatcher_,
          &QFutureWatcher<visualization::PreparedMeshPresentationPtr>::finished, this,
          [this] { meshPresentationFinished(); });
  connect(&healingCommitWatcher_,
          &QFutureWatcher<geometry::HealingCommitResult>::finished, this,
          [this] { healingCommitFinished(); });
  connect(&healingUndoRedoWatcher_,
          &QFutureWatcher<geometry::HealingUndoRedoResult>::finished, this,
          [this] { healingUndoRedoFinished(); });
  connect(meshExportController_.get(),
          &application::MeshExportJobController::runningChanged, this,
          [this](bool) { updateMeshExportAction(); });
  connect(meshExportController_.get(),
          &application::MeshExportJobController::finished, this,
          [this](const application::MeshExportResult& result) {
            meshExportFinished(result);
          });
  connect(meshingController_.get(), &application::MeshingJobController::progressChanged, this,
          [this](const application::MeshingJobProgress& progress) {
            meshingPanel_->showProgress(progress);
            statusBar()->showMessage(tr("Meshing: %1").arg(progress.stage));
            if (lastMeshingStage_ != progress.stage)
            {
              lastMeshingStage_ = progress.stage;
              appendLog(tr("Meshing stage: %1").arg(progress.stage));
            }
          });
  connect(meshingController_.get(), &application::MeshingJobController::cancelling, this,
          [this](const application::MeshingJobCancellation&) {
            meshingPanel_->showCancelling();
            cancelMeshAction_->setEnabled(false);
          });
  connect(meshingController_.get(), &application::MeshingJobController::cancelled, this,
          [this](const application::MeshingJobCancellation& cancellation) {
            meshingCancelled(cancellation);
          });
  connect(meshingController_.get(), &application::MeshingJobController::experimentalSucceeded, this,
          [this](const application::ExperimentalMeshingJobResult& result) {
            meshingSucceeded(result);
          });
  connect(meshingController_.get(), &application::MeshingJobController::optimizationCompleted, this,
          [this](const application::MeshOptimizationJobResult& result) {
            optimizationCompleted(result);
          });
  connect(meshingController_.get(), &application::MeshingJobController::failed, this,
          [this](const application::MeshingJobFailure& failure) { meshingFailed(failure); });
  connect(qualityPanel_, &QualityInspectionPanel::issueElementSelected, this,
          [this](domain::MeshRevision meshRevision,
                 domain::MeshElementId elementId) {
            locateMeshElement(meshRevision, elementId);
          });
  connect(qualityPanel_, &QualityInspectionPanel::coloringRequested, this,
          [this](domain::MeshRevision revision) {
            const auto mesh = projectState_.currentMeshHandle();
            if (!meshingActive_ && !importProgress_ && !projectProgress_
              && !meshPresentationPending_
              && projectState_.meshState() == domain::MeshState::Ready
              && mesh && mesh->meshRevision == revision
              && mesh->sourceGeometryRevision == projectState_.geometryRevision())
            {
              setProjectDirty(true);
              prepareCurrentMeshPresentation();
            }
          });
  connect(qualityPanel_, &QualityInspectionPanel::optimizeMeshRequested, this,
          [this] { startMeshOptimization(); });
  connect(qualityPanel_, &QualityInspectionPanel::issueOnlyDisplayChanged, this,
          [this](domain::MeshRevision meshRevision, bool enabled) {
            setIssueElementsOnly(meshRevision, enabled);
          });
}

MainWindow::~MainWindow()
{
  projectOpenWatcher_.waitForFinished();
  projectSaveWatcher_.waitForFinished();
  if (meshPresentationWatcher_.isRunning())
  {
    meshPresentationWatcher_.waitForFinished();
  }
  if (snapshotWatcher_.isRunning())
  {
    snapshotCancellationRequested_ = true;
    snapshotWatcher_.waitForFinished();
  }
  if (importWatcher_.isRunning())
  {
    importWatcher_.waitForFinished();
  }
  healingCommitWatcher_.waitForFinished();
  healingUndoRedoWatcher_.waitForFinished();
}

void MainWindow::createActions()
{
  openProjectAction_ = new QAction(style()->standardIcon(QStyle::SP_DialogOpenButton),
    tr("Open Project..."), this);
  openProjectAction_->setObjectName("openProjectAction");
  openProjectAction_->setShortcut(QKeySequence::Open);
  connect(openProjectAction_, &QAction::triggered, this, [this] { openProjectDialog(); });
  importStepAction_ = new QAction(tr("Import STEP..."), this);
  importStepAction_->setObjectName("importStepAction");
  connect(importStepAction_, &QAction::triggered, this, [this] { openStepDialog(); });
  saveProjectAction_ = new QAction(style()->standardIcon(QStyle::SP_DialogSaveButton),
    tr("Save Project"), this);
  saveProjectAction_->setObjectName("saveProjectAction");
  saveProjectAction_->setShortcut(QKeySequence::Save);
  connect(saveProjectAction_, &QAction::triggered, this, [this] { startProjectSave(false); });
  saveProjectAsAction_ = new QAction(tr("Save Project As..."), this);
  saveProjectAsAction_->setObjectName("saveProjectAsAction");
  saveProjectAsAction_->setShortcut(QKeySequence::SaveAs);
  connect(saveProjectAsAction_, &QAction::triggered, this, [this] { startProjectSave(true); });

  QAction* fitAction = new QAction(style()->standardIcon(QStyle::SP_BrowserReload), tr("Fit"), this);
  fitAction->setShortcut(Qt::Key_F);
  fitAction->setToolTip(tr("Fit all geometry"));
  connect(fitAction, &QAction::triggered, this, [this] { viewportController_->fitAll(); });

  QAction* isometricAction =
      new QAction(style()->standardIcon(QStyle::SP_ComputerIcon), tr("Isometric"), this);
  isometricAction->setShortcut(Qt::Key_0);
  isometricAction->setToolTip(tr("Restore isometric view"));
  connect(isometricAction, &QAction::triggered, this,
          [this] { viewportController_->setIsometric(); });

  QAction* exitAction = new QAction(tr("Exit"), this);
  exportMeshAction_ = new QAction(
      style()->standardIcon(QStyle::SP_DialogSaveButton), tr("Export Mesh..."), this);
  exportMeshAction_->setObjectName("exportMeshAction");
  exportMeshAction_->setToolTip(
      tr("Export the current mesh as MSH 4.1, VTK VTU, or CalculiX/Abaqus INP"));
  exportMeshAction_->setEnabled(false);
  connect(exportMeshAction_, &QAction::triggered, this,
          [this] { exportCurrentMeshDialog(); });

  generateMeshAction_ =
      new QAction(style()->standardIcon(QStyle::SP_MediaPlay), tr("Generate Mesh"), this);
  generateMeshAction_->setObjectName("generateMeshAction");
  generateMeshAction_->setToolTip(tr("Generate a volume mesh for the current geometry"));
  generateMeshAction_->setEnabled(false);
  connect(generateMeshAction_, &QAction::triggered, this, [this] { startMeshing(); });

  optimizeMeshAction_ =
      new QAction(style()->standardIcon(QStyle::SP_DialogApplyButton), tr("Optimize Mesh"), this);
  optimizeMeshAction_->setObjectName("optimizeMeshAction");
  optimizeMeshAction_->setToolTip(tr("Optimize tetrahedral quality of the current mesh"));
  optimizeMeshAction_->setEnabled(false);
  connect(optimizeMeshAction_, &QAction::triggered, this, [this] { startMeshOptimization(); });

  cancelMeshAction_ =
      new QAction(style()->standardIcon(QStyle::SP_DialogCancelButton), tr("Cancel Meshing"), this);
  cancelMeshAction_->setObjectName("cancelMeshAction");
  cancelMeshAction_->setToolTip(tr("Cancel the active meshing task"));
  cancelMeshAction_->setEnabled(false);
  connect(cancelMeshAction_, &QAction::triggered, this, [this] { cancelMeshing(); });

  meshSurfaceAction_ = new QAction(tr("Mesh Surface"), this);
  meshSurfaceAction_->setObjectName("meshSurfaceAction");
  meshSurfaceAction_->setToolTip(tr("Show or hide the committed mesh surface"));
  meshSurfaceAction_->setCheckable(true);
  meshSurfaceAction_->setEnabled(false);
  connect(meshSurfaceAction_, &QAction::toggled, this,
          [this](bool visible) { viewportController_->setMeshVisible(visible); });

  connect(exitAction, &QAction::triggered, this, &QWidget::close);

  QMenu* fileMenu = menuBar()->addMenu(tr("File"));
  fileMenu->addAction(openProjectAction_);
  fileMenu->addAction(saveProjectAction_);
  fileMenu->addAction(saveProjectAsAction_);
  fileMenu->addSeparator();
  fileMenu->addAction(importStepAction_);
  fileMenu->addAction(exportMeshAction_);
  fileMenu->addSeparator();
  fileMenu->addAction(exitAction);

  QMenu* editMenu = menuBar()->addMenu(tr("Edit"));
  undoRepairAction_ = new QAction(tr("Undo Geometry Repair"), this);
  undoRepairAction_->setObjectName("undoRepairAction");
  undoRepairAction_->setShortcut(QKeySequence::Undo);
  undoRepairAction_->setEnabled(false);
  connect(undoRepairAction_, &QAction::triggered, this, [this] { undoGeometryRepair(); });
  redoRepairAction_ = new QAction(tr("Redo Geometry Repair"), this);
  redoRepairAction_->setObjectName("redoRepairAction");
  redoRepairAction_->setShortcut(QKeySequence::Redo);
  redoRepairAction_->setEnabled(false);
  connect(redoRepairAction_, &QAction::triggered, this, [this] { redoGeometryRepair(); });
  editMenu->addAction(undoRepairAction_);
  editMenu->addAction(redoRepairAction_);

  QMenu* viewMenu = menuBar()->addMenu(tr("View"));
  QMenu* meshMenu = menuBar()->addMenu(tr("Mesh"));
  meshMenu->addAction(generateMeshAction_);
  meshMenu->addAction(optimizeMeshAction_);
  meshMenu->addAction(cancelMeshAction_);
  meshMenu->addSeparator();
  meshMenu->addAction(exportMeshAction_);

  viewMenu->addAction(fitAction);
  viewMenu->addAction(isometricAction);
  viewMenu->addSeparator();
  geometryShadedAction_ = new QAction(tr("Geometry Shaded"), this);
  geometryShadedAction_->setObjectName("geometryShadedAction");
  geometryShadedAction_->setCheckable(true);
  geometryShadedAction_->setChecked(true);
  geometryWireframeAction_ = new QAction(tr("Geometry Wireframe"), this);
  geometryWireframeAction_->setObjectName("geometryWireframeAction");
  geometryWireframeAction_->setCheckable(true);
  auto* geometryModeGroup = new QActionGroup(this);
  geometryModeGroup->addAction(geometryShadedAction_);
  geometryModeGroup->addAction(geometryWireframeAction_);
  connect(geometryShadedAction_, &QAction::triggered, this, [this] {
    viewportController_->setGeometryDisplayMode(visualization::GeometryDisplayMode::Shaded);
  });
  connect(geometryWireframeAction_, &QAction::triggered, this, [this] {
    viewportController_->setGeometryDisplayMode(visualization::GeometryDisplayMode::Wireframe);
  });
  geometryTransparentAction_ = new QAction(tr("Transparent Geometry"), this);
  geometryTransparentAction_->setObjectName("geometryTransparentAction");
  geometryTransparentAction_->setCheckable(true);
  connect(geometryTransparentAction_, &QAction::toggled, this, [this](bool enabled) {
    viewportController_->setGeometryTransparent(enabled);
  });
  viewMenu->addAction(geometryShadedAction_);
  viewMenu->addAction(geometryWireframeAction_);
  viewMenu->addAction(geometryTransparentAction_);
  viewMenu->addSeparator();
  viewMenu->addAction(meshSurfaceAction_);
  viewMenu->addSeparator();
  QMenu* panelsMenu = viewMenu->addMenu(tr("Panels"));
  if (modelDock_) { panelsMenu->addAction(modelDock_->toggleViewAction()); }
  if (propertiesDock_) { panelsMenu->addAction(propertiesDock_->toggleViewAction()); }
  if (outputDock_) { panelsMenu->addAction(outputDock_->toggleViewAction()); }

  QToolBar* toolbar = addToolBar(tr("Main"));
  toolbar->setObjectName("mainToolbar");
  toolbar->setMovable(false);
  toolbar->addAction(openProjectAction_);
  toolbar->addAction(saveProjectAction_);
  toolbar->addAction(importStepAction_);
  toolbar->addSeparator();
  toolbar->addAction(fitAction);
  toolbar->addAction(isometricAction);
  toolbar->addSeparator();
  toolbar->addAction(generateMeshAction_);
  toolbar->addAction(optimizeMeshAction_);
  toolbar->addAction(cancelMeshAction_);
  toolbar->addSeparator();
  toolbar->addAction(exportMeshAction_);

  connect(meshingPanel_, &MeshingTaskPanel::generateRequested, this, [this] { startMeshing(); });
  connect(meshingPanel_, &MeshingTaskPanel::optimizeRequested, this,
          [this] { startMeshOptimization(); });
  connect(meshingPanel_, &MeshingTaskPanel::cancelRequested, this, [this] { cancelMeshing(); });
}

void MainWindow::createDocks(
  std::shared_ptr<const geometry::IGeometryValidationService> validationService)
{
  modelDock_ = new QDockWidget(tr("Model"), this);
  modelDock_->setObjectName("modelDock");
  modelDock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
  modelTree_ = new QTreeView(modelDock_);
  modelTree_->setAccessibleName(tr("Assembly and geometry tree"));
  modelTree_->setAlternatingRowColors(true);
  modelTree_->setUniformRowHeights(true);
  modelTree_->setSelectionBehavior(QAbstractItemView::SelectRows);
  model_ = new GeometryTreeModel(modelTree_);
  modelTree_->setModel(model_);
  modelTree_->header()->setStretchLastSection(false);
  modelTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  modelTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  modelTree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  modelDock_->setWidget(modelTree_);
  addDockWidget(Qt::LeftDockWidgetArea, modelDock_);

  connect(modelTree_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
          [this](const QModelIndex& current) {
            if (current.isValid())
            {
              showEntity(current.siblingAtColumn(0).data(Qt::UserRole).toInt());
            }
          });

  propertiesDock_ = new QDockWidget(tr("Properties"), this);
  propertiesDock_->setObjectName("propertiesDock");
  propertiesDock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
  properties_ = new QTableWidget(0, 2, propertiesDock_);
  properties_->setAccessibleName(tr("Selected geometry properties"));
  properties_->setHorizontalHeaderLabels({tr("Property"), tr("Value")});
  properties_->verticalHeader()->hide();
  properties_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  properties_->setSelectionMode(QAbstractItemView::NoSelection);
  properties_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  properties_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  propertiesDock_->setWidget(properties_);
  addDockWidget(Qt::RightDockWidgetArea, propertiesDock_);

  outputDock_ = new QDockWidget(tr("Output"), this);
  outputDock_->setObjectName("outputDock");
  outputDock_->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
  outputTabs_ = new QTabWidget(outputDock_);
  geometryValidationPanel_ = new GeometryValidationPanel(std::move(validationService), outputTabs_);
  connect(geometryValidationPanel_, &GeometryValidationPanel::solidActivated,
          this, &MainWindow::locateSolid);
  connect(geometryValidationPanel_, &GeometryValidationPanel::validationReportUpdated,
          this, [this](domain::GeometryRevision revision,
                       const domain::GeometryValidationReport& report) {
            if (meshingPanel_ == nullptr || revision != document_.revision)
            {
              return;
            }
            std::size_t degeneratedEdges = 0;
            std::size_t smallEdges = 0;
            for (const domain::GeometryIssue& issue : report.issues)
            {
              if (issue.code == "GEO_DEGENERATED_EDGE")
              {
                ++degeneratedEdges;
              }
              else if (issue.code == "GEO_SMALL_EDGE")
              {
                ++smallEdges;
              }
            }
            meshingPanel_->setGeometryEdgeGuidance(degeneratedEdges, smallEdges);
          });
  connect(geometryValidationPanel_, &GeometryValidationPanel::autoHealRequested,
          this, &MainWindow::autoHealSafeIssues);
  connect(geometryValidationPanel_, &GeometryValidationPanel::repairIssueRequested,
          this, &MainWindow::repairSelectedIssue);
  connect(geometryValidationPanel_, &GeometryValidationPanel::undoRepairRequested,
          this, &MainWindow::undoGeometryRepair);
  connect(geometryValidationPanel_, &GeometryValidationPanel::redoRepairRequested,
          this, &MainWindow::redoGeometryRepair);
  meshingPanel_ = new MeshingTaskPanel(outputTabs_);
  namedGroupsPanel_ = new NamedGroupsPanel(outputTabs_);
  qualityPanel_ = new QualityInspectionPanel(outputTabs_);
  log_ = new QPlainTextEdit(outputTabs_);
  log_->setReadOnly(true);
  log_->setMaximumBlockCount(2000);
  outputTabs_->addTab(geometryValidationPanel_, tr("Issues"));
  outputTabs_->addTab(meshingPanel_, tr("Tasks"));
  outputTabs_->addTab(namedGroupsPanel_, tr("Groups"));
  outputTabs_->addTab(qualityPanel_, tr("Quality"));
  outputTabs_->addTab(log_, tr("Log"));
  outputDock_->setWidget(outputTabs_);
  addDockWidget(Qt::BottomDockWidgetArea, outputDock_);
  resizeDocks({modelDock_, propertiesDock_}, {300, 300}, Qt::Horizontal);
  resizeDocks({outputDock_}, {180}, Qt::Vertical);
}

void MainWindow::openStepDialog()
{
  const QString path = QFileDialog::getOpenFileName(this, tr("Open STEP"), QString(),
                                                    tr("STEP files (*.step *.stp);;All files (*.*)"));
  if (!path.isEmpty())
  {
    openStepPath(path);
  }
}

void MainWindow::openStepPath(const QString& path)
{
  if (!path.isEmpty() && projectCommandsAvailable())
  {
    confirmProjectReplacement([this, path] { startStepImport(path); });
  }
}

void MainWindow::startStepImport(const QString& path)
{
  generateMeshAction_->setEnabled(false);
  meshingPanel_->setGeometryAvailable(false);
  importProgress_ = new QProgressDialog(tr("Importing STEP model..."), QString(), 0, 0, this);
  importProgress_->setWindowTitle(tr("CCEDA"));
  importProgress_->setWindowModality(Qt::WindowModal);
  importProgress_->setCancelButton(nullptr);
  importProgress_->setMinimumDuration(0);
  importProgress_->show();
  statusBar()->showMessage(tr("Importing STEP model..."));
  appendLog(tr("Import started: %1").arg(path));
  stepImportStartedAt_ = std::chrono::steady_clock::now();

  const auto service = geometryService_;
  importWatcher_.setFuture(QtConcurrent::run([service, path] {
    try { return persistence::importProjectStep(path, *service); }
    catch (...) {
      return persistence::ProjectImportResult{{false, {}, "GEOMETRY_IMPORT_FAILED",
        tr("The STEP model could not be imported.").toStdString()}, {}, std::nullopt};
    }
  }));
  updateMeshExportAction();
}

void MainWindow::importFinished()
{
  const auto importStart = std::exchange(stepImportStartedAt_, std::nullopt);
  const auto computeTotalMs = [&](const persistence::ProjectImportResult& imported,
                                  const DisplayTimings& displayTimings) {
    if (importStart)
    {
      return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - *importStart).count();
    }
    return imported.sourceStagingMs.value_or(0.0)
      + imported.geometry.timings.totalMs.value_or(0.0)
      + displayTimings.totalMs.value_or(0.0);
  };

  if (importProgress_ != nullptr)
  {
    importProgress_->close();
    importProgress_->deleteLater();
    importProgress_ = nullptr;
  }

  auto imported = importWatcher_.future().takeResult();
  const auto& result = imported.geometry;
  if (!result.success)
  {
    const double totalMs = computeTotalMs(imported, {});
    statusBar()->showMessage(tr("STEP import failed"));
    appendLog(QString::fromStdString(result.errorCode + ": " + result.message));
    logStepImportTimings(imported, {}, totalMs);
    QMessageBox::critical(this, tr("STEP import failed"), QString::fromStdString(result.message));
    const bool meshable = hasMeshableGeometry();
    meshingPanel_->setGeometryAvailable(meshable);
    generateMeshAction_->setEnabled(meshable);
    updateMeshExportAction();
    return;
  }

  document_ = std::move(imported.geometry.document);
  projectState_.commitImportedGeometry();
  if (healingService_)
  {
    healingService_->clearHistory();
  }
  meshTaskHistory_.entries.clear();
  committedMeshSettings_.reset();
  committedMeshConstraints_.reset();
  meshingPanel_->applyLocalConstraints({});
  if (namedGroupsPanel_)
  {
    namedGroupsPanel_->applyNamedGroups({});
  }
  meshingPanel_->setTaskHistory(meshTaskHistory_);
  projectSource_ = std::move(imported.source);
  projectIdentity_ = persistence::newProjectIdentity();
  projectPath_.clear();
  DisplayTimings displayTimings;
  displayProjectGeometry(&displayTimings);
  updateHealingActions();
  setProjectDirty(true);
  const double totalMs = computeTotalMs(imported, displayTimings);
  statusBar()->showMessage(
      tr("Loaded %1 solid(s), %2 face(s)").arg(document_.solidCount).arg(document_.faceCount));
  appendLog(tr("Import completed: %1 entities, geometry revision %2")
                .arg(document_.entities.size())
                .arg(document_.revision));
  logStepImportTimings(imported, displayTimings, totalMs);
  updateMeshExportAction();
}

void MainWindow::logStepImportTimings(const persistence::ProjectImportResult& imported,
                                      const DisplayTimings& displayTimings,
                                      double totalMs)
{
  const auto formatMs = [](double value) { return QString::number(value, 'f', 1); };
  const auto formatPct = [totalMs](double value) {
    const double pct = totalMs > 0.0 ? (value * 100.0 / totalMs) : 0.0;
    return QString::number(pct, 'f', 1);
  };

  QStringList lines;
  lines.append(imported.geometry.success
    ? tr("STEP import timings (total: %1 ms):").arg(formatMs(totalMs))
    : tr("STEP import timings [failed] (total: %1 ms):").arg(formatMs(totalMs)));

  const auto addTop = [&](const QString& label, const std::optional<double>& value) {
    if (value)
    {
      lines.append(QStringLiteral("  %1: %2 ms (%3%)")
        .arg(label, formatMs(*value), formatPct(*value)));
    }
  };
  const auto addSub = [&](const QString& label, const std::optional<double>& value) {
    if (value)
    {
      lines.append(QStringLiteral("    - %1: %2 ms (%3%)")
        .arg(label, formatMs(*value), formatPct(*value)));
    }
  };

  const auto& t = imported.geometry.timings;
  addTop(tr("Source staging & SHA-256"), imported.sourceStagingMs);
  addTop(tr("STEP ReadFile"), t.stepReadFileMs);
  addTop(tr("XCAF Transfer & units"), t.xcafTransferMs);

  const bool hasDomainSub = t.xcafTraversalMs || t.partAnalysisMs || t.preTessellationMs
    || t.domainMaterializationMs || t.repositoryActivateMs;
  if (t.domainConversionMs)
  {
    addTop(tr("Domain conversion"), t.domainConversionMs);
  }
  else if (hasDomainSub)
  {
    lines.append(QStringLiteral("  %1:").arg(tr("Domain conversion")));
  }
  if (hasDomainSub)
  {
    addSub(tr("XCAF traversal & topology"), t.xcafTraversalMs);
    addSub(tr("B-Rep check & volume"), t.partAnalysisMs);
    addSub(tr("Pre-tessellation"), t.preTessellationMs);
    addSub(tr("Domain entities & bounds"), t.domainMaterializationMs);
    addSub(tr("Repository activate"), t.repositoryActivateMs);
  }

  const bool hasUiSub = displayTimings.modelTreePopulateMs || displayTimings.viewportDisplayMs;
  if (displayTimings.totalMs)
  {
    addTop(tr("UI tree & viewport display"), displayTimings.totalMs);
  }
  else if (hasUiSub)
  {
    lines.append(QStringLiteral("  %1:").arg(tr("UI tree & viewport display")));
  }
  if (hasUiSub)
  {
    addSub(tr("Model tree populate"), displayTimings.modelTreePopulateMs);
    addSub(tr("3D viewport display"), displayTimings.viewportDisplayMs);
  }

  const QString report = lines.join(QLatin1Char('\n'));
  appendLog(report);
  qInfo().noquote() << report;
}

void MainWindow::populateModel(const domain::GeometryDocument& document)
{
  if (geometryService_ && document.revision > 0)
  {
    auto sharedDoc = geometryService_->currentDocumentShared();
    if (sharedDoc && sharedDoc->revision == document.revision
        && sharedDoc->entities.size() == document.entities.size())
    {
      model_->setDocument(std::move(sharedDoc));
      modelTree_->expandToDepth(1);
      return;
    }
  }
  model_->setDocument(document);
  modelTree_->expandToDepth(1);
}

void MainWindow::showEntity(int entityIndex)
{
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= document_.entities.size())
  {
    return;
  }

  const domain::GeometryEntity& entity = document_.entities[static_cast<std::size_t>(entityIndex)];
  if (meshingPanel_)
  {
    if (entity.kind == domain::GeometryKind::Solid)
    {
      meshingPanel_->setSelectedGeometryTarget(
        domain::MeshConstraintTargetKind::Solid,
        entity.id,
        QString::fromUtf8(entity.name.c_str()));
    }
    else if (entity.kind == domain::GeometryKind::Face)
    {
      meshingPanel_->setSelectedGeometryTarget(
        domain::MeshConstraintTargetKind::Face,
        entity.id,
        QString::fromUtf8(entity.name.c_str()));
    }
    else
    {
      meshingPanel_->setSelectedGeometryTarget(std::nullopt, {}, {});
    }
  }
  if (namedGroupsPanel_)
  {
    if (entity.kind == domain::GeometryKind::Solid)
    {
      namedGroupsPanel_->setSelectedGeometryTarget(
        domain::MeshNamedGroupKind::Material,
        entity.id,
        QString::fromUtf8(entity.name.c_str()));
    }
    else if (entity.kind == domain::GeometryKind::Face)
    {
      namedGroupsPanel_->setSelectedGeometryTarget(
        domain::MeshNamedGroupKind::Boundary,
        entity.id,
        QString::fromUtf8(entity.name.c_str()));
    }
    else
    {
      namedGroupsPanel_->setSelectedGeometryTarget(std::nullopt, {}, {});
    }
  }
  QList<QPair<QString, QString>> values{
      {tr("Name"), QString::fromUtf8(entity.name.c_str())},
      {tr("Type"), kindName(entity.kind)},
      {tr("Solids"), QString::number(entity.solidCount)},
      {tr("Faces"), QString::number(entity.faceCount)},
      {tr("Edges"), QString::number(entity.edgeCount)},
      {tr("Vertices"), QString::number(entity.vertexCount)},
      {tr("Volume (mm^3)"), QString::number(entity.volume, 'g', 10)},
      {tr("Valid"), yesNo(entity.valid)},
      {tr("Meshable"), yesNo(entity.meshable)},
      {tr("Geometry ID"), QString::fromStdString(entity.id)},
  };

  if (queryService_)
  {
    const auto queried = queryService_->queryProperties(document_.revision, entity.id);
    if (queried.status == domain::GeometryQueryStatus::Found && queried.properties)
    {
      const auto& p = *queried.properties;
      if (p.solid)
      {
        values.append({tr("Unique Faces"), QString::number(p.solid->uniqueFaceCount)});
        values.append({tr("Unique Edges"), QString::number(p.solid->uniqueEdgeCount)});
        values.append({tr("Unique Vertices"), QString::number(p.solid->uniqueVertexCount)});
        values.append({tr("Solid Volume (mm^3)"),
          formatField(p.solid->volumeMm3, [](double v) { return QString::number(v, 'g', 10); })});
        values.append({tr("Closed"), formatField(p.solid->closed, yesNo)});
        values.append({tr("Bounds (mm)"), formatField(p.solid->boundsMm, formatBounds)});
      }
      else if (p.shell)
      {
        values.append({tr("Area (mm^2)"),
          formatField(p.shell->areaMm2, [](double v) { return QString::number(v, 'g', 10); })});
        values.append({tr("Open Edges"),
          formatField(p.shell->openEdgeCount, [](std::size_t v) { return QString::number(v); })});
        values.append({tr("Closed"), formatField(p.shell->closed, yesNo)});
        values.append({tr("Bounds (mm)"), formatField(p.shell->boundsMm, formatBounds)});
      }
      else if (p.face)
      {
        values.append({tr("Unique Edges"), QString::number(p.face->uniqueEdgeCount)});
        values.append({tr("Usage Edges"), QString::number(p.face->usageEdgeCount)});
        values.append({tr("Unique Vertices"), QString::number(p.face->uniqueVertexCount)});
        values.append({tr("Usage Vertices"), QString::number(p.face->usageVertexCount)});
        values.append({tr("Area (mm^2)"),
          formatField(p.face->areaMm2, [](double v) { return QString::number(v, 'g', 10); })});
        values.append({tr("Surface Type"), formatField(p.face->surfaceType, surfaceTypeName)});
        values.append({tr("Orientation"), orientationName(p.face->orientation)});
        values.append({tr("Bounds (mm)"), formatField(p.face->boundsMm, formatBounds)});
      }
      else if (p.wire)
      {
        values.append({tr("Total Length (mm)"),
          formatField(p.wire->totalLengthMm, [](double v) { return QString::number(v, 'g', 10); })});
        values.append({tr("Closed"), formatField(p.wire->closed, yesNo)});
      }
      else if (p.edge)
      {
        values.append({tr("Endpoints"), QString::number(p.edge->endpointCount)});
        values.append({tr("Length (mm)"),
          formatField(p.edge->lengthMm, [](double v) { return QString::number(v, 'g', 10); })});
        values.append({tr("Curve Type"), formatField(p.edge->curveType, curveTypeName)});
        values.append({tr("Degenerated"), yesNo(p.edge->degenerated)});
      }
      else if (p.vertex)
      {
        values.append({tr("Position (mm)"), formatField(p.vertex->positionMm, [](const std::array<double, 3>& pt) {
          return QString("(%1, %2, %3)")
            .arg(QString::number(pt[0], 'g', 8), QString::number(pt[1], 'g', 8),
                 QString::number(pt[2], 'g', 8));
        })});
        values.append({tr("Tolerance (mm)"),
          formatField(p.vertex->toleranceMm, [](double v) { return QString::number(v, 'g', 8); })});
      }
    }
  }

  properties_->setRowCount(values.size());
  for (int row = 0; row < values.size(); ++row)
  {
    properties_->setItem(row, 0, new QTableWidgetItem(values[row].first));
    properties_->setItem(row, 1, new QTableWidgetItem(values[row].second));
  }
  viewportController_->highlight(document_.revision, entity.id);
}

void MainWindow::selectTreeGeometryId(const QString& geometryId)
{
  if (geometryId.isEmpty() || importProgress_ || projectProgress_)
  {
    return;
  }
  const QModelIndex index = model_->indexForGeometryId(geometryId);
  if (!index.isValid())
  {
    return;
  }
  if (modelTree_->currentIndex().siblingAtColumn(0) == index)
  {
    showEntity(index.data(GeometryTreeModel::EntityIndexRole).toInt());
  }
  else
  {
    modelTree_->setCurrentIndex(index);
  }
  modelTree_->scrollTo(index);
}

void MainWindow::locateSolid(domain::GeometryRevision revision, const std::string& targetId)
{
  if (revision == 0 || revision != document_.revision || importProgress_ || projectProgress_)
  {
    return;
  }
  const QModelIndex index = model_->indexForGeometryId(targetId);
  if (!index.isValid())
  {
    return;
  }
  meshSurfaceAction_->setChecked(false);
  if (modelTree_->currentIndex().siblingAtColumn(0) == index)
  {
    showEntity(index.data(GeometryTreeModel::EntityIndexRole).toInt());
  }
  else
  {
    modelTree_->setCurrentIndex(index);
  }
  modelTree_->scrollTo(index);
}

void MainWindow::appendLog(const QString& message)
{
  log_->appendPlainText(message);
}
}
