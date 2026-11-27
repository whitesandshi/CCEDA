#pragma once

#include "domain/MeshModel.h"
#include "meshing/GmshMsh41Reader.h"

#include <iosfwd>
#include <optional>
#include <string>

namespace cceda::meshing
{
struct GmshMsh41WriteResult
{
  std::optional<GmshMeshMapping> mapping;
  std::string detail;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return mapping.has_value();
  }
};

// Writes a validated neutral MeshModel as ASCII MSH 4.1 for Gmsh optimization,
// classifying boundary/surface nodes in dimension-2 entity blocks so Gmsh
// preserves surface boundaries while optimizing interior volume nodes.
[[nodiscard]] GmshMsh41WriteResult writeGmshMsh41ForOptimization(
  const domain::MeshModel& mesh,
  std::ostream& output);
}
