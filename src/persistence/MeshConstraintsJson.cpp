#include "persistence/MeshConstraintsJson.h"

#include <QCryptographicHash>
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

bool exactInteger(const QJsonValue& value, int expected)
{
  const double number = value.toDouble(-1.0);
  return value.isDouble() && std::isfinite(number)
    && std::floor(number) == number && static_cast<int>(number) == expected;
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

QString targetKindToString(domain::MeshConstraintTargetKind kind)
{
  return kind == domain::MeshConstraintTargetKind::Face
    ? QStringLiteral("face")
    : QStringLiteral("solid");
}

std::optional<domain::MeshConstraintTargetKind> parseTargetKind(const QString& text)
{
  if (text == QLatin1String("solid"))
  {
    return domain::MeshConstraintTargetKind::Solid;
  }
  if (text == QLatin1String("face"))
  {
    return domain::MeshConstraintTargetKind::Face;
  }
  return std::nullopt;
}
} // namespace

MeshConstraintsWriteResult writeMeshConstraintsJson(
  const std::vector<domain::MeshConstraint>& constraints)
{
  if (!domain::isValidMeshConstraintList(constraints))
  {
    return {{}, MeshConstraintsJsonError::InvalidConstraints};
  }

  const auto ordered = domain::canonicalizeMeshConstraints(constraints);
  QJsonArray items;
  for (const auto& constraint : ordered)
  {
    items.append(QJsonObject{
      {"targetKind", targetKindToString(constraint.targetKind)},
      {"targetGeometryId", QString::fromStdString(constraint.targetGeometryId)},
      {"targetSizeMm", constraint.targetSizeMm},
      {"transitionDistanceMm", constraint.transitionDistanceMm},
      {"enabled", constraint.enabled},
    });
  }

  const QJsonObject root{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-constraints"},
      {"major", 0},
      {"minor", 1},
    }},
    {"canonicalUnit", "mm"},
    {"constraints", items},
  };
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (bytes.size() > MaximumMeshConstraintsJsonBytes)
  {
    return {{}, MeshConstraintsJsonError::InputTooLarge};
  }
  return {bytes, MeshConstraintsJsonError::None};
}

MeshConstraintsReadResult readMeshConstraintsJson(const QByteArray& bytes)
{
  const auto fail = [](MeshConstraintsJsonError error) {
    return MeshConstraintsReadResult{{}, error};
  };
  if (bytes.size() > MaximumMeshConstraintsJsonBytes)
  {
    return fail(MeshConstraintsJsonError::InputTooLarge);
  }
  QStringDecoder decoder(QStringDecoder::Utf8);
  const QString decoded = decoder.decode(bytes);
  (void)decoded;
  qsizetype memberCount = 0;
  if (decoder.hasError() || bytes.startsWith("\xEF\xBB\xBF")
    || !boundedStructure(bytes, memberCount))
  {
    return fail(MeshConstraintsJsonError::InvalidJson);
  }

  QJsonParseError parseError{};
  const auto document = QJsonDocument::fromJson(bytes, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
  {
    return fail(MeshConstraintsJsonError::InvalidJson);
  }

  const auto root = document.object();
  const auto schema = root.value("schema").toObject();
  const auto constraintsValue = root.value("constraints");
  if (!keys(root, {"schema", "canonicalUnit", "constraints"})
    || !keys(schema, {"name", "major", "minor"})
    || !constraintsValue.isArray())
  {
    return fail(MeshConstraintsJsonError::InvalidStructure);
  }

  if (schema.value("name").toString() != QLatin1String("cceda.mesh-constraints")
    || !exactInteger(schema.value("major"), 0)
    || !exactInteger(schema.value("minor"), 1))
  {
    return fail(MeshConstraintsJsonError::UnsupportedSchema);
  }

  if (root.value("canonicalUnit").toString() != QLatin1String("mm"))
  {
    return fail(MeshConstraintsJsonError::InvalidConstraints);
  }

  const auto array = constraintsValue.toArray();
  if (static_cast<std::size_t>(array.size()) > domain::MaximumMeshConstraints)
  {
    return fail(MeshConstraintsJsonError::InvalidConstraints);
  }

  qsizetype expectedMembers = root.size() + schema.size();
  std::vector<domain::MeshConstraint> constraints;
  constraints.reserve(static_cast<std::size_t>(array.size()));
  for (const auto& item : array)
  {
    if (!item.isObject())
    {
      return fail(MeshConstraintsJsonError::InvalidStructure);
    }
    const auto obj = item.toObject();
    if (!keys(obj, {"targetKind", "targetGeometryId", "targetSizeMm",
        "transitionDistanceMm", "enabled"}))
    {
      return fail(MeshConstraintsJsonError::InvalidStructure);
    }
    expectedMembers += obj.size();

    if (!obj.value("targetKind").isString()
      || !obj.value("targetGeometryId").isString()
      || !obj.value("targetSizeMm").isDouble()
      || !obj.value("transitionDistanceMm").isDouble()
      || !obj.value("enabled").isBool())
    {
      return fail(MeshConstraintsJsonError::InvalidConstraints);
    }
    const auto kind = parseTargetKind(obj.value("targetKind").toString());
    if (!kind)
    {
      return fail(MeshConstraintsJsonError::InvalidConstraints);
    }

    domain::MeshConstraint constraint{
      *kind,
      obj.value("targetGeometryId").toString().toStdString(),
      obj.value("targetSizeMm").toDouble(),
      obj.value("transitionDistanceMm").toDouble(),
      obj.value("enabled").toBool(),
    };
    if (!domain::isValidMeshConstraint(constraint))
    {
      return fail(MeshConstraintsJsonError::InvalidConstraints);
    }
    constraints.push_back(std::move(constraint));
  }

  if (memberCount != expectedMembers)
  {
    return fail(MeshConstraintsJsonError::InvalidStructure);
  }
  if (!domain::isValidMeshConstraintList(constraints))
  {
    return fail(MeshConstraintsJsonError::InvalidConstraints);
  }
  return {domain::canonicalizeMeshConstraints(std::move(constraints)),
    MeshConstraintsJsonError::None};
}

std::string computeMeshConstraintsDigest(
  const std::vector<domain::MeshConstraint>& constraints)
{
  const auto encoded = writeMeshConstraintsJson(constraints);
  if (!encoded.succeeded())
  {
    return {};
  }
  return QCryptographicHash::hash(encoded.bytes, QCryptographicHash::Sha256)
    .toHex().toStdString();
}
}
