#pragma once

#include "domain/GeometryDocument.h"
#include "domain/GeometryHealing.h"
#include "domain/MeshGenerationSettings.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::domain
{
inline constexpr std::size_t MaximumMeshConstraints = 1000;
inline constexpr std::size_t MaximumMeshConstraintTargetIdBytes = 1024;

enum class MeshConstraintTargetKind : std::uint8_t
{
  Solid = 1,
  Face = 2,
};

[[nodiscard]] inline bool isValidMeshConstraintTargetKind(
  MeshConstraintTargetKind kind) noexcept
{
  return kind == MeshConstraintTargetKind::Solid
    || kind == MeshConstraintTargetKind::Face;
}

struct MeshConstraint
{
  MeshConstraintTargetKind targetKind = MeshConstraintTargetKind::Solid;
  std::string targetGeometryId;
  double targetSizeMm = 0.0;
  double transitionDistanceMm = 0.0;
  bool enabled = true;
};

[[nodiscard]] inline bool operator==(
  const MeshConstraint& lhs,
  const MeshConstraint& rhs) noexcept
{
  return lhs.targetKind == rhs.targetKind
    && lhs.targetGeometryId == rhs.targetGeometryId
    && lhs.targetSizeMm == rhs.targetSizeMm
    && lhs.transitionDistanceMm == rhs.transitionDistanceMm
    && lhs.enabled == rhs.enabled;
}

[[nodiscard]] inline bool operator!=(
  const MeshConstraint& lhs,
  const MeshConstraint& rhs) noexcept
{
  return !(lhs == rhs);
}

[[nodiscard]] inline bool isValidMeshConstraintTargetId(
  std::string_view id) noexcept
{
  if (id.empty() || id.size() > MaximumMeshConstraintTargetIdBytes)
  {
    return false;
  }
  const auto isSpace = [](unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  if (isSpace(static_cast<unsigned char>(id.front()))
    || isSpace(static_cast<unsigned char>(id.back())))
  {
    return false;
  }
  for (const char ch : id)
  {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20 || byte == 0x7F)
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool isValidMeshConstraint(
  const MeshConstraint& constraint) noexcept
{
  return isValidMeshConstraintTargetKind(constraint.targetKind)
    && isValidMeshConstraintTargetId(constraint.targetGeometryId)
    && std::isfinite(constraint.targetSizeMm)
    && constraint.targetSizeMm > 0.0
    && constraint.targetSizeMm <= MaximumMeshSizeMm
    && std::isfinite(constraint.transitionDistanceMm)
    && constraint.transitionDistanceMm >= 0.0
    && constraint.transitionDistanceMm <= MaximumMeshSizeMm;
}

[[nodiscard]] inline bool isValidMeshConstraintList(
  const std::vector<MeshConstraint>& constraints)
{
  if (constraints.size() > MaximumMeshConstraints)
  {
    return false;
  }
  std::unordered_set<std::string> seen;
  seen.reserve(constraints.size());
  for (const auto& constraint : constraints)
  {
    if (!isValidMeshConstraint(constraint))
    {
      return false;
    }
    std::string key;
    key.reserve(constraint.targetGeometryId.size() + 2);
    key.push_back(
      constraint.targetKind == MeshConstraintTargetKind::Solid ? 'S' : 'F');
    key.push_back(':');
    key.append(constraint.targetGeometryId);
    if (!seen.insert(std::move(key)).second)
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline std::vector<MeshConstraint> canonicalizeMeshConstraints(
  std::vector<MeshConstraint> constraints)
{
  std::sort(constraints.begin(), constraints.end(),
    [](const MeshConstraint& lhs, const MeshConstraint& rhs) {
      if (lhs.targetKind != rhs.targetKind)
      {
        return static_cast<std::uint8_t>(lhs.targetKind)
          < static_cast<std::uint8_t>(rhs.targetKind);
      }
      return lhs.targetGeometryId < rhs.targetGeometryId;
    });
  return constraints;
}

[[nodiscard]] inline bool meshConstraintMatchesEntityKind(
  MeshConstraintTargetKind targetKind,
  GeometryKind entityKind) noexcept
{
  return (targetKind == MeshConstraintTargetKind::Solid
      && entityKind == GeometryKind::Solid)
    || (targetKind == MeshConstraintTargetKind::Face
      && entityKind == GeometryKind::Face);
}

struct MeshConstraintRemapResult
{
  std::vector<MeshConstraint> constraints;
  std::vector<std::string> droppedTargetIds;
};

// Best-effort remapping of local sizing constraints across a committed geometry
// healing or undo/redo revision change. When two old entities map to the same
// target in the new document, the finer target size is preserved.
[[nodiscard]] inline MeshConstraintRemapResult remapMeshConstraints(
  const std::vector<MeshConstraint>& existing,
  const IdMappingSummary& mapping,
  const GeometryDocument& newDocument)
{
  MeshConstraintRemapResult result;
  if (existing.empty())
  {
    return result;
  }

  std::unordered_map<std::string, GeometryKind> entityKinds;
  entityKinds.reserve(newDocument.entities.size());
  for (const auto& entity : newDocument.entities)
  {
    if (entity.kind == GeometryKind::Solid || entity.kind == GeometryKind::Face)
    {
      entityKinds.emplace(entity.id, entity.kind);
    }
  }

  std::unordered_map<std::string, std::vector<std::string>> oldToNew;
  oldToNew.reserve(mapping.mappings.size());
  for (const auto& entry : mapping.mappings)
  {
    if (!entry.oldId.empty() && !entry.newId.empty())
    {
      auto& targets = oldToNew[entry.oldId];
      if (std::find(targets.begin(), targets.end(), entry.newId) == targets.end())
      {
        targets.push_back(entry.newId);
      }
    }
  }

  std::unordered_set<std::string_view> unchangedOwners;
  unchangedOwners.reserve(mapping.unchangedOwnerIds.size());
  for (const auto& ownerId : mapping.unchangedOwnerIds)
  {
    if (!ownerId.empty())
    {
      unchangedOwners.insert(ownerId);
    }
  }

  std::unordered_map<std::string, std::size_t> retainedIndexByKey;
  for (const auto& constraint : existing)
  {
    if (!isValidMeshConstraint(constraint))
    {
      continue;
    }

    std::vector<std::string> candidateIds;
    if (const auto mapped = oldToNew.find(constraint.targetGeometryId);
        mapped != oldToNew.end())
    {
      candidateIds = mapped->second;
    }
    else
    {
      const std::string_view ownerId = extractTopologyOwnerId(constraint.targetGeometryId);
      if (!ownerId.empty() && newDocument.revision > 0
          && unchangedOwners.count(ownerId) > 0)
      {
        std::string rewritten = rewriteTopologyIdRevision(
          constraint.targetGeometryId, newDocument.revision);
        if (!rewritten.empty())
        {
          candidateIds.push_back(std::move(rewritten));
        }
      }
      if (candidateIds.empty())
      {
        candidateIds.push_back(constraint.targetGeometryId);
      }
    }

    bool mappedAny = false;
    for (const std::string& mappedId : candidateIds)
    {
      const auto kindIt = entityKinds.find(mappedId);
      if (kindIt == entityKinds.end()
        || !meshConstraintMatchesEntityKind(constraint.targetKind, kindIt->second))
      {
        continue;
      }

      mappedAny = true;
      MeshConstraint updated = constraint;
      updated.targetGeometryId = mappedId;
      std::string key;
      key.reserve(mappedId.size() + 2);
      key.push_back(
        updated.targetKind == MeshConstraintTargetKind::Solid ? 'S' : 'F');
      key.push_back(':');
      key.append(mappedId);
      if (const auto existingIt = retainedIndexByKey.find(key);
          existingIt != retainedIndexByKey.end())
      {
        auto& retained = result.constraints[existingIt->second];
        retained.enabled = retained.enabled || updated.enabled;
        if (updated.targetSizeMm < retained.targetSizeMm)
        {
          retained.targetSizeMm = updated.targetSizeMm;
        }
        if (updated.transitionDistanceMm > retained.transitionDistanceMm)
        {
          retained.transitionDistanceMm = updated.transitionDistanceMm;
        }
      }
      else
      {
        retainedIndexByKey.emplace(std::move(key), result.constraints.size());
        result.constraints.push_back(std::move(updated));
      }
    }

    if (!mappedAny)
    {
      result.droppedTargetIds.push_back(constraint.targetGeometryId);
    }
  }

  result.constraints = canonicalizeMeshConstraints(std::move(result.constraints));
  return result;
}
}
