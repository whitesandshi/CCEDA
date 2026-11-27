#include "persistence/ProjectPackage.h"

#include "geometry/IGeometryService.h"
#include "meshing/MeshBinaryCodec.h"
#include "persistence/MeshTaskHistoryJson.h"
#include "persistence/ProjectMeshQuality.h"
#include "persistence/ProjectZipArchive.h"
#include "persistence/QualityColoringJson.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::persistence
{
namespace
{
constexpr auto ProjectPath = "project.json";
constexpr auto HistoryPath = "geometry/healing-history.json";
constexpr auto ReportPath = "geometry/report.json";
constexpr auto SnapshotsPrefix = "geometry/snapshots/";
constexpr auto SettingsPath = "mesh/settings.json";
constexpr auto SourcePath = "source/original.step";
constexpr auto XcafPath = "geometry/model.xbf";
constexpr auto MeshPath = "mesh/current.meshbin";
constexpr auto QualityPath = "mesh/quality.json";
constexpr auto QualityColoringPath = "mesh/quality-coloring.json";
constexpr auto TaskHistoryPath = "mesh/task-history.json";
constexpr auto PackageFeature = "project-snapshot-0.1";
constexpr auto EmptyHealingHistory = R"({"operations":[],"schema":"cceda.healing-history/0.1"})";
constexpr qint64 MaximumSourceBytes = 2LL * 1024 * 1024 * 1024;
constexpr qint64 MaximumXcafBytes = 1024LL * 1024 * 1024;
constexpr qint64 MaximumProjectJsonBytes = 8 * 1024 * 1024;
constexpr std::uint64_t MaximumRevision = (1ULL << 53) - 1;

std::filesystem::path nativePath(const QString& path)
{
  return std::filesystem::path(path.toStdWString());
}

QString utcNow()
{
  return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

bool validSourceName(const QString& name)
{
  return !name.isEmpty() && name.size() <= 1024 && name != "." && name != ".."
    && !name.contains('/') && !name.contains('\\') && !name.contains(':')
    && std::none_of(name.begin(), name.end(), [](QChar c) {
      return c.category() == QChar::Other_Control;
    });
}

struct BytesResult
{
  qint64 size;
  QString sha256;
};

// Copies only to fixed private filenames and verifies the entire input stream.
std::optional<BytesResult> streamResource(QIODevice& input, qint64 expected,
  qint64 maximum, QIODevice* output = nullptr)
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

ProjectZipOptions zipOptions()
{
  ProjectZipOptions options;
  options.resources.supportedFeatures = {PackageFeature};
  return options;
}

const ProjectManifestEntry* entryFor(const ProjectManifest& manifest, const QString& path)
{
  const auto entry = std::find_if(manifest.entries.cbegin(), manifest.entries.cend(),
    [&path](const auto& item) { return item.path == path; });
  return entry == manifest.entries.cend() ? nullptr : &*entry;
}

QJsonArray bindings(const domain::GeometryDocument& document)
{
  // Canonical metadata is ordered by persistent ID rather than tree traversal.
  std::vector<const domain::GeometryDocument::LabelBinding*> ordered;
  ordered.reserve(document.xcafLabels.size());
  for (const auto& binding : document.xcafLabels) { ordered.push_back(&binding); }
  std::sort(ordered.begin(), ordered.end(), [](auto* a, auto* b) {
    return a->geometryId < b->geometryId;
  });
  QJsonArray entries;
  for (const auto* binding : ordered)
  {
    QJsonArray transform;
    for (double value : binding->localTransform) { transform.append(value); }
    entries.append(QJsonObject{
      {"id", QString::fromStdString(binding->geometryId)},
      {"instancePath", QString::fromStdString(binding->instancePath)},
      {"definitionLabel", QString::fromStdString(binding->definitionLabel)},
      {"parentId", QString::fromStdString(binding->parentGeometryId)},
      {"name", QString::fromStdString(binding->name)}, {"visible", binding->visible},
      {"localTransform", transform},
      {"surfaceColor", QJsonArray{binding->color.red, binding->color.green,
        binding->color.blue, binding->color.explicitColor}}
    });
  }
  return entries;
}

QJsonObject projectJson(const ProjectManifest& manifest, domain::GeometryRevision revision,
  domain::MeshRevision lastMeshRevision, bool hasMesh,
  const domain::GeometryDocument* document)
{
  QJsonObject source;
  QJsonObject geometry;
  if (document)
  {
    QJsonArray units;
    for (const auto& unit : document->sourceLengthUnits)
    {
      units.append(QJsonObject{{"name", QString::fromStdString(unit.name)},
        {"millimetersPerUnit", unit.millimetersPerUnit}});
    }
    source = {{"resource", SourcePath}, {"name", QString::fromStdString(document->sourceName)},
      {"sha256", entryFor(manifest, SourcePath)->sha256}, {"lengthUnits", units}};
    geometry = {{"resource", XcafPath}, {"xcafLabels", bindings(*document)}};
  }
  return {{"schema", "cceda.project-snapshot/0.1"}, {"projectId", manifest.projectId},
    {"createdAt", manifest.createdAt}, {"modifiedAt", manifest.modifiedAt},
    {"geometryRevision", static_cast<qint64>(revision)},
    {"lastMeshRevision", static_cast<qint64>(lastMeshRevision)},
    {"source", source}, {"geometry", geometry}, {"settings", SettingsPath},
    {"healingHistory", HistoryPath},
    {"mesh", hasMesh ? QJsonObject{{"state", "ready"}, {"resource", MeshPath},
      {"quality", QualityPath}} : QJsonObject{{"state", "missing"}}}};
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

std::optional<std::uint64_t> jsonRevision(const QJsonValue& value)
{
  const qint64 revision = value.toInteger(-1);
  if (revision < 0 || static_cast<std::uint64_t>(revision) > MaximumRevision) { return {}; }
  return static_cast<std::uint64_t>(revision);
}

bool validSourceUnit(const QString& name, double scale)
{
  return !name.isEmpty() && name.size() <= 1024 && std::isfinite(scale) && scale > 0.0;
}

bool loadSourceUnits(const QJsonValue& value, domain::GeometryDocument& document)
{
  if (!value.isArray() || value.toArray().size() > 1024) { return false; }
  for (const auto& item : value.toArray())
  {
    const auto unit = item.toObject();
    const QString name = unit.value("name").toString();
    const double scale = unit.value("millimetersPerUnit").toDouble();
    if (!validSourceUnit(name, scale)) { return false; }
    document.sourceLengthUnits.push_back({name.toStdString(), scale});
  }
  return true;
}

bool validOperationId(const QString& id)
{
  if (id.isEmpty() || id.size() > 64) { return false; }
  return std::all_of(id.cbegin(), id.cend(), [](QChar c) {
    const ushort u = c.unicode();
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z')
      || (u >= 'A' && u <= 'Z') || u == '-' || u == '_';
  });
}

QString actionKindString(domain::HealingActionKind kind)
{
  using domain::HealingActionKind;
  switch (kind)
  {
  case HealingActionKind::FixTolerance: return "fix-tolerance";
  case HealingActionKind::FixDegeneratedEdges: return "fix-degenerated-edges";
  case HealingActionKind::FixShape: return "fix-shape";
  case HealingActionKind::SewFaces: return "sew-faces";
  case HealingActionKind::SolidifyShells: return "solidify-shells";
  case HealingActionKind::RemoveSmallFeatures: return "remove-small-features";
  case HealingActionKind::FragmentSolids: return "fragment-solids";
  }
  return "fix-shape";
}

std::optional<domain::HealingActionKind> parseActionKind(const QString& text)
{
  using domain::HealingActionKind;
  if (text == "fix-tolerance") { return HealingActionKind::FixTolerance; }
  if (text == "fix-degenerated-edges") { return HealingActionKind::FixDegeneratedEdges; }
  if (text == "fix-shape") { return HealingActionKind::FixShape; }
  if (text == "sew-faces") { return HealingActionKind::SewFaces; }
  if (text == "solidify-shells") { return HealingActionKind::SolidifyShells; }
  if (text == "remove-small-features") { return HealingActionKind::RemoveSmallFeatures; }
  if (text == "fragment-solids") { return HealingActionKind::FragmentSolids; }
  return std::nullopt;
}

QString classificationString(domain::HealingClassification c)
{
  return c == domain::HealingClassification::SafeAutomatic
    ? QStringLiteral("safe-automatic") : QStringLiteral("needs-confirmation");
}

std::optional<domain::HealingClassification> parseClassification(const QString& text)
{
  if (text == "safe-automatic") { return domain::HealingClassification::SafeAutomatic; }
  if (text == "needs-confirmation") { return domain::HealingClassification::NeedsConfirmation; }
  return std::nullopt;
}

QJsonArray toJsonStringArray(const std::vector<std::string>& items)
{
  QJsonArray array;
  for (const auto& item : items) { array.append(QString::fromStdString(item)); }
  return array;
}

bool parseStringArray(const QJsonValue& value, std::vector<std::string>& out, int maxItems = 10000)
{
  if (!value.isArray()) { return false; }
  const auto array = value.toArray();
  if (array.size() > maxItems) { return false; }
  out.clear();
  out.reserve(static_cast<std::size_t>(array.size()));
  for (const auto& item : array)
  {
    if (!item.isString()) { return false; }
    out.push_back(item.toString().toStdString());
  }
  return true;
}

std::optional<QByteArray> encodeHealingHistoryJson(const domain::HealingHistory& history)
{
  if (history.operations.empty() && history.currentIndex == 0)
  {
    return QByteArray(EmptyHealingHistory);
  }
  if (history.currentIndex > history.operations.size()) { return std::nullopt; }
  QJsonArray ops;
  for (const auto& op : history.operations)
  {
    const QString opId = QString::fromStdString(op.operationId);
    if (!validOperationId(opId) || op.beforeRevision > MaximumRevision
      || op.afterRevision > MaximumRevision)
    {
      return std::nullopt;
    }
    ops.append(QJsonObject{
      {"operationId", opId},
      {"actionKind", actionKindString(op.actionKind)},
      {"classification", classificationString(op.classification)},
      {"targetIds", toJsonStringArray(op.targetIds)},
      {"beforeRevision", static_cast<qint64>(op.beforeRevision)},
      {"afterRevision", static_cast<qint64>(op.afterRevision)},
      {"addressedIssueIds", toJsonStringArray(op.addressedIssueIds)},
      {"mappedCount", static_cast<qint64>(op.mappingSummary.mappedCount)},
      {"unmappedOldIds", toJsonStringArray(op.mappingSummary.unmappedOldIds)},
      {"confirmed", op.confirmed},
      {"succeeded", op.succeeded},
      {"resultSummary", QString::fromStdString(op.resultSummary)},
    });
  }
  const QByteArray bytes = QJsonDocument(QJsonObject{
    {"schema", "cceda.healing-history/0.1"},
    {"currentIndex", static_cast<qint64>(history.currentIndex)},
    {"operations", ops},
  }).toJson(QJsonDocument::Compact);
  if (bytes.size() > MaximumProjectJsonBytes) { return std::nullopt; }
  return bytes;
}

bool decodeHealingHistoryJson(const QByteArray& bytes, domain::HealingHistory& out)
{
  if (bytes == EmptyHealingHistory)
  {
    out = {};
    return true;
  }
  QJsonParseError err{};
  const auto doc = QJsonDocument::fromJson(bytes, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) { return false; }
  const auto root = doc.object();
  if (root.value("schema").toString() != "cceda.healing-history/0.1") { return false; }
  const auto opsVal = root.value("operations");
  if (!opsVal.isArray()) { return false; }
  const auto opsArray = opsVal.toArray();
  const qint64 index = root.value("currentIndex").toInteger(0);
  if (index < 0 || index > opsArray.size()) { return false; }

  domain::HealingHistory parsed;
  parsed.currentIndex = static_cast<std::size_t>(index);
  parsed.operations.reserve(static_cast<std::size_t>(opsArray.size()));
  std::unordered_set<std::string> seenIds;
  for (const auto& item : opsArray)
  {
    if (!item.isObject()) { return false; }
    const auto obj = item.toObject();
    const QString opId = obj.value("operationId").toString();
    const auto kind = parseActionKind(obj.value("actionKind").toString());
    const auto classification = parseClassification(obj.value("classification").toString());
    const auto beforeRev = jsonRevision(obj.value("beforeRevision"));
    const auto afterRev = jsonRevision(obj.value("afterRevision"));
    const qint64 mappedCount = obj.value("mappedCount").toInteger(-1);
    if (!validOperationId(opId) || !kind || !classification || !beforeRev || !afterRev
      || mappedCount < 0 || !obj.value("confirmed").isBool() || !obj.value("succeeded").isBool())
    {
      return false;
    }
    domain::HealingOperation op;
    op.operationId = opId.toStdString();
    if (!seenIds.insert(op.operationId).second) { return false; }
    op.actionKind = *kind;
    op.classification = *classification;
    op.beforeRevision = *beforeRev;
    op.afterRevision = *afterRev;
    op.mappingSummary.mappedCount = static_cast<std::size_t>(mappedCount);
    op.confirmed = obj.value("confirmed").toBool();
    op.succeeded = obj.value("succeeded").toBool();
    op.resultSummary = obj.value("resultSummary").toString().toStdString();
    if (!parseStringArray(obj.value("targetIds"), op.targetIds)
      || !parseStringArray(obj.value("addressedIssueIds"), op.addressedIssueIds)
      || !parseStringArray(obj.value("unmappedOldIds"), op.mappingSummary.unmappedOldIds))
    {
      return false;
    }
    parsed.operations.push_back(std::move(op));
  }
  out = std::move(parsed);
  return true;
}

QString solidStatusString(domain::SolidBrepCheckStatus status)
{
  using S = domain::SolidBrepCheckStatus;
  switch (status)
  {
  case S::Valid: return "valid";
  case S::Invalid: return "invalid";
  case S::TargetNotFound: return "target-not-found";
  case S::UnsupportedTarget: return "unsupported-target";
  case S::RevisionMismatch: return "revision-mismatch";
  case S::InvalidRequest: return "invalid-request";
  case S::CheckUnavailable:
  default: return "check-unavailable";
  }
}

std::optional<domain::SolidBrepCheckStatus> parseSolidStatus(const QString& s)
{
  using S = domain::SolidBrepCheckStatus;
  if (s == "valid") { return S::Valid; }
  if (s == "invalid") { return S::Invalid; }
  if (s == "target-not-found") { return S::TargetNotFound; }
  if (s == "unsupported-target") { return S::UnsupportedTarget; }
  if (s == "revision-mismatch") { return S::RevisionMismatch; }
  if (s == "invalid-request") { return S::InvalidRequest; }
  if (s == "check-unavailable") { return S::CheckUnavailable; }
  return std::nullopt;
}

QString issueCategoryString(domain::GeometryIssueCategory c)
{
  using C = domain::GeometryIssueCategory;
  switch (c)
  {
  case C::Validity: return "validity";
  case C::Topology: return "topology";
  case C::Tolerance: return "tolerance";
  case C::SmallFeature: return "small-feature";
  case C::Intersection: return "intersection";
  case C::Scale: return "scale";
  }
  return "validity";
}

std::optional<domain::GeometryIssueCategory> parseIssueCategory(const QString& s)
{
  using C = domain::GeometryIssueCategory;
  if (s == "validity") { return C::Validity; }
  if (s == "topology") { return C::Topology; }
  if (s == "tolerance") { return C::Tolerance; }
  if (s == "small-feature") { return C::SmallFeature; }
  if (s == "intersection") { return C::Intersection; }
  if (s == "scale") { return C::Scale; }
  return std::nullopt;
}

QString issueSeverityString(domain::GeometryIssueSeverity s)
{
  using S = domain::GeometryIssueSeverity;
  switch (s)
  {
  case S::Info: return "info";
  case S::Warning: return "warning";
  case S::Error: return "error";
  case S::Fatal: return "fatal";
  }
  return "error";
}

std::optional<domain::GeometryIssueSeverity> parseIssueSeverity(const QString& s)
{
  using S = domain::GeometryIssueSeverity;
  if (s == "info") { return S::Info; }
  if (s == "warning") { return S::Warning; }
  if (s == "error") { return S::Error; }
  if (s == "fatal") { return S::Fatal; }
  return std::nullopt;
}

QString issueRepairabilityString(domain::GeometryIssueRepairability r)
{
  using R = domain::GeometryIssueRepairability;
  switch (r)
  {
  case R::None: return "none";
  case R::SafeAutomatic: return "safe-automatic";
  case R::NeedsConfirmation: return "needs-confirmation";
  }
  return "none";
}

std::optional<domain::GeometryIssueRepairability> parseIssueRepairability(const QString& s)
{
  using R = domain::GeometryIssueRepairability;
  if (s == "none") { return R::None; }
  if (s == "safe-automatic") { return R::SafeAutomatic; }
  if (s == "needs-confirmation") { return R::NeedsConfirmation; }
  return std::nullopt;
}

QJsonObject encodeIssueJson(const domain::GeometryIssue& issue)
{
  QJsonObject obj{
    {"id", QString::fromStdString(issue.id)},
    {"code", QString::fromStdString(issue.code)},
    {"category", issueCategoryString(issue.category)},
    {"severity", issueSeverityString(issue.severity)},
    {"summaryKey", QString::fromStdString(issue.summaryKey)},
    {"repairability", issueRepairabilityString(issue.repairability)},
    {"targetId", QString::fromStdString(issue.targetId)},
    {"targetIds", toJsonStringArray(issue.targetIds)},
  };
  if (issue.measuredValue && std::isfinite(*issue.measuredValue))
  {
    obj.insert("measuredValue", *issue.measuredValue);
  }
  return obj;
}

std::optional<domain::GeometryIssue> decodeIssueJson(const QJsonObject& obj)
{
  const auto category = parseIssueCategory(obj.value("category").toString());
  const auto severity = parseIssueSeverity(obj.value("severity").toString());
  const auto repairability = parseIssueRepairability(obj.value("repairability").toString());
  if (!category || !severity || !repairability || !obj.value("code").isString())
  {
    return std::nullopt;
  }
  domain::GeometryIssue issue;
  issue.id = obj.value("id").toString().toStdString();
  issue.code = obj.value("code").toString().toStdString();
  issue.category = *category;
  issue.severity = *severity;
  issue.summaryKey = obj.value("summaryKey").toString().toStdString();
  issue.repairability = *repairability;
  issue.targetId = obj.value("targetId").toString().toStdString();
  if (obj.contains("targetIds") && !parseStringArray(obj.value("targetIds"), issue.targetIds))
  {
    return std::nullopt;
  }
  if (obj.contains("measuredValue"))
  {
    if (!obj.value("measuredValue").isDouble()) { return std::nullopt; }
    const double v = obj.value("measuredValue").toDouble();
    if (!std::isfinite(v)) { return std::nullopt; }
    issue.measuredValue = v;
  }
  return issue;
}

std::optional<QByteArray> encodeValidationReportJson(const domain::GeometryValidationReport& report)
{
  if (report.status != domain::GeometryValidationReportStatus::Completed
    || report.revision == 0 || report.revision > MaximumRevision)
  {
    return std::nullopt;
  }
  QJsonArray checks;
  for (const auto& check : report.solidChecks)
  {
    QJsonObject entry{
      {"targetId", QString::fromStdString(check.targetId)},
      {"status", solidStatusString(check.status)},
    };
    if (check.issue)
    {
      entry.insert("issue", encodeIssueJson(*check.issue));
    }
    checks.append(entry);
  }
  QJsonArray issues;
  for (const auto& issue : report.issues)
  {
    issues.append(encodeIssueJson(issue));
  }
  const QByteArray bytes = QJsonDocument(QJsonObject{
    {"schema", "cceda.geometry-report/0.1"},
    {"revision", static_cast<qint64>(report.revision)},
    {"solidChecks", checks},
    {"issues", issues},
  }).toJson(QJsonDocument::Compact);
  if (bytes.size() > MaximumProjectJsonBytes) { return std::nullopt; }
  return bytes;
}

std::optional<domain::GeometryValidationReport> decodeValidationReportJson(
  const QByteArray& bytes, domain::GeometryRevision expectedRevision)
{
  QJsonParseError err{};
  const auto doc = QJsonDocument::fromJson(bytes, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) { return std::nullopt; }
  const auto root = doc.object();
  if (root.value("schema").toString() != "cceda.geometry-report/0.1") { return std::nullopt; }
  const auto rev = jsonRevision(root.value("revision"));
  if (!rev || *rev != expectedRevision || !root.value("solidChecks").isArray()
    || !root.value("issues").isArray())
  {
    return std::nullopt;
  }
  domain::GeometryValidationReport report;
  report.revision = *rev;
  report.status = domain::GeometryValidationReportStatus::Completed;
  for (const auto& item : root.value("solidChecks").toArray())
  {
    if (!item.isObject()) { return std::nullopt; }
    const auto obj = item.toObject();
    const auto status = parseSolidStatus(obj.value("status").toString());
    if (!status || !obj.value("targetId").isString()) { return std::nullopt; }
    domain::SolidBrepCheckResult check{
      *rev, obj.value("targetId").toString().toStdString(), *status, std::nullopt};
    if (obj.contains("issue"))
    {
      if (!obj.value("issue").isObject()) { return std::nullopt; }
      check.issue = decodeIssueJson(obj.value("issue").toObject());
      if (!check.issue) { return std::nullopt; }
    }
    report.solidChecks.push_back(std::move(check));
  }
  for (const auto& item : root.value("issues").toArray())
  {
    if (!item.isObject()) { return std::nullopt; }
    auto issue = decodeIssueJson(item.toObject());
    if (!issue) { return std::nullopt; }
    report.issues.push_back(std::move(*issue));
  }
  return report;
}
}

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
  ProjectSource source{std::make_shared<QTemporaryDir>(), QFileInfo(path).fileName(), {}};
  const auto failed = [] {
    return ProjectImportResult{{false, {}, "GEOMETRY_SOURCE_COPY_FAILED",
      "The original STEP could not be retained for project saving."}, {}};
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
  auto result = geometry.importStep(nativePath(source.path()), source.name.toStdString());
  return {std::move(result), std::move(source)};
}

std::optional<ProjectSaveSnapshot> ProjectSaveSnapshot::capture(
  const domain::ProjectState& state, const ProjectIdentity& identity,
  const ProjectSource& source, const StoredMeshSettings& settings,
  domain::HealingHistory healingHistory,
  std::vector<geometry::HealingUndoSnapshot> healingSnapshots,
  std::optional<domain::GeometryValidationReport> validationReport,
  domain::MeshTaskHistory taskHistory,
  mesh_quality::MeshQualityColoringSelection qualityColoring)
{
  if (!state.isOwnerThread() || ((state.geometryRevision() > 0) != bool(source.workspace)))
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
    TaskHistoryPath, QualityColoringPath, SourcePath, XcafPath, MeshPath, QualityPath};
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
