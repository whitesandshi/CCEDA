#include "persistence/ProjectPackage.h"
#include "persistence/ProjectPackageInternal.h"

#include "geometry/IGeometryService.h"
#include "meshing/MeshBinaryCodec.h"
#include "persistence/MeshConstraintsJson.h"
#include "persistence/MeshNamedGroupsJson.h"
#include "persistence/MeshTaskHistoryJson.h"
#include "persistence/ProjectMeshQuality.h"
#include "persistence/ProjectZipArchive.h"
#include "persistence/QualityColoringJson.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>
#include <array>
#include <chrono>
#include <unordered_map>
#include <utility>

namespace cceda::persistence
{
using namespace detail;

namespace
{
bool validConstraintsForDocument(
  const std::vector<domain::MeshConstraint>& constraints,
  const domain::GeometryDocument& document)
{
  std::unordered_map<std::string, domain::GeometryKind> entityKinds;
  entityKinds.reserve(document.entities.size());
  for (const auto& entity : document.entities)
  {
    if (entity.kind == domain::GeometryKind::Solid
      || entity.kind == domain::GeometryKind::Face)
    {
      entityKinds.emplace(entity.id, entity.kind);
    }
  }
  for (const auto& constraint : constraints)
  {
    const auto found = entityKinds.find(constraint.targetGeometryId);
    if (found == entityKinds.end()
      || !domain::meshConstraintMatchesEntityKind(constraint.targetKind, found->second))
    {
      return false;
    }
  }
  return true;
}
} // namespace

ProjectIdentity newProjectIdentity()
{
  return {QUuid::createUuid().toString(QUuid::WithoutBraces), utcNow()};
}

QString ProjectSource::path() const
{
  return workspace ? workspace->filePath("original.step") : QString{};
}

ProjectImportResult importProjectStep(const QString& path, geometry::IGeometryService& geometry)
{
  const auto stagingStart = std::chrono::steady_clock::now();
  const auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  };
  ProjectSource source{std::make_shared<QTemporaryDir>(), QFileInfo(path).fileName(), {}};
  const auto failed = [&] {
    return ProjectImportResult{
      {false, {}, "GEOMETRY_SOURCE_COPY_FAILED",
       "The original STEP could not be retained for project saving."},
      {},
      elapsedMs(stagingStart)};
  };
  if (!source.workspace->isValid() || !validSourceName(source.name)) { return failed(); }
  QFile input(path);
  QFile output(source.path());
  if (!input.open(QIODevice::ReadOnly) || input.size() == 0
    || !output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
  { return failed(); }
  const auto retained = streamResource(input, input.size(), MaximumSourceBytes, &output);
  if (!retained || !output.flush()) { return failed(); }
  source.sha256 = retained->sha256;
  output.close();
  const double stagingMs = elapsedMs(stagingStart);
  auto result = geometry.importStep(nativePath(source.path()), source.name.toStdString());
  return {std::move(result), std::move(source), stagingMs};
}

std::optional<ProjectSaveSnapshot> ProjectSaveSnapshot::capture(
  const domain::ProjectState& state, const ProjectIdentity& identity,
  const ProjectSource& source, const StoredMeshSettings& settings,
  domain::HealingHistory healingHistory,
  std::vector<geometry::HealingUndoSnapshot> healingSnapshots,
  std::optional<domain::GeometryValidationReport> validationReport,
  domain::MeshTaskHistory taskHistory,
  mesh_quality::MeshQualityColoringSelection qualityColoring,
  std::vector<domain::MeshConstraint> localConstraints,
  std::vector<domain::MeshNamedGroup> namedGroups)
{
  if (!state.isOwnerThread() || ((state.geometryRevision() > 0) != bool(source.workspace))
    || !domain::isValidMeshConstraintList(localConstraints)
    || (state.geometryRevision() == 0 && !localConstraints.empty())
    || !domain::isValidMeshNamedGroupList(namedGroups)
    || (state.geometryRevision() == 0 && !namedGroups.empty()))
  { return {}; }
  ProjectSaveSnapshot snapshot;
  snapshot.identity_ = identity;
  snapshot.source_ = source;
  snapshot.settings_ = settings;
  snapshot.geometryRevision_ = state.geometryRevision();
  snapshot.lastMeshRevision_ = state.meshRevision();
  if (const auto current = state.captureCurrentMeshForExport()) { snapshot.mesh_ = current->mesh; }
  snapshot.healingHistory_ = std::move(healingHistory);
  snapshot.healingSnapshots_ = std::move(healingSnapshots);
  snapshot.validationReport_ = std::move(validationReport);
  snapshot.taskHistory_ = std::move(taskHistory);
  snapshot.qualityColoring_ = std::move(qualityColoring);
  snapshot.localConstraints_ = domain::canonicalizeMeshConstraints(std::move(localConstraints));
  snapshot.namedGroups_ = domain::canonicalizeMeshNamedGroups(std::move(namedGroups));
  return snapshot;
}

QString saveProjectPackage(const QString& path, const ProjectSaveSnapshot& snapshot,
  const geometry::IProjectGeometryStorage& storage, const QString& createdBy)
{
  if (snapshot.geometryRevision_ > MaximumRevision || snapshot.lastMeshRevision_ > MaximumRevision)
  { return QObject::tr("The project revisions exceed the package format limits."); }

  ProjectManifest manifest;
  manifest.projectId = snapshot.identity_.id;
  manifest.createdBy = createdBy;
  manifest.createdAt = snapshot.identity_.createdAt;
  manifest.modifiedAt = utcNow();
  manifest.occtVersion = QString::fromStdString(storage.writerVersion());
  manifest.requiredFeatures = {PackageFeature};
  QHash<QString, QByteArray> data;
  QHash<QString, QString> files;
  const auto addBytes = [&](const QString& name, const QString& role, QByteArray bytes) {
    manifest.entries.push_back({name, role, static_cast<std::uint64_t>(bytes.size()),
      QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())});
    data.insert(name, std::move(bytes));
  };
  const auto addFile = [&](const QString& name, const QString& role, const QString& from, qint64 max,
    const QString& expectedHash = QString{}) {
    QFile file(from);
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0) { return false; }
    const auto content = streamResource(file, file.size(), max);
    if (!content || (!expectedHash.isEmpty() && expectedHash != content->sha256)) { return false; }
    manifest.entries.push_back({name, role, static_cast<std::uint64_t>(content->size), content->sha256});
    files.insert(name, from);
    return true;
  };

  const auto settings = writeMeshSettingsJson(snapshot.settings_);
  if (!settings.succeeded()) { return QObject::tr("The mesh settings are invalid."); }
  addBytes(SettingsPath, "mesh-settings", settings.bytes);
  if (!snapshot.localConstraints_.empty())
  {
    const auto constraints = writeMeshConstraintsJson(snapshot.localConstraints_);
    if (!constraints.succeeded())
    { return QObject::tr("The local mesh sizing constraints are invalid or exceed limits."); }
    addBytes(ConstraintsPath, "mesh-constraints", constraints.bytes);
  }
  if (!snapshot.namedGroups_.empty())
  {
    const auto namedGroups = writeMeshNamedGroupsJson(snapshot.namedGroups_);
    if (!namedGroups.succeeded())
    { return QObject::tr("The named material and boundary groups are invalid or exceed limits."); }
    addBytes(NamedGroupsPath, "mesh-named-groups", namedGroups.bytes);
  }
  if (!snapshot.taskHistory_.entries.empty())
  {
    const auto taskHistory = writeMeshTaskHistoryJson(snapshot.taskHistory_);
    if (!taskHistory.succeeded())
    { return QObject::tr("The meshing task history is invalid or exceeds limits."); }
    addBytes(TaskHistoryPath, "task-history", taskHistory.bytes);
  }
  if (!snapshot.qualityColoring_.isUniform())
  {
    const auto coloring = writeQualityColoringJson(snapshot.qualityColoring_);
    if (!coloring.succeeded())
    { return QObject::tr("The mesh quality coloring settings are invalid."); }
    addBytes(QualityColoringPath, "quality-coloring", coloring.bytes);
  }
  const auto historyBytes = encodeHealingHistoryJson(snapshot.healingHistory_);
  if (!historyBytes) { return QObject::tr("The geometry healing history is invalid."); }
  addBytes(HistoryPath, "healing-history", *historyBytes);
  if (!snapshot.healingHistory_.operations.empty())
  {
    if (snapshot.healingSnapshots_.size() != snapshot.healingHistory_.operations.size())
    { return QObject::tr("The geometry undo snapshots do not match the healing history."); }
    for (std::size_t i = 0; i < snapshot.healingHistory_.operations.size(); ++i)
    {
      const auto& op = snapshot.healingHistory_.operations[i];
      const auto& snap = snapshot.healingSnapshots_[i];
      const QString opId = QString::fromStdString(op.operationId);
      if (snap.operationId != op.operationId || !validOperationId(opId)
        || snap.beforeXcafBytes.empty() || snap.afterXcafBytes.empty()
        || static_cast<qint64>(snap.beforeXcafBytes.size()) > MaximumXcafBytes
        || static_cast<qint64>(snap.afterXcafBytes.size()) > MaximumXcafBytes)
      {
        return QObject::tr("The geometry undo snapshots are invalid or exceed package limits.");
      }
      addBytes(QString("%1%2.xbf").arg(SnapshotsPrefix, opId), "undo-snapshot",
        QByteArray(reinterpret_cast<const char*>(snap.beforeXcafBytes.data()),
          static_cast<qsizetype>(snap.beforeXcafBytes.size())));
      addBytes(QString("%1%2-after.xbf").arg(SnapshotsPrefix, opId), "undo-snapshot",
        QByteArray(reinterpret_cast<const char*>(snap.afterXcafBytes.data()),
          static_cast<qsizetype>(snap.afterXcafBytes.size())));
    }
  }
  if (snapshot.validationReport_ && snapshot.geometryRevision_ > 0
    && snapshot.validationReport_->revision == snapshot.geometryRevision_
    && snapshot.validationReport_->status == domain::GeometryValidationReportStatus::Completed)
  {
    const auto reportBytes = encodeValidationReportJson(*snapshot.validationReport_);
    if (!reportBytes) { return QObject::tr("The geometry validation report exceeds limits."); }
    addBytes(ReportPath, "geometry-report", *reportBytes);
  }

  QTemporaryDir work;
  std::optional<domain::GeometryDocument> document;
  if (snapshot.geometryRevision_)
  {
    if (!work.isValid()) { return QObject::tr("Could not create a project workspace."); }
    const auto xbf = work.filePath("model.xbf");
    document = storage.writeXcaf(snapshot.geometryRevision_, nativePath(xbf));
    if (!document || document->revision != snapshot.geometryRevision_
      || QString::fromStdString(document->sourceName) != snapshot.source_.name
      || !addFile(XcafPath, "canonical-xcaf", xbf, MaximumXcafBytes))
    { return QObject::tr("Could not save the current XCAF geometry."); }
    if (document->sourceLengthUnits.size() > 1024
      || !std::all_of(document->sourceLengthUnits.begin(), document->sourceLengthUnits.end(),
        [](const auto& unit) {
          return validSourceUnit(QString::fromStdString(unit.name), unit.millimetersPerUnit);
        }))
    { return QObject::tr("The original STEP length units exceed the project metadata limits."); }
    if (snapshot.source_.sha256.isEmpty()
      || !addFile(SourcePath, "original-step", snapshot.source_.path(), MaximumSourceBytes,
        snapshot.source_.sha256))
    { return QObject::tr("Could not verify the original STEP for saving."); }
  }
  if (!snapshot.localConstraints_.empty()
    && (!document || !validConstraintsForDocument(snapshot.localConstraints_, *document)))
  { return QObject::tr("The local mesh sizing constraints do not match the project geometry."); }

  meshing::MeshBinaryWriteResult encodedMesh;
  if (snapshot.mesh_)
  {
    if (!document || !validMapping(*snapshot.mesh_, *document))
    { return QObject::tr("The current mesh does not match the project geometry."); }
    encodedMesh = meshing::writeMeshBinary(*snapshot.mesh_, domain::MeshValidationMode::CommittedMesh);
    const auto quality = writeProjectMeshQuality(*snapshot.mesh_);
    if (!encodedMesh.succeeded() || !quality.succeeded())
    { return QObject::tr("Could not encode the current mesh and quality report."); }
    addBytes(MeshPath, "neutral-mesh", QByteArray::fromRawData(
      reinterpret_cast<const char*>(encodedMesh.bytes.data()),
      static_cast<qsizetype>(encodedMesh.bytes.size())));
    addBytes(QualityPath, "mesh-quality", quality.bytes);
  }

  const auto metadata = QJsonDocument(projectJson(manifest, snapshot.geometryRevision_,
    snapshot.lastMeshRevision_, bool(snapshot.mesh_), document ? &*document : nullptr))
    .toJson(QJsonDocument::Compact);
  if (metadata.size() > MaximumProjectJsonBytes)
  { return QObject::tr("The project metadata exceeds the package size limit."); }
  addBytes(ProjectPath, "project", metadata);
  const auto archived = replaceProjectZip(path, manifest, [&](const QString& name) {
    std::unique_ptr<QIODevice> device;
    if (const auto file = files.constFind(name); file != files.cend())
    {
      device = std::make_unique<QFile>(*file);
    }
    else if (const auto bytes = data.constFind(name); bytes != data.cend())
    {
      auto buffer = std::make_unique<QBuffer>();
      buffer->setData(*bytes);
      device = std::move(buffer);
    }
    if (!device || !device->open(QIODevice::ReadOnly))
    { return ProjectResourceOpenResult{{}, ProjectResourceOpenError::ReadFailed}; }
    return ProjectResourceOpenResult{std::move(device), ProjectResourceOpenError::None};
  }, zipOptions());
  if (archived.succeeded()) { return {}; }
  if (archived.error == ProjectZipError::PublishFailed)
  { return QObject::tr("The verified project could not replace the destination file."); }
  return QObject::tr("Could not write or verify the project package (%1).")
    .arg(archived.subject.isEmpty() ? path : archived.subject);
}

ProjectOpenResult openProjectPackage(const QString& path, const geometry::IProjectGeometryStorage& storage)
{
  const auto opened = ProjectZipReader::open(path, zipOptions());
  if (!opened.succeeded())
  {
    return {{}, QObject::tr("Could not open or verify the project package (%1).")
      .arg(opened.status.subject.isEmpty() ? path : opened.status.subject)};
  }
  const auto& archive = *opened.archive;
  const auto& manifest = archive.manifest();
  const auto bytes = loadBytes(archive, ProjectPath, MaximumProjectJsonBytes);
  const auto settingsBytes = loadBytes(archive, SettingsPath, MaximumMeshSettingsJsonBytes);
  const auto healing = loadBytes(archive, HistoryPath, MaximumProjectJsonBytes);
  if (!bytes || !settingsBytes || !healing || !manifest.requiredFeatures.contains(PackageFeature))
  { return {{}, QObject::tr("This project snapshot format is unsupported or incomplete.")}; }
  domain::HealingHistory decodedHistory;
  if (!decodeHealingHistoryJson(*healing, decodedHistory))
  { return {{}, QObject::tr("This project uses an unsupported healing history.")}; }

  const auto json = QJsonDocument::fromJson(*bytes);
  const auto root = json.object();
  const auto revision = jsonRevision(root.value("geometryRevision"));
  const auto meshRevision = jsonRevision(root.value("lastMeshRevision"));
  const bool hasGeometry = entryFor(manifest, XcafPath) != nullptr;
  const bool hasMesh = entryFor(manifest, MeshPath) != nullptr;
  const auto settings = readMeshSettingsJson(*settingsBytes);
  if (!revision || !meshRevision || hasGeometry != (*revision != 0) || (!hasGeometry && *meshRevision)
    || (hasMesh && *meshRevision == 0) || !settings.succeeded()
    || root.value("projectId").toString() != manifest.projectId)
  { return {{}, QObject::tr("The project metadata, revisions, or settings are invalid.")}; }

  constexpr std::array supportedPaths{ProjectPath, HistoryPath, ReportPath, SettingsPath,
    ConstraintsPath, NamedGroupsPath, TaskHistoryPath, QualityColoringPath, SourcePath, XcafPath, MeshPath, QualityPath};
  for (const auto& entry : manifest.entries)
  {
    const bool isUndoSnapshot = entry.role == "undo-snapshot"
      && entry.path.startsWith(SnapshotsPrefix) && entry.path.endsWith(".xbf");
    if (std::none_of(supportedPaths.begin(), supportedPaths.end(),
        [&entry](const char* supported) { return entry.path == supported; })
      && !isUndoSnapshot
      && !(entry.role == "log" && entry.path.startsWith("logs/")))
    { return {{}, QObject::tr("Unsupported project resource (%1).").arg(entry.path)}; }
  }

  OpenedProject project;
  project.identity = {manifest.projectId, manifest.createdAt};
  project.settings = *settings.settings;
  project.lastMeshRevision = *meshRevision;
  project.missingOptionalLogs = archive.missingOptionalLogs();
  project.damagedUndoSnapshots = archive.damagedUndoSnapshots();

  recoverUndoSnapshots(archive, decodedHistory, project);

  if (entryFor(manifest, ConstraintsPath) != nullptr)
  {
    const auto constraintsBytes = loadBytes(archive, ConstraintsPath, MaximumMeshConstraintsJsonBytes);
    if (!constraintsBytes)
    { return {{}, QObject::tr("The stored local mesh sizing constraints could not be read.")}; }
    const auto decodedConstraints = readMeshConstraintsJson(*constraintsBytes);
    if (!decodedConstraints.succeeded())
    { return {{}, QObject::tr("The stored local mesh sizing constraints are invalid.")}; }
    project.localConstraints = *decodedConstraints.constraints;
  }
  if (entryFor(manifest, NamedGroupsPath) != nullptr)
  {
    const auto groupsBytes = loadBytes(archive, NamedGroupsPath, MaximumMeshNamedGroupsJsonBytes);
    if (!groupsBytes)
    { return {{}, QObject::tr("The stored named material and boundary groups could not be read.")}; }
    const auto decodedGroups = readMeshNamedGroupsJson(*groupsBytes);
    if (!decodedGroups.succeeded())
    { return {{}, QObject::tr("The stored named material and boundary groups are invalid.")}; }
    project.namedGroups = *decodedGroups.groups;
  }
  if (entryFor(manifest, TaskHistoryPath) != nullptr)
  {
    const auto taskHistoryBytes = loadBytes(archive, TaskHistoryPath, MaximumMeshTaskHistoryJsonBytes);
    if (!taskHistoryBytes)
    { return {{}, QObject::tr("The stored meshing task history could not be read.")}; }
    const auto decodedTasks = readMeshTaskHistoryJson(*taskHistoryBytes);
    if (!decodedTasks.succeeded())
    { return {{}, QObject::tr("The stored meshing task history is invalid.")}; }
    project.taskHistory = *decodedTasks.history;
  }
  if (entryFor(manifest, QualityColoringPath) != nullptr)
  {
    const auto coloringBytes = loadBytes(archive, QualityColoringPath, MaximumQualityColoringJsonBytes);
    if (!coloringBytes)
    { return {{}, QObject::tr("The stored mesh quality coloring settings could not be read.")}; }
    const auto decodedColoring = readQualityColoringJson(*coloringBytes);
    if (!decodedColoring.succeeded())
    { return {{}, QObject::tr("The stored mesh quality coloring settings are invalid.")}; }
    project.qualityColoring = *decodedColoring.selection;
  }
  if (entryFor(manifest, ReportPath) != nullptr)
  {
    const auto reportBytes = loadBytes(archive, ReportPath, MaximumProjectJsonBytes);
    if (!reportBytes)
    { return {{}, QObject::tr("The stored geometry validation report could not be read.")}; }
    project.validationReport = decodeValidationReportJson(*reportBytes, *revision);
    if (!project.validationReport)
    { return {{}, QObject::tr("The stored geometry validation report is invalid.")}; }
  }
  if (hasGeometry)
  {
    const auto source = root.value("source").toObject();
    project.source = {std::make_shared<QTemporaryDir>(), source.value("name").toString(),
      entryFor(manifest, SourcePath)->sha256};
    QTemporaryDir work;
    if (!validSourceName(project.source.name) || !project.source.workspace->isValid() || !work.isValid())
    { return {{}, QObject::tr("Could not prepare the original STEP workspace.")}; }
    const auto xbf = work.filePath("model.xbf");
    if (!copyEntry(archive, XcafPath, MaximumXcafBytes, xbf)
      || !copyEntry(archive, SourcePath, MaximumSourceBytes, project.source.path()))
    { return {{}, QObject::tr("The geometry resources exceed limits or could not be read.")}; }
    project.geometry = storage.prepareXcaf(nativePath(xbf), *revision, project.source.name.toStdString());
    if (!project.geometry)
    { return {{}, QObject::tr("Cannot read the project's binary XCAF geometry (OCCT %1).").arg(manifest.occtVersion)}; }
    if (!loadSourceUnits(source.value("lengthUnits"), project.geometry->document))
    { return {{}, QObject::tr("The STEP length-unit provenance is invalid.")}; }
  }
  if (!project.localConstraints.empty())
  {
    if (!project.geometry
      || !validConstraintsForDocument(project.localConstraints, project.geometry->document))
    {
      return {{}, QObject::tr("The stored local mesh sizing constraints do not match the project geometry.")};
    }
  }
  // Rebuilding the sealed metadata also rejects duplicate fields, unknown
  // references and a persisted label map that does not match the loaded XCAF.
  const auto expected = projectJson(manifest, *revision, *meshRevision, hasMesh,
    project.geometry ? &project.geometry->document : nullptr);
  if (QJsonDocument(expected).toJson(QJsonDocument::Compact) != *bytes)
  { return {{}, QObject::tr("The project metadata or XCAF label mapping does not match the package.")}; }

  if (hasMesh)
  {
    project.mesh = loadMesh(archive);
    if (!project.mesh || project.mesh->meshRevision != *meshRevision
      || !validMapping(*project.mesh, project.geometry->document))
    { return {{}, QObject::tr("The stored mesh does not match the current geometry and revision.")}; }
    project.quality = loadQuality(archive, *project.mesh);
    if (!project.quality)
    { return {{}, QObject::tr("The stored mesh quality does not match the decoded mesh.")}; }
  }
  return {std::move(project), {}};
}
}
