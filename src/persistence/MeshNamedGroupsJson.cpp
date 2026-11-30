#include "persistence/MeshNamedGroupsJson.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringDecoder>

#include <cmath>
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

QString kindToString(domain::MeshNamedGroupKind kind)
{
  return kind == domain::MeshNamedGroupKind::Boundary
    ? QStringLiteral("boundary")
    : QStringLiteral("material");
}

std::optional<domain::MeshNamedGroupKind> parseKind(const QString& text)
{
  if (text == QLatin1String("material"))
  {
    return domain::MeshNamedGroupKind::Material;
  }
  if (text == QLatin1String("boundary"))
  {
    return domain::MeshNamedGroupKind::Boundary;
  }
  return std::nullopt;
}
} // namespace

MeshNamedGroupsWriteResult writeMeshNamedGroupsJson(
  const std::vector<domain::MeshNamedGroup>& groups)
{
  if (!domain::isValidMeshNamedGroupList(groups))
  {
    return {{}, MeshNamedGroupsJsonError::InvalidGroups};
  }

  const auto ordered = domain::canonicalizeMeshNamedGroups(groups);
  QJsonArray items;
  for (const auto& group : ordered)
  {
    QJsonArray targets;
    for (const auto& targetId : group.targetGeometryIds)
    {
      targets.append(QString::fromStdString(targetId));
    }
    items.append(QJsonObject{
      {"name", QString::fromStdString(group.name)},
      {"kind", kindToString(group.kind)},
      {"targetGeometryIds", targets},
    });
  }

  const QJsonObject root{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-named-groups"},
      {"major", 0},
      {"minor", 1},
    }},
    {"groups", items},
  };
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (bytes.size() > MaximumMeshNamedGroupsJsonBytes)
  {
    return {{}, MeshNamedGroupsJsonError::InputTooLarge};
  }
  return {bytes, MeshNamedGroupsJsonError::None};
}

MeshNamedGroupsReadResult readMeshNamedGroupsJson(const QByteArray& bytes)
{
  const auto fail = [](MeshNamedGroupsJsonError error) {
    return MeshNamedGroupsReadResult{{}, error};
  };
  if (bytes.size() > MaximumMeshNamedGroupsJsonBytes)
  {
    return fail(MeshNamedGroupsJsonError::InputTooLarge);
  }
  QStringDecoder decoder(QStringDecoder::Utf8);
  const QString decoded = decoder.decode(bytes);
  (void)decoded;
  qsizetype memberCount = 0;
  if (decoder.hasError() || bytes.startsWith("\xEF\xBB\xBF")
    || !boundedStructure(bytes, memberCount))
  {
    return fail(MeshNamedGroupsJsonError::InvalidJson);
  }

  QJsonParseError parseError{};
  const auto document = QJsonDocument::fromJson(bytes, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
  {
    return fail(MeshNamedGroupsJsonError::InvalidJson);
  }

  const auto root = document.object();
  const auto schema = root.value("schema").toObject();
  const auto groupsValue = root.value("groups");
  if (!keys(root, {"schema", "groups"})
    || !keys(schema, {"name", "major", "minor"})
    || !groupsValue.isArray())
  {
    return fail(MeshNamedGroupsJsonError::InvalidStructure);
  }

  if (schema.value("name").toString() != QLatin1String("cceda.mesh-named-groups")
    || !exactInteger(schema.value("major"), 0)
    || !exactInteger(schema.value("minor"), 1))
  {
    return fail(MeshNamedGroupsJsonError::UnsupportedSchema);
  }

  const auto array = groupsValue.toArray();
  if (static_cast<std::size_t>(array.size()) > domain::MaximumMeshNamedGroups)
  {
    return fail(MeshNamedGroupsJsonError::InvalidGroups);
  }

  qsizetype expectedMembers = root.size() + schema.size();
  std::vector<domain::MeshNamedGroup> groups;
  groups.reserve(static_cast<std::size_t>(array.size()));
  for (const auto& item : array)
  {
    if (!item.isObject())
    {
      return fail(MeshNamedGroupsJsonError::InvalidStructure);
    }
    const auto obj = item.toObject();
    if (!keys(obj, {"name", "kind", "targetGeometryIds"}))
    {
      return fail(MeshNamedGroupsJsonError::InvalidStructure);
    }
    expectedMembers += obj.size();

    if (!obj.value("name").isString()
      || !obj.value("kind").isString()
      || !obj.value("targetGeometryIds").isArray())
    {
      return fail(MeshNamedGroupsJsonError::InvalidGroups);
    }

    const auto kind = parseKind(obj.value("kind").toString());
    if (!kind)
    {
      return fail(MeshNamedGroupsJsonError::InvalidGroups);
    }

    const auto targetArray = obj.value("targetGeometryIds").toArray();
    if (targetArray.isEmpty()
      || static_cast<std::size_t>(targetArray.size())
        > domain::MaximumMeshNamedGroupTargetsPerGroup)
    {
      return fail(MeshNamedGroupsJsonError::InvalidGroups);
    }

    std::vector<std::string> targets;
    targets.reserve(static_cast<std::size_t>(targetArray.size()));
    for (const auto& targetValue : targetArray)
    {
      if (!targetValue.isString())
      {
        return fail(MeshNamedGroupsJsonError::InvalidGroups);
      }
      targets.push_back(targetValue.toString().toStdString());
    }

    domain::MeshNamedGroup group{
      obj.value("name").toString().toStdString(),
      *kind,
      std::move(targets),
    };
    if (!domain::isValidMeshNamedGroup(group))
    {
      return fail(MeshNamedGroupsJsonError::InvalidGroups);
    }
    groups.push_back(std::move(group));
  }

  if (memberCount != expectedMembers)
  {
    return fail(MeshNamedGroupsJsonError::InvalidStructure);
  }
  if (!domain::isValidMeshNamedGroupList(groups))
  {
    return fail(MeshNamedGroupsJsonError::InvalidGroups);
  }
  return {domain::canonicalizeMeshNamedGroups(std::move(groups)),
    MeshNamedGroupsJsonError::None};
}
}
