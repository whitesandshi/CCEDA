#include "persistence/ProjectPackageInternal.h"

#include "meshing/MeshBinaryCodec.h"
#include "persistence/ProjectMeshQuality.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QIODevice>
#include <QSet>

#include <algorithm>
#include <array>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::persistence::detail
{
namespace
{
bool readExact(QIODevice& input, char* bytes, qint64 size)
{
  qint64 received = 0;
  while (received < size)
  {
    const auto count = input.read(bytes + received, size - received);
    if (count <= 0) { return false; }
    received += count;
  }
  char extra;
  return input.read(&extra, 1) == 0 && input.atEnd();
}
}

// Copies only to fixed private filenames and verifies the entire input stream.
std::optional<BytesResult> streamResource(QIODevice& input, qint64 expected,
  qint64 maximum, QIODevice* output)
{
  if (expected < 0 || expected > maximum) { return {}; }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  std::array<char, 64 * 1024> buffer;
  qint64 remaining = expected;
  while (remaining > 0)
  {
    const qint64 count = input.read(buffer.data(),
      std::min(remaining, static_cast<qint64>(buffer.size())));
    if (count <= 0 || (output && output->write(buffer.data(), count) != count))
    { return {}; }
    hash.addData(QByteArrayView(buffer.data(), count));
    remaining -= count;
  }
  char extra;
  if (input.read(&extra, 1) != 0 || !input.atEnd()) { return {}; }
  return BytesResult{expected, QString::fromLatin1(hash.result().toHex())};
}

bool validMapping(const domain::MeshModel& mesh, const domain::GeometryDocument& document)
{
  if (mesh.sourceGeometryRevision != document.revision) { return false; }
  std::unordered_set<std::string_view> solids;
  for (const auto& entity : document.entities)
  {
    if (entity.kind == domain::GeometryKind::Solid && entity.meshable)
    { solids.insert(entity.id); }
  }
  using GeometryIds = std::unordered_set<std::string_view>;
  std::unordered_map<domain::MeshRegionId, GeometryIds> regions;
  std::unordered_set<std::string_view> mappedSolids;
  for (const auto& region : mesh.regions)
  {
    const auto [mapping, inserted] = regions.try_emplace(region.id);
    if (!inserted || region.sourceGeometryIds.empty())
    { return false; }
    for (const auto& id : region.sourceGeometryIds)
    {
      if (!solids.count(id) || !mapping->second.insert(id).second) { return false; }
      mappedSolids.insert(id);
    }
  }
  GeometryIds mappedFaces;
  for (const auto& entity : document.entities)
  {
    if (entity.kind == domain::GeometryKind::Face && mappedSolids.count(entity.parentId))
    { mappedFaces.insert(entity.id); }
  }
  for (const auto& node : mesh.nodes)
  {
    const std::string_view nodeGeometryId = mesh.nodeGeometryId(node);
    if (!nodeGeometryId.empty()
      && !mappedSolids.count(nodeGeometryId)
      && !mappedFaces.count(nodeGeometryId))
    { return false; }
  }
  return std::all_of(mesh.elements.begin(), mesh.elements.end(),
    [&mesh, &regions, &mappedFaces](const auto& element) {
      const auto region = regions.find(element.regionId);
      if (region == regions.end()) { return false; }
      const std::string_view geomId = mesh.elementGeometryId(element);
      if (element.type == domain::MeshElementType::Triangle3)
      {
        return region->second.count(geomId) != 0 || mappedFaces.count(geomId) != 0;
      }
      return region->second.count(geomId) != 0;
    });
}

bool copyEntry(const ProjectZipReader& archive, const QString& name, qint64 maxBytes,
  const QString& destination)
{
  const auto* entry = entryFor(archive.manifest(), name);
  if (!entry || entry->uncompressedBytes == 0
    || entry->uncompressedBytes > static_cast<std::uint64_t>(maxBytes)) { return false; }
  auto input = archive.openResource(name);
  QFile output(destination);
  if (!input.device || !output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { return false; }
  const auto copy = streamResource(*input.device,
    static_cast<qint64>(entry->uncompressedBytes), maxBytes, &output);
  return copy && copy->sha256 == entry->sha256 && output.flush();
}

std::optional<QByteArray> loadBytes(const ProjectZipReader& archive, const QString& name, qint64 maxBytes)
{
  const auto* entry = entryFor(archive.manifest(), name);
  if (!entry || entry->uncompressedBytes == 0
    || entry->uncompressedBytes > static_cast<std::uint64_t>(maxBytes)) { return {}; }
  auto input = archive.openResource(name);
  if (!input.device) { return {}; }
  QByteArray bytes(static_cast<qsizetype>(entry->uncompressedBytes), Qt::Uninitialized);
  return readExact(*input.device, bytes.data(), bytes.size())
    ? std::optional<QByteArray>(std::move(bytes)) : std::nullopt;
}

std::shared_ptr<const domain::MeshModel> loadMesh(const ProjectZipReader& archive)
{
  const auto* entry = entryFor(archive.manifest(), MeshPath);
  if (!entry || entry->uncompressedBytes < meshing::MeshBinaryHeaderBytes
    || entry->uncompressedBytes > meshing::MeshBinaryLimits{}.maximumFileBytes) { return {}; }
  auto input = archive.openResource(MeshPath);
  if (!input.device) { return {}; }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(entry->uncompressedBytes));
  if (!readExact(*input.device, reinterpret_cast<char*>(bytes.data()),
    static_cast<qint64>(bytes.size()))) { return {}; }
  auto decoded = meshing::readMeshBinary(bytes, domain::MeshValidationMode::CommittedMesh);
  return decoded.succeeded() ? std::make_shared<const domain::MeshModel>(std::move(*decoded.mesh))
                             : nullptr;
}

std::shared_ptr<const application::AcceptedMeshQuality> loadQuality(
  const ProjectZipReader& archive, const domain::MeshModel& mesh)
{
  const auto bytes = loadBytes(archive, QualityPath, meshing::DefaultMeshQualityJsonMaximumBytes);
  if (!bytes) { return {}; }
  auto verified = readProjectMeshQuality(*bytes, mesh);
  if (!verified.succeeded()) { return {}; }
  auto details = mesh_quality::buildMeshQualityIssueDetails(mesh, *verified.report);
  QBuffer device;
  device.setData(*bytes);
  device.open(QIODevice::ReadOnly);
  auto decoded = meshing::readCommittedMeshQualityJson(device);
  if (!decoded.succeeded() || !details) { return {}; }
  auto elementMetrics = std::make_shared<const mesh_quality::MeshQualityReport>(
    std::move(*verified.report));
  return application::makeAcceptedMeshQuality(std::move(*decoded.artifact),
    std::move(*details), mesh.meshRevision, std::move(elementMetrics));
}

void recoverUndoSnapshots(
  const ProjectZipReader& archive,
  domain::HealingHistory& decodedHistory,
  OpenedProject& project)
{
  // Recover gracefully when undo snapshots are missing or damaged: disable only
  // the affected undo/redo steps while still loading current geometry.
  QSet<QString> damagedSnapshotPaths(
    project.damagedUndoSnapshots.cbegin(), project.damagedUndoSnapshots.cend());
  const auto recordDamagedSnapshot = [&](const QString& snapshotPath) {
    if (!damagedSnapshotPaths.contains(snapshotPath))
    {
      damagedSnapshotPaths.insert(snapshotPath);
      project.damagedUndoSnapshots.push_back(snapshotPath);
    }
  };
  const std::size_t operationCount = decodedHistory.operations.size();
  std::vector<bool> operationIntact(operationCount, false);
  std::vector<geometry::HealingUndoSnapshot> loadedSnapshots(operationCount);
  for (std::size_t i = 0; i < operationCount; ++i)
  {
    const auto& op = decodedHistory.operations[i];
    const QString opId = QString::fromStdString(op.operationId);
    const QString beforePath = QString("%1%2.xbf").arg(SnapshotsPrefix, opId);
    const QString afterPath = QString("%1%2-after.xbf").arg(SnapshotsPrefix, opId);
    if (damagedSnapshotPaths.contains(beforePath) || damagedSnapshotPaths.contains(afterPath))
    {
      continue;
    }
    const auto beforeBytes = loadBytes(archive, beforePath, MaximumXcafBytes);
    const auto afterBytes = loadBytes(archive, afterPath, MaximumXcafBytes);
    if (!beforeBytes)
    {
      recordDamagedSnapshot(beforePath);
    }
    if (!afterBytes)
    {
      recordDamagedSnapshot(afterPath);
    }
    if (!beforeBytes || !afterBytes)
    {
      continue;
    }
    geometry::HealingUndoSnapshot snap;
    snap.operationId = op.operationId;
    snap.beforeXcafBytes.assign(
      reinterpret_cast<const std::uint8_t*>(beforeBytes->constData()),
      reinterpret_cast<const std::uint8_t*>(beforeBytes->constData()) + beforeBytes->size());
    snap.afterXcafBytes.assign(
      reinterpret_cast<const std::uint8_t*>(afterBytes->constData()),
      reinterpret_cast<const std::uint8_t*>(afterBytes->constData()) + afterBytes->size());
    loadedSnapshots[i] = std::move(snap);
    operationIntact[i] = true;
  }

  // Retain the maximal contiguous intact undo/redo window around currentIndex.
  std::size_t firstIntact = decodedHistory.currentIndex;
  while (firstIntact > 0 && operationIntact[firstIntact - 1])
  {
    --firstIntact;
  }
  std::size_t endIntact = decodedHistory.currentIndex;
  while (endIntact < operationCount && operationIntact[endIntact])
  {
    ++endIntact;
  }
  project.healingHistory.currentIndex = decodedHistory.currentIndex - firstIntact;
  project.healingHistory.operations.reserve(endIntact - firstIntact);
  project.healingSnapshots.reserve(endIntact - firstIntact);
  for (std::size_t i = firstIntact; i < endIntact; ++i)
  {
    project.healingHistory.operations.push_back(std::move(decodedHistory.operations[i]));
    project.healingSnapshots.push_back(std::move(loadedSnapshots[i]));
  }
}
}
