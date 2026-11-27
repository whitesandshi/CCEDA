#include "persistence/MeshTaskHistoryJson.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringDecoder>

#include <cmath>
#include <cstdint>
#include <initializer_list>

namespace cceda::persistence
{
namespace
{
constexpr std::uint64_t MaximumSafeJsonInteger = (1ULL << 53) - 1;

bool keys(const QJsonObject& object, std::initializer_list<const char*> names)
{
  if (object.size() != static_cast<qsizetype>(names.size()))
  {
    return false;
  }
  for (const char* name : names)
  {
    if (!object.contains(QLatin1String(name)))
    {
      return false;
    }
  }
  return true;
}

bool safeInteger(const QJsonValue& value, std::uint64_t maximum, std::uint64_t& out)
{
  const double number = value.toDouble(-1.0);
  if (!value.isDouble() || !std::isfinite(number)
    || number < 0.0 || std::floor(number) != number
    || number > static_cast<double>(MaximumSafeJsonInteger))
  {
    return false;
  }
  const auto integerValue = static_cast<std::uint64_t>(number);
  if (integerValue > maximum)
  {
    return false;
  }
  out = integerValue;
  return true;
}

bool validIsoUtcTimestamp(const QString& text)
{
  if (text.isEmpty() || text.size() > static_cast<qsizetype>(domain::MaximumMeshJobTimestampLength)
    || !text.endsWith(QLatin1Char('Z')))
  {
    return false;
  }
  const QDateTime dt = QDateTime::fromString(text, Qt::ISODateWithMs);
  return dt.isValid() && dt.timeSpec() == Qt::UTC;
}

bool boundedStructure(const QByteArray& bytes, qsizetype& memberCount)
{
  int depth = 0;
  bool quoted = false;
  bool escaped = false;
  for (const char byte : bytes)
  {
    if (quoted)
    {
      if (escaped) { escaped = false; }
      else if (byte == '\\') { escaped = true; }
      else if (byte == '"') { quoted = false; }
      continue;
    }
    if (byte == '"') { quoted = true; }
    else if (byte == '{' || byte == '[')
    {
      if (++depth > 4) { return false; }
    }
    else if (byte == '}' || byte == ']') { --depth; }
    else if (byte == ':') { ++memberCount; }
  }
  return depth == 0 && !quoted;
}

QString kindToString(domain::MeshJobKind kind)
{
  return kind == domain::MeshJobKind::Optimize
    ? QStringLiteral("optimize") : QStringLiteral("generate");
}

std::optional<domain::MeshJobKind> parseKind(const QString& text)
{
  if (text == QLatin1String("generate")) { return domain::MeshJobKind::Generate; }
  if (text == QLatin1String("optimize")) { return domain::MeshJobKind::Optimize; }
  return std::nullopt;
}

QString outcomeToString(domain::MeshJobOutcome outcome)
{
  switch (outcome)
  {
  case domain::MeshJobOutcome::Succeeded: return QStringLiteral("succeeded");
  case domain::MeshJobOutcome::RolledBack: return QStringLiteral("rolled-back");
  case domain::MeshJobOutcome::Cancelled: return QStringLiteral("cancelled");
  case domain::MeshJobOutcome::Failed: return QStringLiteral("failed");
  case domain::MeshJobOutcome::WorkerLost: return QStringLiteral("worker-lost");
  }
  return QStringLiteral("failed");
}

std::optional<domain::MeshJobOutcome> parseOutcome(const QString& text)
{
  if (text == QLatin1String("succeeded")) { return domain::MeshJobOutcome::Succeeded; }
  if (text == QLatin1String("rolled-back")) { return domain::MeshJobOutcome::RolledBack; }
  if (text == QLatin1String("cancelled")) { return domain::MeshJobOutcome::Cancelled; }
  if (text == QLatin1String("failed")) { return domain::MeshJobOutcome::Failed; }
  if (text == QLatin1String("worker-lost")) { return domain::MeshJobOutcome::WorkerLost; }
  return std::nullopt;
}
}

MeshTaskHistoryWriteResult writeMeshTaskHistoryJson(
  const domain::MeshTaskHistory& history)
{
  if (!domain::isValidMeshTaskHistory(history))
  {
    return {{}, MeshTaskHistoryJsonError::InvalidHistory};
  }

  QJsonArray entries;
  for (const auto& entry : history.entries)
  {
    const QString startedAt = QString::fromStdString(entry.startedAtUtc);
    const QString finishedAt = QString::fromStdString(entry.finishedAtUtc);
    if (!validIsoUtcTimestamp(startedAt) || !validIsoUtcTimestamp(finishedAt)
      || entry.sourceGeometryRevision > MaximumSafeJsonInteger
      || entry.resultingMeshRevision > MaximumSafeJsonInteger
      || entry.nodeCount > MaximumSafeJsonInteger
      || entry.triangleCount > MaximumSafeJsonInteger
      || entry.tetrahedronCount > MaximumSafeJsonInteger
      || entry.elapsedMilliseconds > MaximumSafeJsonInteger
      || entry.peakWorkingSetBytes > MaximumSafeJsonInteger)
    {
      return {{}, MeshTaskHistoryJsonError::InvalidHistory};
    }

    entries.append(QJsonObject{
      {"jobId", QString::fromStdString(entry.jobId)},
      {"kind", kindToString(entry.kind)},
      {"startedAtUtc", startedAt},
      {"finishedAtUtc", finishedAt},
      {"sourceGeometryRevision", static_cast<qint64>(entry.sourceGeometryRevision)},
      {"resultingMeshRevision", static_cast<qint64>(entry.resultingMeshRevision)},
      {"outcome", outcomeToString(entry.outcome)},
      {"settingsDigest", QString::fromStdString(entry.settingsDigest)},
      {"attemptCount", static_cast<qint64>(entry.attemptCount)},
      {"nodeCount", static_cast<qint64>(entry.nodeCount)},
      {"triangleCount", static_cast<qint64>(entry.triangleCount)},
      {"tetrahedronCount", static_cast<qint64>(entry.tetrahedronCount)},
      {"elapsedMilliseconds", static_cast<qint64>(entry.elapsedMilliseconds)},
      {"peakWorkingSetBytes", static_cast<qint64>(entry.peakWorkingSetBytes)},
      {"errorCode", QString::fromStdString(entry.errorCode)},
    });
  }

  const QJsonObject root{
    {"schema", QJsonObject{{"name", "cceda.mesh-task-history"}, {"major", 0}, {"minor", 1}}},
    {"entries", entries},
  };
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (bytes.size() > MaximumMeshTaskHistoryJsonBytes)
  {
    return {{}, MeshTaskHistoryJsonError::InputTooLarge};
  }
  return {bytes, MeshTaskHistoryJsonError::None};
}

MeshTaskHistoryReadResult readMeshTaskHistoryJson(const QByteArray& bytes)
{
  const auto fail = [](MeshTaskHistoryJsonError error) {
    return MeshTaskHistoryReadResult{{}, error};
  };
  if (bytes.size() > MaximumMeshTaskHistoryJsonBytes)
  {
    return fail(MeshTaskHistoryJsonError::InputTooLarge);
  }
  QStringDecoder decoder(QStringDecoder::Utf8);
  const QString decoded = decoder.decode(bytes);
  (void)decoded;
  qsizetype memberCount = 0;
  if (decoder.hasError() || bytes.startsWith("\xEF\xBB\xBF")
    || !boundedStructure(bytes, memberCount))
  {
    return fail(MeshTaskHistoryJsonError::InvalidJson);
  }
  QJsonParseError parseError{};
  const auto document = QJsonDocument::fromJson(bytes, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
  {
    return fail(MeshTaskHistoryJsonError::InvalidJson);
  }

  const auto root = document.object();
  const auto schema = root.value("schema").toObject();
  const auto entriesValue = root.value("entries");
  if (!keys(root, {"schema", "entries"})
    || !keys(schema, {"name", "major", "minor"})
    || !entriesValue.isArray())
  {
    return fail(MeshTaskHistoryJsonError::InvalidStructure);
  }

  std::uint64_t major = 0;
  std::uint64_t minor = 0;
  if (schema.value("name").toString() != QLatin1String("cceda.mesh-task-history")
    || !safeInteger(schema.value("major"), 0, major)
    || !safeInteger(schema.value("minor"), 1, minor)
    || minor != 1)
  {
    return fail(MeshTaskHistoryJsonError::UnsupportedSchema);
  }

  const auto entriesArray = entriesValue.toArray();
  if (static_cast<std::size_t>(entriesArray.size()) > domain::MaximumMeshTaskHistoryEntries)
  {
    return fail(MeshTaskHistoryJsonError::InvalidHistory);
  }

  qsizetype expectedMembers = root.size() + schema.size();
  domain::MeshTaskHistory history;
  history.entries.reserve(static_cast<std::size_t>(entriesArray.size()));
  for (const auto& item : entriesArray)
  {
    if (!item.isObject())
    {
      return fail(MeshTaskHistoryJsonError::InvalidStructure);
    }
    const auto obj = item.toObject();
    if (!keys(obj, {
      "jobId", "kind", "startedAtUtc", "finishedAtUtc",
      "sourceGeometryRevision", "resultingMeshRevision", "outcome",
      "settingsDigest", "attemptCount", "nodeCount", "triangleCount",
      "tetrahedronCount", "elapsedMilliseconds", "peakWorkingSetBytes",
      "errorCode"}))
    {
      return fail(MeshTaskHistoryJsonError::InvalidStructure);
    }
    expectedMembers += obj.size();

    if (!obj.value("jobId").isString() || !obj.value("kind").isString()
      || !obj.value("startedAtUtc").isString() || !obj.value("finishedAtUtc").isString()
      || !obj.value("outcome").isString() || !obj.value("settingsDigest").isString()
      || !obj.value("errorCode").isString())
    {
      return fail(MeshTaskHistoryJsonError::InvalidHistory);
    }

    const auto kind = parseKind(obj.value("kind").toString());
    const auto outcome = parseOutcome(obj.value("outcome").toString());
    const QString startedAt = obj.value("startedAtUtc").toString();
    const QString finishedAt = obj.value("finishedAtUtc").toString();
    std::uint64_t sourceRev = 0;
    std::uint64_t meshRev = 0;
    std::uint64_t attempts = 0;
    std::uint64_t nodes = 0;
    std::uint64_t triangles = 0;
    std::uint64_t tets = 0;
    std::uint64_t elapsed = 0;
    std::uint64_t peakMem = 0;
    if (!kind || !outcome
      || !validIsoUtcTimestamp(startedAt) || !validIsoUtcTimestamp(finishedAt)
      || !safeInteger(obj.value("sourceGeometryRevision"), MaximumSafeJsonInteger, sourceRev)
      || !safeInteger(obj.value("resultingMeshRevision"), MaximumSafeJsonInteger, meshRev)
      || !safeInteger(obj.value("attemptCount"), domain::MaximumRecordedMeshJobAttempts, attempts)
      || !safeInteger(obj.value("nodeCount"), MaximumSafeJsonInteger, nodes)
      || !safeInteger(obj.value("triangleCount"), MaximumSafeJsonInteger, triangles)
      || !safeInteger(obj.value("tetrahedronCount"), MaximumSafeJsonInteger, tets)
      || !safeInteger(obj.value("elapsedMilliseconds"), MaximumSafeJsonInteger, elapsed)
      || !safeInteger(obj.value("peakWorkingSetBytes"), MaximumSafeJsonInteger, peakMem))
    {
      return fail(MeshTaskHistoryJsonError::InvalidHistory);
    }

    domain::MeshJobSummary summary;
    summary.jobId = obj.value("jobId").toString().toStdString();
    summary.kind = *kind;
    summary.startedAtUtc = startedAt.toStdString();
    summary.finishedAtUtc = finishedAt.toStdString();
    summary.sourceGeometryRevision = sourceRev;
    summary.resultingMeshRevision = meshRev;
    summary.outcome = *outcome;
    summary.settingsDigest = obj.value("settingsDigest").toString().toStdString();
    summary.attemptCount = static_cast<std::uint32_t>(attempts);
    summary.nodeCount = nodes;
    summary.triangleCount = triangles;
    summary.tetrahedronCount = tets;
    summary.elapsedMilliseconds = elapsed;
    summary.peakWorkingSetBytes = peakMem;
    summary.errorCode = obj.value("errorCode").toString().toStdString();
    if (!domain::isValidMeshJobSummary(summary))
    {
      return fail(MeshTaskHistoryJsonError::InvalidHistory);
    }
    history.entries.push_back(std::move(summary));
  }

  if (memberCount != expectedMembers)
  {
    return fail(MeshTaskHistoryJsonError::InvalidStructure);
  }
  return {std::move(history), MeshTaskHistoryJsonError::None};
}
}
