#include "persistence/ProjectPackageInternal.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::persistence::detail
{
namespace
{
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
  case HealingActionKind::RepairInvalidBrep: return "repair-invalid-brep";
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
  if (text == "repair-invalid-brep") { return HealingActionKind::RepairInvalidBrep; }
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
}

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

bool validOperationId(const QString& id)
{
  if (id.isEmpty() || id.size() > 64) { return false; }
  return std::all_of(id.cbegin(), id.cend(), [](QChar c) {
    const ushort u = c.unicode();
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z')
      || (u >= 'A' && u <= 'Z') || u == '-' || u == '_';
  });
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
    QJsonObject opObj{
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
    };
    if (!op.mappingSummary.unchangedOwnerIds.empty())
    {
      opObj.insert("unchangedOwnerIds", toJsonStringArray(op.mappingSummary.unchangedOwnerIds));
    }
    ops.append(std::move(opObj));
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
    op.mappingSummary.beforeRevision = *beforeRev;
    op.mappingSummary.afterRevision = *afterRev;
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
    if (obj.contains("unchangedOwnerIds")
      && !parseStringArray(obj.value("unchangedOwnerIds"), op.mappingSummary.unchangedOwnerIds))
    {
      return false;
    }
    parsed.operations.push_back(std::move(op));
  }
  out = std::move(parsed);
  return true;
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
