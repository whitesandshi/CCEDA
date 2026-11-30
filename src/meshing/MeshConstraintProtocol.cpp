#include "meshing/MeshConstraintProtocol.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <initializer_list>
#include <optional>
#include <utility>

namespace cceda::meshing
{
namespace
{
bool hasExactKeys(const QJsonObject& object, std::initializer_list<const char*> names)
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

QString targetKindId(domain::MeshConstraintTargetKind kind)
{
  return kind == domain::MeshConstraintTargetKind::Face
    ? QStringLiteral("face")
    : QStringLiteral("solid");
}

std::optional<domain::MeshConstraintTargetKind> parseTargetKindId(const QString& text)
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

QJsonArray serializeMeshConstraintsArray(
  const std::vector<domain::MeshConstraint>& constraints)
{
  const auto canonical = domain::canonicalizeMeshConstraints(constraints);
  QJsonArray array;
  for (const auto& constraint : canonical)
  {
    array.append(QJsonObject{
      {"targetKind", targetKindId(constraint.targetKind)},
      {"targetGeometryId", QString::fromStdString(constraint.targetGeometryId)},
      {"targetSizeMm", constraint.targetSizeMm},
      {"transitionDistanceMm", constraint.transitionDistanceMm},
      {"enabled", constraint.enabled},
    });
  }
  return array;
}

bool parseMeshConstraintsArray(
  const QJsonValue& value,
  std::vector<domain::MeshConstraint>& out,
  QString& error)
{
  out.clear();
  if (!value.isArray())
  {
    error = QStringLiteral("localConstraints must be a JSON array");
    return false;
  }
  const QJsonArray array = value.toArray();
  if (static_cast<std::size_t>(array.size()) > domain::MaximumMeshConstraints)
  {
    error = QStringLiteral("localConstraints exceeds the maximum entry budget");
    return false;
  }
  std::vector<domain::MeshConstraint> parsed;
  parsed.reserve(static_cast<std::size_t>(array.size()));
  for (const QJsonValue& item : array)
  {
    if (!item.isObject())
    {
      error = QStringLiteral("Each local constraint entry must be a JSON object");
      return false;
    }
    const QJsonObject obj = item.toObject();
    if (!hasExactKeys(obj, {"targetKind", "targetGeometryId", "targetSizeMm",
        "transitionDistanceMm", "enabled"})
      || !obj.value("targetKind").isString()
      || !obj.value("targetGeometryId").isString()
      || !obj.value("targetSizeMm").isDouble()
      || !obj.value("transitionDistanceMm").isDouble()
      || !obj.value("enabled").isBool())
    {
      error = QStringLiteral("Local constraint entry has missing, unknown, or invalid fields");
      return false;
    }
    const auto kind = parseTargetKindId(obj.value("targetKind").toString());
    if (!kind)
    {
      error = QStringLiteral("Local constraint targetKind must be 'solid' or 'face'");
      return false;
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
      error = QStringLiteral("Local constraint values are outside protocol limits");
      return false;
    }
    parsed.push_back(std::move(constraint));
  }
  if (!domain::isValidMeshConstraintList(parsed))
  {
    error = QStringLiteral("Local constraint list contains duplicate targets or exceeds limits");
    return false;
  }
  out = domain::canonicalizeMeshConstraints(std::move(parsed));
  return true;
}

QString meshConstraintsProtocolSha256(
  const std::vector<domain::MeshConstraint>& constraints)
{
  const QByteArray bytes =
    QJsonDocument(serializeMeshConstraintsArray(constraints))
      .toJson(QJsonDocument::Compact);
  return QString::fromLatin1(
    QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}
}
