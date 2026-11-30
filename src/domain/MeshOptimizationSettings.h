#pragma once

#include "domain/MeshGenerationSettings.h"
#include "domain/Revisions.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cceda::domain
{
enum class MeshOptimizationMode : std::uint8_t
{
  Standard = 1,
  MultiPass = 2,
};

enum class MeshOptimizationBackend : std::uint8_t
{
  Gmsh = 1,
  Native = 2,
};

[[nodiscard]] inline bool isValidMeshOptimizationMode(
  MeshOptimizationMode mode) noexcept
{
  return mode == MeshOptimizationMode::Standard
    || mode == MeshOptimizationMode::MultiPass;
}

[[nodiscard]] inline bool isValidMeshOptimizationBackend(
  MeshOptimizationBackend backend) noexcept
{
  return backend == MeshOptimizationBackend::Gmsh
    || backend == MeshOptimizationBackend::Native;
}

struct MeshOptimizationRequest
{
  MeshRevision targetMeshRevision = 0;
  GeometryRevision sourceGeometryRevision = 0;
  MeshOptimizationMode mode = MeshOptimizationMode::Standard;
  std::uint32_t maximumThreads = 0;
  MeshOptimizationBackend backend = MeshOptimizationBackend::Gmsh;
};

[[nodiscard]] inline bool isValidMeshOptimizationRequest(
  const MeshOptimizationRequest& request) noexcept
{
  return request.targetMeshRevision > 0
    && request.sourceGeometryRevision > 0
    && isValidMeshOptimizationMode(request.mode)
    && request.maximumThreads <= MaximumMeshingThreads
    && isValidMeshOptimizationBackend(request.backend);
}

enum class MeshOptimizationMetric : std::uint8_t
{
  TriangleArea = 0,
  TriangleAspectRatio = 1,
  TriangleMinimumAngle = 2,
  TriangleMaximumAngle = 3,
  TriangleNormalConsistent = 4,
  TetrahedronSignedVolume = 5,
  TetrahedronAspectRatio = 6,
  TetrahedronMinimumDihedralAngle = 7,
  TetrahedronScaledJacobian = 8,
};

struct MeshOptimizationNumericMetricSummary
{
  MeshOptimizationMetric metric = MeshOptimizationMetric::TriangleArea;
  std::uint64_t sampleCount = 0;
  std::optional<double> minimum;
  std::optional<double> maximum;
  std::optional<double> mean;
};

struct MeshOptimizationQualitySummary
{
  MeshRevision meshRevision = 0;
  GeometryRevision sourceGeometryRevision = 0;
  bool validForCommit = false;
  std::uint64_t triangleCount = 0;
  std::uint64_t tetrahedronCount = 0;
  std::uint64_t totalIssueCount = 0;
  std::uint64_t normalInconsistentCount = 0;
  std::vector<MeshOptimizationNumericMetricSummary> numericSummaries;
};

struct MeshOptimizationResult
{
  MeshOptimizationRequest request;
  MeshOptimizationQualitySummary originalQuality;
  MeshOptimizationQualitySummary optimizedQuality;
  MeshRevision resultingMeshRevision = 0;
  bool rolledBack = false;
  std::string rollbackReason;
};

[[nodiscard]] inline bool isTriangleOptimizationMetric(
  MeshOptimizationMetric metric) noexcept
{
  return metric == MeshOptimizationMetric::TriangleArea
    || metric == MeshOptimizationMetric::TriangleAspectRatio
    || metric == MeshOptimizationMetric::TriangleMinimumAngle
    || metric == MeshOptimizationMetric::TriangleMaximumAngle
    || metric == MeshOptimizationMetric::TriangleNormalConsistent;
}

[[nodiscard]] inline bool isLowerBetterOptimizationMetric(
  MeshOptimizationMetric metric) noexcept
{
  return metric == MeshOptimizationMetric::TriangleAspectRatio
    || metric == MeshOptimizationMetric::TriangleMaximumAngle
    || metric == MeshOptimizationMetric::TetrahedronAspectRatio;
}

[[nodiscard]] inline std::optional<double> metricSummaryWorstValue(
  const MeshOptimizationNumericMetricSummary& summary) noexcept
{
  if (summary.sampleCount == 0)
  {
    return std::nullopt;
  }
  return isLowerBetterOptimizationMetric(summary.metric)
    ? summary.maximum
    : summary.minimum;
}

[[nodiscard]] inline bool isMetricWorstValueIssue(
  const MeshOptimizationNumericMetricSummary& summary) noexcept
{
  const std::optional<double> worst = metricSummaryWorstValue(summary);
  if (!worst.has_value() || !std::isfinite(*worst))
  {
    return true;
  }
  switch (summary.metric)
  {
    case MeshOptimizationMetric::TriangleArea:
      return *worst <= 0.0;
    case MeshOptimizationMetric::TriangleAspectRatio:
      return *worst <= 0.0 || *worst > 4.0;
    case MeshOptimizationMetric::TriangleMinimumAngle:
      return *worst < 20.0;
    case MeshOptimizationMetric::TriangleMaximumAngle:
      return *worst > 150.0;
    case MeshOptimizationMetric::TetrahedronSignedVolume:
      return *worst <= 0.0;
    case MeshOptimizationMetric::TetrahedronAspectRatio:
      return *worst <= 0.0 || *worst > 10.0;
    case MeshOptimizationMetric::TetrahedronMinimumDihedralAngle:
      return *worst < 5.0;
    case MeshOptimizationMetric::TetrahedronScaledJacobian:
      return *worst <= 0.0;
    case MeshOptimizationMetric::TriangleNormalConsistent:
      return true;
  }
  return true;
}

[[nodiscard]] inline bool isValidMeshOptimizationQualitySummary(
  const MeshOptimizationQualitySummary& summary) noexcept
{
  if (summary.sourceGeometryRevision == 0
    || summary.triangleCount == 0
    || summary.tetrahedronCount == 0
    || summary.normalInconsistentCount > summary.triangleCount
    || summary.numericSummaries.size() != 8)
  {
    return false;
  }

  std::array<bool, 9> seen{};
  for (const auto& entry : summary.numericSummaries)
  {
    if (entry.metric == MeshOptimizationMetric::TriangleNormalConsistent)
    {
      return false;
    }
    const auto index = static_cast<std::size_t>(entry.metric);
    if (index >= seen.size() || seen[index])
    {
      return false;
    }
    seen[index] = true;

    const std::uint64_t maximumSamples = isTriangleOptimizationMetric(entry.metric)
      ? summary.triangleCount
      : summary.tetrahedronCount;
    if (entry.sampleCount > maximumSamples)
    {
      return false;
    }
    if (entry.sampleCount == 0)
    {
      if (entry.minimum.has_value() || entry.maximum.has_value()
        || entry.mean.has_value())
      {
        return false;
      }
      continue;
    }
    if (!entry.minimum.has_value() || !entry.maximum.has_value()
      || !entry.mean.has_value()
      || !std::isfinite(*entry.minimum)
      || !std::isfinite(*entry.maximum)
      || !std::isfinite(*entry.mean)
      || *entry.minimum > *entry.mean
      || *entry.mean > *entry.maximum)
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline const MeshOptimizationNumericMetricSummary*
findOptimizationNumericSummary(
  const MeshOptimizationQualitySummary& summary,
  MeshOptimizationMetric metric) noexcept
{
  for (const auto& entry : summary.numericSummaries)
  {
    if (entry.metric == metric)
    {
      return &entry;
    }
  }
  return nullptr;
}

[[nodiscard]] inline bool isOptimizationMateriallyWorse(
  const MeshOptimizationQualitySummary& before,
  const MeshOptimizationQualitySummary& after) noexcept
{
  if (after.totalIssueCount > before.totalIssueCount)
  {
    return true;
  }
  if (before.normalInconsistentCount == 0 && after.normalInconsistentCount > 0)
  {
    return true;
  }
  for (const auto& beforeEntry : before.numericSummaries)
  {
    const auto* afterEntry = findOptimizationNumericSummary(
      after, beforeEntry.metric);
    if (afterEntry == nullptr)
    {
      return true;
    }
    if (!isMetricWorstValueIssue(beforeEntry)
      && isMetricWorstValueIssue(*afterEntry))
    {
      return true;
    }
  }
  return false;
}

[[nodiscard]] inline bool shouldRollBackMeshOptimization(
  const MeshOptimizationQualitySummary& before,
  const MeshOptimizationQualitySummary& after) noexcept
{
  return !after.validForCommit
    || !isValidMeshOptimizationQualitySummary(after)
    || isOptimizationMateriallyWorse(before, after);
}

[[nodiscard]] inline bool isValidMeshOptimizationResult(
  const MeshOptimizationResult& result) noexcept
{
  if (!isValidMeshOptimizationRequest(result.request)
    || !isValidMeshOptimizationQualitySummary(result.originalQuality)
    || result.originalQuality.meshRevision != result.request.targetMeshRevision
    || result.originalQuality.sourceGeometryRevision
      != result.request.sourceGeometryRevision)
  {
    return false;
  }

  if (result.rolledBack)
  {
    return result.resultingMeshRevision == result.request.targetMeshRevision
      && !result.rollbackReason.empty();
  }

  return result.resultingMeshRevision > result.request.targetMeshRevision
    && result.optimizedQuality.meshRevision == result.resultingMeshRevision
    && result.optimizedQuality.sourceGeometryRevision
      == result.request.sourceGeometryRevision
    && !shouldRollBackMeshOptimization(
      result.originalQuality, result.optimizedQuality)
    && result.rollbackReason.empty();
}
}
