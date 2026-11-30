#pragma once

#include "domain/MeshConstraint.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QString>

#include <vector>

namespace cceda::meshing
{
[[nodiscard]] QJsonArray serializeMeshConstraintsArray(
  const std::vector<domain::MeshConstraint>& constraints);

[[nodiscard]] bool parseMeshConstraintsArray(
  const QJsonValue& value,
  std::vector<domain::MeshConstraint>& out,
  QString& error);

[[nodiscard]] QString meshConstraintsProtocolSha256(
  const std::vector<domain::MeshConstraint>& constraints);
}
