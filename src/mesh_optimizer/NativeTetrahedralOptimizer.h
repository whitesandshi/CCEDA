#pragma once

#include "domain/MeshModel.h"

#include <cstdint>
#include <functional>
#include <string>

namespace cceda::mesh_optimizer
{
struct NativeOptimizationOptions
{
  std::uint32_t passCount = 2;
  bool enableSmoothing = true;
  bool enableTopologicalFlips = true;
  double minImprovementTolerance = 1e-4;
};

struct NativeOptimizationStats
{
  std::uint64_t passesExecuted = 0;
  std::uint64_t nodesSmoothed = 0;
  std::uint64_t flips23Applied = 0;
  std::uint64_t flips32Applied = 0;
  bool cancelled = false;
};

struct NativeOptimizationResult
{
  bool succeeded = false;
  std::string errorDetail;
  domain::MeshModel mesh;
  NativeOptimizationStats stats;
};

using CancellationCallback = std::function<bool()>;

[[nodiscard]] NativeOptimizationResult optimizeTetrahedralMesh(
  const domain::MeshModel& input,
  const NativeOptimizationOptions& options = {},
  const CancellationCallback& isCancelled = {});
}
