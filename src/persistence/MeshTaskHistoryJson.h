#pragma once

#include "domain/MeshTaskHistory.h"

#include <QByteArray>
#include <optional>

namespace cceda::persistence
{
inline constexpr qsizetype MaximumMeshTaskHistoryJsonBytes = 512 * 1024;

enum class MeshTaskHistoryJsonError
{
  None,
  InputTooLarge,
  InvalidJson,
  InvalidStructure,
  UnsupportedSchema,
  InvalidHistory,
};

struct MeshTaskHistoryReadResult
{
  std::optional<domain::MeshTaskHistory> history;
  MeshTaskHistoryJsonError error = MeshTaskHistoryJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return history.has_value() && error == MeshTaskHistoryJsonError::None;
  }
};

struct MeshTaskHistoryWriteResult
{
  QByteArray bytes;
  MeshTaskHistoryJsonError error = MeshTaskHistoryJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return !bytes.isEmpty() && error == MeshTaskHistoryJsonError::None;
  }
};

[[nodiscard]] MeshTaskHistoryWriteResult writeMeshTaskHistoryJson(
  const domain::MeshTaskHistory& history);
[[nodiscard]] MeshTaskHistoryReadResult readMeshTaskHistoryJson(
  const QByteArray& bytes);
}
