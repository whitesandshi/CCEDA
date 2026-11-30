#include "MainWindow.h"
#include "MeshingTaskPanel.h"
#include "NamedGroupsPanel.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QStandardPaths>
#include <QStatusBar>

#include <filesystem>

namespace
{
cceda::domain::MeshExportSettings workbenchMeshExportSettings(
  std::string formatId,
  cceda::domain::MeshExportFormatVersion version,
  cceda::domain::MeshExportEncoding encoding,
  std::string regionPolicyId,
  std::vector<cceda::domain::MeshNamedGroup> namedGroups)
{
  return {
    std::move(formatId),
    version,
    encoding,
    std::move(regionPolicyId),
    std::move(namedGroups),
  };
}

QString exportStatusCode(cceda::application::MeshExportStatus status)
{
  using cceda::application::MeshExportStatus;
  switch (status)
  {
    case MeshExportStatus::Succeeded:
      return "MESH_EXPORT_SUCCEEDED";
    case MeshExportStatus::InvalidRequest:
      return "MESH_EXPORT_INVALID_REQUEST";
    case MeshExportStatus::NoCurrentMesh:
      return "MESH_EXPORT_NO_CURRENT_MESH";
    case MeshExportStatus::UnsupportedSettings:
      return "MESH_EXPORT_UNSUPPORTED_SETTINGS";
    case MeshExportStatus::StagingWriteFailed:
      return "MESH_EXPORT_STAGING_FAILED";
    case MeshExportStatus::SnapshotChanged:
      return "MESH_EXPORT_SNAPSHOT_CHANGED";
    case MeshExportStatus::PublicationFailed:
      return "MESH_EXPORT_PUBLICATION_FAILED";
    case MeshExportStatus::StagingCleanupFailed:
      return "MESH_EXPORT_CLEANUP_FAILED";
  }
  return "MESH_EXPORT_FAILED";
}

QString exportUserMessage(cceda::application::MeshExportStatus status)
{
  using cceda::application::MeshExportStatus;
  switch (status)
  {
    case MeshExportStatus::InvalidRequest:
      return QObject::tr("The selected mesh export request is not valid.");
    case MeshExportStatus::NoCurrentMesh:
      return QObject::tr("Generate a current mesh before exporting.");
    case MeshExportStatus::UnsupportedSettings:
      return QObject::tr("This mesh export format is not supported.");
    case MeshExportStatus::StagingWriteFailed:
      return QObject::tr("The mesh file could not be written.");
    case MeshExportStatus::SnapshotChanged:
      return QObject::tr("The mesh changed during export. Export the current mesh again.");
    case MeshExportStatus::PublicationFailed:
      return QObject::tr("The destination file could not be replaced.");
    case MeshExportStatus::StagingCleanupFailed:
      return QObject::tr("Mesh export failed and its temporary file could not be removed.");
    case MeshExportStatus::Succeeded:
      break;
  }
  return QObject::tr("Mesh export failed.");
}
}

namespace cceda::ui
{
void MainWindow::exportCurrentMeshDialog()
{
  if (meshExportController_ == nullptr
    || meshExportController_->isRunning()
    || projectProgress_ || importProgress_ || meshingActive_
    || !projectState_.canExportMesh())
  {
    return;
  }

  QString baseName = QFileInfo(
    QString::fromStdString(document_.sourceName)).completeBaseName();
  if (baseName.isEmpty())
  {
    baseName = tr("mesh");
  }
  const QString suggestedPath = QDir(
    QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
      .filePath(baseName + ".msh");
  const QString mshAsciiFilter = tr("Gmsh MSH 4.1 ASCII (*.msh)");
  const QString mshBinaryFilter = tr("Gmsh MSH 4.1 Binary (*.msh)");
  const QString vtuAsciiFilter = tr("VTK Unstructured Grid ASCII (*.vtu)");
  const QString vtuBinaryFilter = tr("VTK Unstructured Grid Binary (*.vtu)");
  const QString inpAsciiFilter = tr("CalculiX / Abaqus ASCII (*.inp)");
  const QString allFilesFilter = tr("All files (*.*)");
  QString selectedFilter = mshAsciiFilter;
  const QString filters = QStringList{
    mshAsciiFilter,
    mshBinaryFilter,
    vtuAsciiFilter,
    vtuBinaryFilter,
    inpAsciiFilter,
    allFilesFilter,
  }.join(";;");
  const QString selectedPath = QFileDialog::getSaveFileName(this,
    tr("Export Current Mesh"), suggestedPath, filters, &selectedFilter);
  if (selectedPath.isEmpty())
  {
    return;
  }

  auto namedGroups = namedGroupsPanel_
    ? namedGroupsPanel_->namedGroups()
    : std::vector<domain::MeshNamedGroup>{};
  domain::MeshExportSettings exportSettings;
  if (selectedFilter == mshBinaryFilter)
  {
    exportSettings = workbenchMeshExportSettings(
      "gmsh-msh", {4, 1}, domain::MeshExportEncoding::Binary,
      "physical-groups", std::move(namedGroups));
  }
  else if (selectedFilter == vtuAsciiFilter)
  {
    exportSettings = workbenchMeshExportSettings(
      "vtk-vtu", {1, 0}, domain::MeshExportEncoding::Ascii,
      "cell-data", std::move(namedGroups));
  }
  else if (selectedFilter == vtuBinaryFilter)
  {
    exportSettings = workbenchMeshExportSettings(
      "vtk-vtu", {1, 0}, domain::MeshExportEncoding::Binary,
      "cell-data", std::move(namedGroups));
  }
  else if (selectedFilter == inpAsciiFilter)
  {
    exportSettings = workbenchMeshExportSettings(
      "abaqus-inp", {1, 0}, domain::MeshExportEncoding::Ascii,
      "elsets", std::move(namedGroups));
  }
  else if (selectedFilter == allFilesFilter)
  {
    const QString suffix = QFileInfo(selectedPath).suffix().toLower();
    if (suffix == "vtu")
    {
      exportSettings = workbenchMeshExportSettings(
        "vtk-vtu", {1, 0}, domain::MeshExportEncoding::Ascii,
        "cell-data", std::move(namedGroups));
    }
    else if (suffix == "inp")
    {
      exportSettings = workbenchMeshExportSettings(
        "abaqus-inp", {1, 0}, domain::MeshExportEncoding::Ascii,
        "elsets", std::move(namedGroups));
    }
    else
    {
      exportSettings = workbenchMeshExportSettings(
        "gmsh-msh", {4, 1}, domain::MeshExportEncoding::Ascii,
        "physical-groups", std::move(namedGroups));
    }
  }
  else
  {
    exportSettings = workbenchMeshExportSettings(
      "gmsh-msh", {4, 1}, domain::MeshExportEncoding::Ascii,
      "physical-groups", std::move(namedGroups));
  }

  std::optional<application::MeshExportResult> immediateResult;
  try
  {
    const std::filesystem::path finalPath = std::filesystem::absolute(
      std::filesystem::path(selectedPath.toStdWString())).lexically_normal();
    immediateResult = meshExportController_->start(exportSettings, finalPath);
  }
  catch (...)
  {
    immediateResult = application::MeshExportResult{
      application::MeshExportStatus::InvalidRequest,
      "could not normalize the selected export path"};
  }

  if (immediateResult)
  {
    meshExportFinished(*immediateResult);
    return;
  }

  pendingMeshExportPath_ = selectedPath;
  meshExportProgress_ = new QProgressDialog(
    tr("Exporting current mesh..."), QString(), 0, 0, this);
  meshExportProgress_->setObjectName("meshExportProgress");
  meshExportProgress_->setAccessibleName(tr("Mesh export progress"));
  meshExportProgress_->setWindowTitle(tr("CCEDA"));
  meshExportProgress_->setWindowModality(Qt::WindowModal);
  meshExportProgress_->setCancelButton(nullptr);
  meshExportProgress_->setMinimumDuration(0);
  meshExportProgress_->show();
  statusBar()->showMessage(tr("Exporting current mesh..."));
  appendLog(tr("Mesh export started: %1").arg(selectedPath));
}

void MainWindow::meshExportFinished(
  const application::MeshExportResult& result)
{
  if (meshExportProgress_ != nullptr)
  {
    meshExportProgress_->close();
    meshExportProgress_->deleteLater();
    meshExportProgress_ = nullptr;
  }
  updateMeshExportAction();

  const QString statusCode = exportStatusCode(result.status);
  if (result.succeeded())
  {
    statusBar()->showMessage(tr("Mesh exported: %1").arg(pendingMeshExportPath_));
    appendLog(tr("%1: %2").arg(statusCode, pendingMeshExportPath_));
    pendingMeshExportPath_.clear();
    return;
  }

  statusBar()->showMessage(exportUserMessage(result.status));
  appendLog(tr("%1: %2").arg(statusCode,
    QString::fromStdString(result.diagnostic)));
  QMessageBox::warning(this, tr("Mesh export failed"),
    exportUserMessage(result.status));
  pendingMeshExportPath_.clear();
}

void MainWindow::updateMeshExportAction()
{
  updateProjectActions();
  const bool exportRunning =
    meshExportController_ != nullptr && meshExportController_->isRunning();
  const bool meshReady = projectState_.meshState() == domain::MeshState::Ready;
  if (exportMeshAction_ != nullptr)
  {
    exportMeshAction_->setEnabled(projectState_.canExportMesh()
      && meshExportController_ != nullptr
      && !exportRunning
      && !importProgress_ && !projectProgress_
      && !meshingActive_);
  }
  if (optimizeMeshAction_ != nullptr)
  {
    optimizeMeshAction_->setEnabled(meshReady
      && !exportRunning
      && !importProgress_ && !projectProgress_
      && !meshingActive_
      && !meshPresentationPending_
      && !healingActive_);
  }
  if (meshingPanel_ != nullptr)
  {
    meshingPanel_->setMeshReady(meshReady);
    meshingPanel_->setExportBlocked(exportRunning);
  }
}
}
