#include "persistence/QualityColoringJson.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QStringDecoder>

#include <cmath>
#include <initializer_list>

namespace cceda::persistence
{
namespace
{
bool hasExactKeys(
  const QJsonObject& object, std::initializer_list<const char*> names)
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

bool isExactNonNegativeInteger(const QJsonValue& value, double maximum)
{
  const double number = value.toDouble(-1.0);
  return value.isDouble() && std::isfinite(number)
    && number >= 0.0 && number <= maximum && std::floor(number) == number;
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
      if (escaped)
      {
        escaped = false;
      }
      else if (byte == '\\')
      {
        escaped = true;
      }
      else if (byte == '"')
      {
        quoted = false;
      }
      continue;
    }
    if (byte == '"')
    {
      quoted = true;
    }
    else if (byte == '{' || byte == '[')
    {
      if (++depth > 4)
      {
        return false;
      }
    }
    else if (byte == '}' || byte == ']')
    {
      --depth;
    }
    else if (byte == ':')
    {
      ++memberCount;
    }
  }
  return depth == 0 && !quoted;
}
}

QualityColoringWriteResult writeQualityColoringJson(
  const mesh_quality::MeshQualityColoringSelection& selection)
{
  if (!mesh_quality::isValidColoringSelection(selection))
  {
    return {{}, QualityColoringJsonError::InvalidSettings};
  }

  QString metricString = QStringLiteral("uniform");
  if (selection.metric.has_value())
  {
    const std::string_view id = mesh_quality::stableMetricId(*selection.metric);
    metricString = QString::fromUtf8(id.data(), static_cast<qsizetype>(id.size()));
  }

  const bool hasCustom = selection.customThresholds.has_value();
  QJsonValue customValue = QJsonValue::Null;
  if (hasCustom)
  {
    customValue = QJsonObject{
      {"warningBoundary", selection.customThresholds->warningBoundary},
      {"criticalBoundary", selection.customThresholds->criticalBoundary},
    };
  }

  const QJsonObject root{
    {"schema", QJsonObject{
      {"name", "cceda.mesh-quality-coloring"},
      {"major", 0},
      {"minor", 1},
    }},
    {"metric", metricString},
    {"presetId", QString::fromStdString(selection.presetId)},
    {"hasCustomThresholds", hasCustom},
    {"customThresholds", customValue},
  };
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (bytes.size() > MaximumQualityColoringJsonBytes)
  {
    return {{}, QualityColoringJsonError::InputTooLarge};
  }
  return {bytes, QualityColoringJsonError::None};
}

QualityColoringReadResult readQualityColoringJson(const QByteArray& bytes)
{
  const auto fail = [](QualityColoringJsonError error) {
    return QualityColoringReadResult{std::nullopt, error};
  };

  if (bytes.size() > MaximumQualityColoringJsonBytes)
  {
    return fail(QualityColoringJsonError::InputTooLarge);
  }
  QStringDecoder decoder(QStringDecoder::Utf8);
  const QString decoded = decoder.decode(bytes);
  (void)decoded;
  qsizetype memberCount = 0;
  if (decoder.hasError() || bytes.startsWith("\xEF\xBB\xBF")
      || !boundedStructure(bytes, memberCount))
  {
    return fail(QualityColoringJsonError::InvalidJson);
  }

  QJsonParseError parseError{};
  const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
  {
    return fail(QualityColoringJsonError::InvalidJson);
  }

  const QJsonObject root = document.object();
  if (!hasExactKeys(root,
        {"schema", "metric", "presetId", "hasCustomThresholds", "customThresholds"})
      || !root.value("schema").isObject())
  {
    return fail(QualityColoringJsonError::InvalidStructure);
  }
  const QJsonObject schema = root.value("schema").toObject();
  if (!hasExactKeys(schema, {"name", "major", "minor"}))
  {
    return fail(QualityColoringJsonError::InvalidStructure);
  }

  const QJsonValue hasCustomVal = root.value("hasCustomThresholds");
  const QJsonValue customVal = root.value("customThresholds");
  if (!hasCustomVal.isBool())
  {
    return fail(QualityColoringJsonError::InvalidStructure);
  }
  const bool hasCustom = hasCustomVal.toBool();
  qsizetype expectedMembers = root.size() + schema.size();
  if (hasCustom)
  {
    if (!customVal.isObject())
    {
      return fail(QualityColoringJsonError::InvalidStructure);
    }
    const QJsonObject customObj = customVal.toObject();
    if (!hasExactKeys(customObj, {"warningBoundary", "criticalBoundary"}))
    {
      return fail(QualityColoringJsonError::InvalidStructure);
    }
    expectedMembers += customObj.size();
  }
  else if (!customVal.isNull())
  {
    return fail(QualityColoringJsonError::InvalidStructure);
  }

  if (memberCount != expectedMembers)
  {
    return fail(QualityColoringJsonError::InvalidStructure);
  }

  if (!schema.value("name").isString()
      || schema.value("name").toString() != QLatin1String("cceda.mesh-quality-coloring")
      || !isExactNonNegativeInteger(schema.value("major"), 0.0)
      || !isExactNonNegativeInteger(schema.value("minor"), 1.0)
      || schema.value("minor").toDouble() != 1.0)
  {
    return fail(QualityColoringJsonError::UnsupportedSchema);
  }

  if (!root.value("metric").isString() || !root.value("presetId").isString())
  {
    return fail(QualityColoringJsonError::InvalidSettings);
  }

  mesh_quality::MeshQualityColoringSelection selection;
  const QString metricStr = root.value("metric").toString();
  if (metricStr != QLatin1String("uniform"))
  {
    const auto parsed = mesh_quality::parseStableMetricId(metricStr.toStdString());
    if (!parsed)
    {
      return fail(QualityColoringJsonError::InvalidSettings);
    }
    selection.metric = *parsed;
  }

  const QString presetStr = root.value("presetId").toString();
  if (presetStr.size() > 128)
  {
    return fail(QualityColoringJsonError::InvalidSettings);
  }
  selection.presetId = presetStr.toStdString();

  if (hasCustom)
  {
    const QJsonObject customObj = customVal.toObject();
    if (!customObj.value("warningBoundary").isDouble()
        || !customObj.value("criticalBoundary").isDouble())
    {
      return fail(QualityColoringJsonError::InvalidSettings);
    }
    selection.customThresholds = mesh_quality::MeshQualityThresholds{
      customObj.value("warningBoundary").toDouble(),
      customObj.value("criticalBoundary").toDouble(),
    };
  }

  if (!mesh_quality::isValidColoringSelection(selection))
  {
    return fail(QualityColoringJsonError::InvalidSettings);
  }
  return {std::move(selection), QualityColoringJsonError::None};
}
}
