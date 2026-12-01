#include "mesh_quality/MeshQualityColoring.h"

#include <cmath>
#include <string_view>

namespace cceda::mesh_quality
{
namespace
{
bool hasThresholdsForDirection(
  MeshQualityDirection direction,
  const MeshQualityThresholds& thresholds) noexcept
{
  if (!std::isfinite(thresholds.warningBoundary)
      || !std::isfinite(thresholds.criticalBoundary))
  {
    return false;
  }

  switch (direction)
  {
    case MeshQualityDirection::HigherIsBetter:
      return thresholds.criticalBoundary < thresholds.warningBoundary;
    case MeshQualityDirection::LowerIsBetter:
      return thresholds.warningBoundary < thresholds.criticalBoundary;
    case MeshQualityDirection::PositiveRequired:
    case MeshQualityDirection::TrueRequired:
      return true;
  }
  return false;
}
}

const std::vector<MeshQualityThresholdPreset>&
approvedThresholdProfiles() noexcept
{
  static const std::vector<MeshQualityThresholdPreset> presets{
    {
      "surface-balanced/1",
      "Surface balanced",
      {
        "surface-balanced/1",
        {
          {MeshQualityMetric::TriangleAspectRatio, {2.0, 4.0}},
          {MeshQualityMetric::TriangleMinimumAngle, {30.0, 20.0}},
          {MeshQualityMetric::TriangleMaximumAngle, {120.0, 150.0}},
        },
      },
    },
    {
      "surface-strict/1",
      "Surface strict",
      {
        "surface-strict/1",
        {
          {MeshQualityMetric::TriangleAspectRatio, {1.5, 2.5}},
          {MeshQualityMetric::TriangleMinimumAngle, {40.0, 30.0}},
          {MeshQualityMetric::TriangleMaximumAngle, {100.0, 120.0}},
        },
      },
    },
    {
      "volume-balanced/1",
      "Volume balanced",
      {
        "volume-balanced/1",
        {
          {MeshQualityMetric::TetrahedronAspectRatio, {3.0, 6.0}},
          {MeshQualityMetric::TetrahedronMinimumDihedralAngle, {15.0, 5.0}},
          {MeshQualityMetric::TetrahedronScaledJacobian, {0.3, 0.1}},
        },
      },
    },
    {
      "volume-strict/1",
      "Volume strict",
      {
        "volume-strict/1",
        {
          {MeshQualityMetric::TetrahedronAspectRatio, {2.0, 4.0}},
          {MeshQualityMetric::TetrahedronMinimumDihedralAngle, {25.0, 15.0}},
          {MeshQualityMetric::TetrahedronScaledJacobian, {0.5, 0.25}},
        },
      },
    },
  };
  return presets;
}

std::optional<MeshQualityThresholdProfile>
findApprovedThresholdProfile(std::string_view id)
{
  for (const MeshQualityThresholdPreset& preset : approvedThresholdProfiles())
  {
    if (preset.id == id)
    {
      return preset.profile;
    }
  }
  return std::nullopt;
}

bool validateThresholdProfile(
  const MeshQualityThresholdProfile& profile) noexcept
{
  if (profile.id.empty())
  {
    return false;
  }

  for (std::size_t index = 0; index < profile.entries.size(); ++index)
  {
    const MeshQualityThresholdEntry& entry = profile.entries.at(index);
    if (stableMetricId(entry.metric).empty())
    {
      return false;
    }
    const MeshQualityDirection direction = metricDirection(entry.metric);
    if (!hasThresholdsForDirection(direction, entry.thresholds))
    {
      return false;
    }
    for (std::size_t previous = 0; previous < index; ++previous)
    {
      if (profile.entries.at(previous).metric == entry.metric)
      {
        return false;
      }
    }
  }
  return true;
}

std::optional<MeshQualityThresholds> thresholdFor(
  const MeshQualityThresholdProfile& profile,
  MeshQualityMetric metric) noexcept
{
  for (const MeshQualityThresholdEntry& entry : profile.entries)
  {
    if (entry.metric == metric)
    {
      return entry.thresholds;
    }
  }
  return std::nullopt;
}

MeshQualityBand classifyMetric(
  MeshQualityMetric metric,
  const std::optional<double>& numericValue,
  const std::optional<bool>& booleanValue,
  const MeshQualityThresholdProfile& profile) noexcept
{
  if (stableMetricId(metric).empty())
  {
    return MeshQualityBand::Unavailable;
  }
  const MeshQualityDirection direction = metricDirection(metric);
  if (direction == MeshQualityDirection::TrueRequired)
  {
    return booleanValue && *booleanValue
      ? MeshQualityBand::Good : MeshQualityBand::Critical;
  }
  if (!numericValue || !std::isfinite(*numericValue))
  {
    return MeshQualityBand::Unavailable;
  }
  if (direction == MeshQualityDirection::PositiveRequired)
  {
    return *numericValue > 0.0
      ? MeshQualityBand::Good : MeshQualityBand::Critical;
  }

  const std::optional<MeshQualityThresholds> thresholds =
    thresholdFor(profile, metric);
  if (!thresholds || !validateThresholdProfile(profile))
  {
    return MeshQualityBand::Unavailable;
  }
  if (direction == MeshQualityDirection::HigherIsBetter)
  {
    if (*numericValue >= thresholds->warningBoundary)
    {
      return MeshQualityBand::Good;
    }
    if (*numericValue >= thresholds->criticalBoundary)
    {
      return MeshQualityBand::Warning;
    }
    return MeshQualityBand::Critical;
  }

  if (*numericValue <= thresholds->warningBoundary)
  {
    return MeshQualityBand::Good;
  }
  if (*numericValue <= thresholds->criticalBoundary)
  {
    return MeshQualityBand::Warning;
  }
  return MeshQualityBand::Critical;
}

namespace
{
bool isTriangleMetric(MeshQualityMetric metric) noexcept
{
  switch (metric)
  {
    case MeshQualityMetric::TriangleArea:
    case MeshQualityMetric::TriangleAspectRatio:
    case MeshQualityMetric::TriangleMinimumAngle:
    case MeshQualityMetric::TriangleMaximumAngle:
    case MeshQualityMetric::TriangleNormalConsistent:
      return true;
    default:
      return false;
  }
}

MeshQualityBand classifyTriangleEntry(
  const TriangleQuality& tri,
  MeshQualityMetric metric,
  const MeshQualityThresholdProfile& profile) noexcept
{
  switch (metric)
  {
    case MeshQualityMetric::TriangleArea:
      return classifyMetric(metric, tri.areaSquareMillimeters, std::nullopt, profile);
    case MeshQualityMetric::TriangleAspectRatio:
      return classifyMetric(metric, tri.aspectRatio, std::nullopt, profile);
    case MeshQualityMetric::TriangleMinimumAngle:
      return classifyMetric(metric, tri.minimumAngleDegrees, std::nullopt, profile);
    case MeshQualityMetric::TriangleMaximumAngle:
      return classifyMetric(metric, tri.maximumAngleDegrees, std::nullopt, profile);
    case MeshQualityMetric::TriangleNormalConsistent:
      return classifyMetric(metric, std::nullopt, tri.normalConsistent, profile);
    default:
      return MeshQualityBand::Unavailable;
  }
}

MeshQualityBand classifyTetrahedronEntry(
  const TetrahedronQuality& tet,
  MeshQualityMetric metric,
  const MeshQualityThresholdProfile& profile) noexcept
{
  switch (metric)
  {
    case MeshQualityMetric::TetrahedronSignedVolume:
      return classifyMetric(metric, tet.signedVolumeCubicMillimeters, std::nullopt, profile);
    case MeshQualityMetric::TetrahedronAspectRatio:
      return classifyMetric(metric, tet.aspectRatio, std::nullopt, profile);
    case MeshQualityMetric::TetrahedronMinimumDihedralAngle:
      return classifyMetric(metric, tet.minimumDihedralAngleDegrees, std::nullopt, profile);
    case MeshQualityMetric::TetrahedronScaledJacobian:
      return classifyMetric(metric, tet.scaledJacobian, std::nullopt, profile);
    default:
      return MeshQualityBand::Unavailable;
  }
}

void incrementBandCount(MeshQualityBandCounts& counts, MeshQualityBand band) noexcept
{
  switch (band)
  {
    case MeshQualityBand::Good: ++counts.goodCount; break;
    case MeshQualityBand::Warning: ++counts.warningCount; break;
    case MeshQualityBand::Critical: ++counts.criticalCount; break;
    case MeshQualityBand::Unavailable: ++counts.unavailableCount; break;
  }
}
}

MeshQualityBandCounts countMetricBands(
  const MeshQualityReport& report,
  MeshQualityMetric metric,
  const MeshQualityThresholdProfile& profile) noexcept
{
  MeshQualityBandCounts counts;
  if (stableMetricId(metric).empty())
  {
    return counts;
  }
  if (isTriangleMetric(metric))
  {
    for (const TriangleQuality& tri : report.triangles)
    {
      incrementBandCount(counts, classifyTriangleEntry(tri, metric, profile));
    }
    return counts;
  }
  for (const TetrahedronQuality& tet : report.tetrahedra)
  {
    incrementBandCount(counts, classifyTetrahedronEntry(tet, metric, profile));
  }
  return counts;
}

MeshQualityProfileViolationSummary summarizeProfileViolations(
  const MeshQualityReport& report,
  const MeshQualityThresholdProfile& profile) noexcept
{
  MeshQualityProfileViolationSummary summary;
  summary.profileId = profile.id;
  if (!validateThresholdProfile(profile))
  {
    return summary;
  }

  bool hasTriEntries = false;
  bool hasTetEntries = false;
  for (const MeshQualityThresholdEntry& entry : profile.entries)
  {
    if (isTriangleMetric(entry.metric))
    {
      hasTriEntries = true;
    }
    else
    {
      hasTetEntries = true;
    }
  }

  if (hasTriEntries)
  {
    for (const TriangleQuality& tri : report.triangles)
    {
      bool hasWarning = false;
      bool hasCritical = false;
      for (const MeshQualityThresholdEntry& entry : profile.entries)
      {
        if (!isTriangleMetric(entry.metric))
        {
          continue;
        }
        const MeshQualityBand band = classifyTriangleEntry(tri, entry.metric, profile);
        if (band == MeshQualityBand::Critical)
        {
          hasCritical = true;
          break;
        }
        if (band == MeshQualityBand::Warning)
        {
          hasWarning = true;
        }
      }
      if (hasCritical)
      {
        ++summary.criticalElementCount;
      }
      else if (hasWarning)
      {
        ++summary.warningElementCount;
      }
    }
  }

  if (hasTetEntries)
  {
    for (const TetrahedronQuality& tet : report.tetrahedra)
    {
      bool hasWarning = false;
      bool hasCritical = false;
      for (const MeshQualityThresholdEntry& entry : profile.entries)
      {
        if (isTriangleMetric(entry.metric))
        {
          continue;
        }
        const MeshQualityBand band = classifyTetrahedronEntry(tet, entry.metric, profile);
        if (band == MeshQualityBand::Critical)
        {
          hasCritical = true;
          break;
        }
        if (band == MeshQualityBand::Warning)
        {
          hasWarning = true;
        }
      }
      if (hasCritical)
      {
        ++summary.criticalElementCount;
        ++summary.criticalTetrahedronCount;
      }
      else if (hasWarning)
      {
        ++summary.warningElementCount;
      }
    }
  }

  return summary;
}

MeshQualityColor colorForBand(MeshQualityBand band) noexcept
{
  switch (band)
  {
    case MeshQualityBand::Good:
      return {46, 160, 67};
    case MeshQualityBand::Warning:
      return {235, 170, 35};
    case MeshQualityBand::Critical:
      return {204, 54, 54};
    case MeshQualityBand::Unavailable:
      return {128, 128, 128};
  }
  return {128, 128, 128};
}

std::optional<MeshQualityMetric> parseStableMetricId(
  std::string_view id) noexcept
{
  constexpr MeshQualityMetric allMetrics[] = {
    MeshQualityMetric::TriangleArea,
    MeshQualityMetric::TriangleAspectRatio,
    MeshQualityMetric::TriangleMinimumAngle,
    MeshQualityMetric::TriangleMaximumAngle,
    MeshQualityMetric::TriangleNormalConsistent,
    MeshQualityMetric::TetrahedronSignedVolume,
    MeshQualityMetric::TetrahedronAspectRatio,
    MeshQualityMetric::TetrahedronMinimumDihedralAngle,
    MeshQualityMetric::TetrahedronScaledJacobian,
  };
  for (const MeshQualityMetric metric : allMetrics)
  {
    if (stableMetricId(metric) == id)
    {
      return metric;
    }
  }
  return std::nullopt;
}

bool isValidColoringSelection(
  const MeshQualityColoringSelection& selection) noexcept
{
  if (!selection.metric.has_value())
  {
    return selection.presetId.empty() && !selection.customThresholds.has_value();
  }
  const MeshQualityMetric metric = *selection.metric;
  if (stableMetricId(metric).empty())
  {
    return false;
  }
  const MeshQualityDirection direction = metricDirection(metric);
  if (direction == MeshQualityDirection::TrueRequired
      || direction == MeshQualityDirection::PositiveRequired)
  {
    return selection.presetId.empty() && !selection.customThresholds.has_value();
  }
  if (!selection.presetId.empty())
  {
    if (selection.customThresholds.has_value())
    {
      return false;
    }
    const auto profile = findApprovedThresholdProfile(selection.presetId);
    return profile.has_value() && thresholdFor(*profile, metric).has_value();
  }
  if (!selection.customThresholds.has_value())
  {
    return false;
  }
  return hasThresholdsForDirection(direction, *selection.customThresholds);
}
}
