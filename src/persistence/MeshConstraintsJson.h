#pragma once

#include "domain/MeshConstraint.h"

#include <QByteArray>

#include <optional>
#include <string>
#include <vector>

namespace cceda::persistence
{
inline constexpr qsizetype MaximumMeshConstraintsJsonBytes = 512 * 1024;

enum class MeshConstraintsJsonError
{
  None,
  InputTooLarge,
  InvalidJson,
  InvalidStructure,
  UnsupportedSchema,
  InvalidConstraints,
};

struct MeshConstraintsWriteResult
{
  QByteArray bytes;
  MeshConstraintsJsonError error = MeshConstraintsJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == MeshConstraintsJsonError::None && !bytes.isEmpty();
  }
};

struct MeshConstraintsReadResult
{
  std::optional<std::vector<domain::MeshConstraint>> constraints;
  MeshConstraintsJsonError error = MeshConstraintsJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == MeshConstraintsJsonError::None && constraints.has_value();
  }
};

[[nodiscard]] MeshConstraintsWriteResult writeMeshConstraintsJson(
  const std::vector<domain::MeshConstraint>& constraints);

[[nodiscard]] MeshConstraintsReadResult readMeshConstraintsJson(
  const QByteArray& bytes);

[[nodiscard]] std::string computeMeshConstraintsDigest(
  const std::vector<domain::MeshConstraint>& constraints);
}
