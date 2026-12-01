#pragma once

#include "mesh_quality/MeshQuality.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cceda::mesh_quality
{
// Thresholds are explicit policy input. The evaluator deliberately has no
// built-in warning values, so a color view cannot silently change quality
// semantics across releases.
struct MeshQualityThresholds
{
  double warningBoundary = 0.0;
  double criticalBoundary = 0.0;

  [[nodiscard]] bool operator==(const MeshQualityThresholds& other) const noexcept
  {
    return warningBoundary == other.warningBoundary
      && criticalBoundary == other.criticalBoundary;
  }

  [[nodiscard]] bool operator!=(const MeshQualityThresholds& other) const noexcept
  {
    return !(*this == other);
  }
};

struct MeshQualityColoringSelection
{
  std::optional<MeshQualityMetric> metric;
  std::string presetId;
  std::optional<MeshQualityThresholds> customThresholds;

  [[nodiscard]] bool isUniform() const noexcept
  {
    return !metric.has_value();
  }

  [[nodiscard]] bool operator==(
    const MeshQualityColoringSelection& other) const noexcept
  {
    return metric == other.metric
      && presetId == other.presetId
      && customThresholds == other.customThresholds;
  }

  [[nodiscard]] bool operator!=(
    const MeshQualityColoringSelection& other) const noexcept
  {
    return !(*this == other);
  }
};

struct MeshQualityThresholdEntry
{
  MeshQualityMetric metric = MeshQualityMetric::TriangleArea;
  MeshQualityThresholds thresholds;
};

struct MeshQualityThresholdProfile
{
  std::string id;
  std::vector<MeshQualityThresholdEntry> entries;
};

// Approved profiles are explicit, versioned policy choices for common
// surface-mesh review workflows. Scale-dependent area thresholds are omitted
// so the catalog remains valid across models with different units and sizes.
struct MeshQualityThresholdPreset
{
  std::string id;
  std::string displayName;
  MeshQualityThresholdProfile profile;
};

enum class MeshQualityBand
{
  Good,
  Warning,
  Critical,
  Unavailable,
};

struct MeshQualityColor
{
  std::uint8_t red = 0;
  std::uint8_t green = 0;
  std::uint8_t blue = 0;
};

struct MeshQualityBandCounts
{
  std::uint64_t goodCount = 0;
  std::uint64_t warningCount = 0;
  std::uint64_t criticalCount = 0;
  std::uint64_t unavailableCount = 0;
};

struct MeshQualityProfileViolationSummary
{
  std::string profileId;
  std::uint64_t warningElementCount = 0;
  std::uint64_t criticalElementCount = 0;
  std::uint64_t criticalTetrahedronCount = 0;
};

[[nodiscard]] bool validateThresholdProfile(
  const MeshQualityThresholdProfile& profile) noexcept;

[[nodiscard]] const std::vector<MeshQualityThresholdPreset>&
approvedThresholdProfiles() noexcept;

[[nodiscard]] std::optional<MeshQualityThresholdProfile>
findApprovedThresholdProfile(std::string_view id);

[[nodiscard]] std::optional<MeshQualityThresholds> thresholdFor(
  const MeshQualityThresholdProfile& profile,
  MeshQualityMetric metric) noexcept;

// Numeric metrics use the supplied direction-aware thresholds. Boolean
// metrics use true=Good and false=Critical. Positive-required metrics use a
// strictly positive finite value as Good. Missing or non-finite values are
// Unavailable so the caller can render them distinctly.
[[nodiscard]] MeshQualityBand classifyMetric(
  MeshQualityMetric metric,
  const std::optional<double>& numericValue,
  const std::optional<bool>& booleanValue,
  const MeshQualityThresholdProfile& profile) noexcept;

[[nodiscard]] MeshQualityBandCounts countMetricBands(
  const MeshQualityReport& report,
  MeshQualityMetric metric,
  const MeshQualityThresholdProfile& profile) noexcept;

// Evaluates all entries in a validated threshold profile over cached
// per-element metrics. Each element is counted at most once at its worst
// band across the profile's applicable metrics (Critical > Warning).
[[nodiscard]] MeshQualityProfileViolationSummary summarizeProfileViolations(
  const MeshQualityReport& report,
  const MeshQualityThresholdProfile& profile) noexcept;

[[nodiscard]] MeshQualityColor colorForBand(MeshQualityBand band) noexcept;

[[nodiscard]] std::optional<MeshQualityMetric> parseStableMetricId(
  std::string_view id) noexcept;

[[nodiscard]] bool isValidColoringSelection(
  const MeshQualityColoringSelection& selection) noexcept;
}
