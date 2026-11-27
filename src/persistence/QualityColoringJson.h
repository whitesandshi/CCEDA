#pragma once

#include "mesh_quality/MeshQualityColoring.h"

#include <QByteArray>
#include <optional>

namespace cceda::persistence
{
inline constexpr qsizetype MaximumQualityColoringJsonBytes = 16 * 1024;

enum class QualityColoringJsonError
{
  None,
  InputTooLarge,
  InvalidJson,
  InvalidStructure,
  UnsupportedSchema,
  InvalidSettings,
};

struct QualityColoringWriteResult
{
  QByteArray bytes;
  QualityColoringJsonError error = QualityColoringJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == QualityColoringJsonError::None && !bytes.isEmpty();
  }
};

struct QualityColoringReadResult
{
  std::optional<mesh_quality::MeshQualityColoringSelection> selection;
  QualityColoringJsonError error = QualityColoringJsonError::None;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == QualityColoringJsonError::None && selection.has_value();
  }
};

[[nodiscard]] QualityColoringWriteResult writeQualityColoringJson(
  const mesh_quality::MeshQualityColoringSelection& selection);

[[nodiscard]] QualityColoringReadResult readQualityColoringJson(
  const QByteArray& bytes);
}
