#include "meshing/GmshWorkerInternal.h"

#include <gmsh.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::meshing::worker
{
namespace
{
void appendUniqueSorted(std::vector<int>& dest, const std::vector<int>& src)
{
  dest.insert(dest.end(), src.begin(), src.end());
  std::sort(dest.begin(), dest.end());
  dest.erase(std::unique(dest.begin(), dest.end()), dest.end());
}

std::vector<double> toDoubles(const std::vector<int>& tags)
{
  std::vector<double> result;
  result.reserve(tags.size());
  for (const int tag : tags)
  {
    result.push_back(static_cast<double>(tag));
  }
  return result;
}

std::vector<int> filterTags(
  const std::vector<int>& tags,
  const std::unordered_set<int>* allowed)
{
  if (allowed == nullptr)
  {
    return tags;
  }
  std::vector<int> filtered;
  filtered.reserve(tags.size());
  for (const int tag : tags)
  {
    if (allowed->count(tag) > 0)
    {
      filtered.push_back(tag);
    }
  }
  return filtered;
}
} // namespace

bool resolveLocalSizeConstraints(
  const std::vector<domain::MeshConstraint>& constraints,
  const std::vector<MappedRegionInfo>& regions,
  const std::unordered_map<int, std::string>& surfaceTagToFaceId,
  std::vector<ResolvedLocalSizeConstraint>& outResolved,
  QString& error)
{
  outResolved.clear();
  if (constraints.empty())
  {
    return true;
  }

  std::unordered_map<std::string, std::vector<int>> solidVolumeTags;
  std::unordered_map<std::string, std::vector<int>> solidSurfaceTags;
  for (const auto& region : regions)
  {
    if (region.region == nullptr)
    {
      continue;
    }
    const auto ids = sourceGeometryIds(*region.region);
    for (const auto& id : ids)
    {
      appendUniqueSorted(solidVolumeTags[id], region.volumeTags);
      appendUniqueSorted(solidSurfaceTags[id], region.surfaceTags);
    }
  }

  std::unordered_map<std::string, std::vector<int>> faceSurfaceTags;
  for (const auto& [surfaceTag, faceId] : surfaceTagToFaceId)
  {
    faceSurfaceTags[faceId].push_back(surfaceTag);
  }
  for (auto& [faceId, tags] : faceSurfaceTags)
  {
    std::sort(tags.begin(), tags.end());
    tags.erase(std::unique(tags.begin(), tags.end()), tags.end());
  }

  outResolved.reserve(constraints.size());
  for (const auto& constraint : constraints)
  {
    if (!constraint.enabled)
    {
      continue;
    }
    ResolvedLocalSizeConstraint resolved;
    resolved.constraint = constraint;
    if (constraint.targetKind == domain::MeshConstraintTargetKind::Solid)
    {
      const auto volIt = solidVolumeTags.find(constraint.targetGeometryId);
      if (volIt == solidVolumeTags.end() || volIt->second.empty())
      {
        error = QString("Local sizing constraint targets unknown Solid '%1'")
          .arg(QString::fromStdString(constraint.targetGeometryId));
        return false;
      }
      resolved.volumeTags = volIt->second;
      if (const auto surfIt = solidSurfaceTags.find(constraint.targetGeometryId);
          surfIt != solidSurfaceTags.end())
      {
        resolved.surfaceTags = surfIt->second;
      }
    }
    else
    {
      const auto surfIt = faceSurfaceTags.find(constraint.targetGeometryId);
      if (surfIt == faceSurfaceTags.end() || surfIt->second.empty())
      {
        error = QString("Local sizing constraint targets unknown Face '%1'")
          .arg(QString::fromStdString(constraint.targetGeometryId));
        return false;
      }
      resolved.surfaceTags = surfIt->second;
    }
    outResolved.push_back(std::move(resolved));
  }
  return true;
}

bool applyLocalSizeFields(
  const std::vector<ResolvedLocalSizeConstraint>& resolvedConstraints,
  const domain::MeshGenerationSettings& settings,
  double modelDiagonalMm,
  const std::unordered_set<int>* visibleVolumeFilter,
  const std::unordered_set<int>* visibleSurfaceFilter,
  QString& error)
{
  try
  {
    std::vector<int> existingFields;
    gmsh::model::mesh::field::list(existingFields);
    for (const int tag : existingFields)
    {
      gmsh::model::mesh::field::remove(tag);
    }

    applyMeshGenerationOptions(settings);
    if (resolvedConstraints.empty())
    {
      return true;
    }

    struct ActiveEntry
    {
      const ResolvedLocalSizeConstraint* resolved = nullptr;
      std::vector<int> volumeTags;
      std::vector<int> surfaceTags;
    };
    std::vector<ActiveEntry> active;
    active.reserve(resolvedConstraints.size());
    double minLocalSize = std::numeric_limits<double>::infinity();
    double maxLocalSize = 0.0;

    for (const auto& resolved : resolvedConstraints)
    {
      ActiveEntry entry;
      entry.resolved = &resolved;
      if (resolved.constraint.targetKind == domain::MeshConstraintTargetKind::Solid)
      {
        entry.volumeTags = filterTags(resolved.volumeTags, visibleVolumeFilter);
        entry.surfaceTags = filterTags(resolved.surfaceTags, visibleSurfaceFilter);
        if (entry.volumeTags.empty())
        {
          continue;
        }
      }
      else
      {
        entry.surfaceTags = filterTags(resolved.surfaceTags, visibleSurfaceFilter);
        if (entry.surfaceTags.empty())
        {
          continue;
        }
      }
      minLocalSize = std::min(minLocalSize, resolved.constraint.targetSizeMm);
      maxLocalSize = std::max(maxLocalSize, resolved.constraint.targetSizeMm);
      active.push_back(std::move(entry));
    }

    if (active.empty())
    {
      return true;
    }

    // Ensure global MeshSizeMin / MeshSizeMax clamps do not override explicit
    // local sizing constraints while preserving global bounds outside them.
    if (settings.minimumSizeMm > 0.0 && minLocalSize < settings.minimumSizeMm)
    {
      gmsh::option::setNumber("Mesh.MeshSizeMin", minLocalSize);
    }
    const double globalOutsideSize =
      settings.maximumSizeMm > 0.0 ? settings.maximumSizeMm : 1.0e22;
    if (settings.maximumSizeMm > 0.0 && maxLocalSize > settings.maximumSizeMm)
    {
      gmsh::option::setNumber("Mesh.MeshSizeMax", maxLocalSize);
    }
    const double safeDiagonal =
      (std::isfinite(modelDiagonalMm) && modelDiagonalMm > 0.0)
        ? modelDiagonalMm : 10.0;

    std::vector<int> leafFields;
    leafFields.reserve(active.size() * 2);

    for (const auto& entry : active)
    {
      const auto& constraint = entry.resolved->constraint;
      if (constraint.targetKind == domain::MeshConstraintTargetKind::Solid)
      {
        const int constantTag = gmsh::model::mesh::field::add("Constant");
        gmsh::model::mesh::field::setNumbers(
          constantTag, "VolumesList", toDoubles(entry.volumeTags));
        gmsh::model::mesh::field::setNumber(constantTag, "IncludeBoundary", 1.0);
        gmsh::model::mesh::field::setNumber(constantTag, "VIn", constraint.targetSizeMm);
        gmsh::model::mesh::field::setNumber(constantTag, "VOut", globalOutsideSize);
        leafFields.push_back(constantTag);

        if (constraint.transitionDistanceMm > 0.0 && !entry.surfaceTags.empty())
        {
          const int distTag = gmsh::model::mesh::field::add("Distance");
          gmsh::model::mesh::field::setNumbers(
            distTag, "SurfacesList", toDoubles(entry.surfaceTags));
          gmsh::model::mesh::field::setNumber(distTag, "Sampling", 100.0);

          const double thresholdMax = settings.maximumSizeMm > 0.0
            ? std::max(settings.maximumSizeMm, constraint.targetSizeMm)
            : std::min(domain::MaximumMeshSizeMm,
                std::max(constraint.targetSizeMm * 4.0, safeDiagonal * 0.1));
          const int thresholdTag = gmsh::model::mesh::field::add("Threshold");
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "InField", static_cast<double>(distTag));
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "SizeMin", constraint.targetSizeMm);
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "SizeMax", thresholdMax);
          gmsh::model::mesh::field::setNumber(thresholdTag, "DistMin", 0.0);
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "DistMax", constraint.transitionDistanceMm);
          gmsh::model::mesh::field::setNumber(thresholdTag, "StopAtDistMax", 1.0);
          leafFields.push_back(thresholdTag);
        }
      }
      else
      {
        const int constantTag = gmsh::model::mesh::field::add("Constant");
        gmsh::model::mesh::field::setNumbers(
          constantTag, "SurfacesList", toDoubles(entry.surfaceTags));
        gmsh::model::mesh::field::setNumber(constantTag, "IncludeBoundary", 1.0);
        gmsh::model::mesh::field::setNumber(constantTag, "VIn", constraint.targetSizeMm);
        gmsh::model::mesh::field::setNumber(constantTag, "VOut", globalOutsideSize);
        leafFields.push_back(constantTag);

        if (constraint.transitionDistanceMm > 0.0)
        {
          const int distTag = gmsh::model::mesh::field::add("Distance");
          gmsh::model::mesh::field::setNumbers(
            distTag, "SurfacesList", toDoubles(entry.surfaceTags));
          gmsh::model::mesh::field::setNumber(distTag, "Sampling", 100.0);

          const double thresholdMax = settings.maximumSizeMm > 0.0
            ? std::max(settings.maximumSizeMm, constraint.targetSizeMm)
            : std::min(domain::MaximumMeshSizeMm,
                std::max(constraint.targetSizeMm * 4.0, safeDiagonal * 0.1));
          const int thresholdTag = gmsh::model::mesh::field::add("Threshold");
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "InField", static_cast<double>(distTag));
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "SizeMin", constraint.targetSizeMm);
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "SizeMax", thresholdMax);
          gmsh::model::mesh::field::setNumber(thresholdTag, "DistMin", 0.0);
          gmsh::model::mesh::field::setNumber(
            thresholdTag, "DistMax", constraint.transitionDistanceMm);
          gmsh::model::mesh::field::setNumber(thresholdTag, "StopAtDistMax", 1.0);
          leafFields.push_back(thresholdTag);
        }
      }
    }

    int backgroundTag = leafFields.front();
    if (leafFields.size() > 1)
    {
      backgroundTag = gmsh::model::mesh::field::add("Min");
      gmsh::model::mesh::field::setNumbers(
        backgroundTag, "FieldsList", toDoubles(leafFields));
    }
    gmsh::model::mesh::field::setAsBackgroundMesh(backgroundTag);
    return true;
  }
  catch (const std::exception& ex)
  {
    error = QString("Cannot configure Gmsh local size fields: %1")
      .arg(QString::fromUtf8(ex.what()));
    return false;
  }
  catch (...)
  {
    error = QStringLiteral("Cannot configure Gmsh local size fields");
    return false;
  }
}
}
