#pragma once

#include "domain/MeshNamedGroup.h"

#include <QByteArray>

#include <optional>
#include <vector>

namespace cceda::persistence
{
inline constexpr qsizetype MaximumMeshNamedGroupsJsonBytes = 1024 * 1024;

enum class MeshNamedGroupsJsonError
{
  None,
  InputTooLarge,
  InvalidJson,
  InvalidStructure,
  UnsupportedSchema,
  InvalidGroups,
};

struct MeshNamedGroupsWriteResult
{
  QByteArray bytes;
  MeshNamedGroupsJsonError error = MeshNamedGroupsJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == MeshNamedGroupsJsonError::None && !bytes.isEmpty();
  }
};

struct MeshNamedGroupsReadResult
{
  std::optional<std::vector<domain::MeshNamedGroup>> groups;
  MeshNamedGroupsJsonError error = MeshNamedGroupsJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == MeshNamedGroupsJsonError::None && groups.has_value();
  }
};

[[nodiscard]] MeshNamedGroupsWriteResult writeMeshNamedGroupsJson(
  const std::vector<domain::MeshNamedGroup>& groups);

[[nodiscard]] MeshNamedGroupsReadResult readMeshNamedGroupsJson(
  const QByteArray& bytes);
}
