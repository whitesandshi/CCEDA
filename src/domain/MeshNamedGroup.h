#pragma once

#include "domain/GeometryDocument.h"
#include "domain/GeometryHealing.h"

#include <algorithm>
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
inline constexpr std::size_t MaximumMeshNamedGroups = 1000;
inline constexpr std::size_t MaximumMeshNamedGroupNameBytes = 128;
inline constexpr std::size_t MaximumMeshNamedGroupTargetsPerGroup = 10000;
inline constexpr std::size_t MaximumMeshNamedGroupTargetIdBytes = 1024;

enum class MeshNamedGroupKind : std::uint8_t
{
  Material = 1,
  Boundary = 2,
};

[[nodiscard]] inline bool isValidMeshNamedGroupKind(
  MeshNamedGroupKind kind) noexcept
{
  return kind == MeshNamedGroupKind::Material
    || kind == MeshNamedGroupKind::Boundary;
}

struct MeshNamedGroup
{
  std::string name;
  MeshNamedGroupKind kind = MeshNamedGroupKind::Material;
  std::vector<std::string> targetGeometryIds;
};

[[nodiscard]] inline bool operator==(
  const MeshNamedGroup& lhs,
  const MeshNamedGroup& rhs) noexcept
{
  return lhs.name == rhs.name
    && lhs.kind == rhs.kind
    && lhs.targetGeometryIds == rhs.targetGeometryIds;
}

[[nodiscard]] inline bool operator!=(
  const MeshNamedGroup& lhs,
  const MeshNamedGroup& rhs) noexcept
{
  return !(lhs == rhs);
}

[[nodiscard]] inline bool isValidMeshNamedGroupName(
  std::string_view name) noexcept
{
  if (name.empty() || name.size() > MaximumMeshNamedGroupNameBytes)
  {
    return false;
  }
  const auto isSpace = [](unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  if (isSpace(static_cast<unsigned char>(name.front()))
    || isSpace(static_cast<unsigned char>(name.back())))
  {
    return false;
  }
  for (const char ch : name)
  {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20 || byte == 0x7F || ch == '"')
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool isValidMeshNamedGroupTargetId(
  std::string_view id) noexcept
{
  if (id.empty() || id.size() > MaximumMeshNamedGroupTargetIdBytes)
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

[[nodiscard]] inline bool isValidMeshNamedGroup(
  const MeshNamedGroup& group)
{
  if (!isValidMeshNamedGroupKind(group.kind)
    || !isValidMeshNamedGroupName(group.name)
    || group.targetGeometryIds.empty()
    || group.targetGeometryIds.size() > MaximumMeshNamedGroupTargetsPerGroup)
  {
    return false;
  }
  std::unordered_set<std::string_view> seenTargets;
  seenTargets.reserve(group.targetGeometryIds.size());
  for (const auto& targetId : group.targetGeometryIds)
  {
    if (!isValidMeshNamedGroupTargetId(targetId)
      || !seenTargets.insert(targetId).second)
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool isValidMeshNamedGroupList(
  const std::vector<MeshNamedGroup>& groups)
{
  if (groups.size() > MaximumMeshNamedGroups)
  {
    return false;
  }
  std::unordered_set<std::string> seenGroupKeys;
  seenGroupKeys.reserve(groups.size());
  for (const auto& group : groups)
  {
    if (!isValidMeshNamedGroup(group))
    {
      return false;
    }
    std::string key;
    key.reserve(group.name.size() + 2);
    key.push_back(group.kind == MeshNamedGroupKind::Material ? 'M' : 'B');
    key.push_back(':');
    key.append(group.name);
    if (!seenGroupKeys.insert(std::move(key)).second)
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline std::vector<MeshNamedGroup> canonicalizeMeshNamedGroups(
  std::vector<MeshNamedGroup> groups)
{
  for (auto& group : groups)
  {
    std::sort(group.targetGeometryIds.begin(), group.targetGeometryIds.end());
    group.targetGeometryIds.erase(
      std::unique(group.targetGeometryIds.begin(), group.targetGeometryIds.end()),
      group.targetGeometryIds.end());
  }
  std::sort(groups.begin(), groups.end(),
    [](const MeshNamedGroup& lhs, const MeshNamedGroup& rhs) {
      if (lhs.kind != rhs.kind)
      {
        return static_cast<std::uint8_t>(lhs.kind)
          < static_cast<std::uint8_t>(rhs.kind);
      }
      return lhs.name < rhs.name;
    });
  return groups;
}

[[nodiscard]] inline bool meshNamedGroupMatchesEntityKind(
  MeshNamedGroupKind kind,
  GeometryKind entityKind) noexcept
{
  return (kind == MeshNamedGroupKind::Material
      && entityKind == GeometryKind::Solid)
    || (kind == MeshNamedGroupKind::Boundary
      && entityKind == GeometryKind::Face);
}

struct MeshNamedGroupRemapResult
{
  std::vector<MeshNamedGroup> groups;
  std::vector<std::string> droppedTargetIds;
  std::vector<std::string> droppedGroupNames;
};

// Best-effort remapping of user-named material and boundary groups across a
// committed geometry healing or undo/redo revision change.
[[nodiscard]] inline MeshNamedGroupRemapResult remapMeshNamedGroups(
  const std::vector<MeshNamedGroup>& existing,
  const IdMappingSummary& mapping,
  const GeometryDocument& newDocument)
{
  MeshNamedGroupRemapResult result;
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
      oldToNew[entry.oldId].push_back(entry.newId);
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

  for (const auto& group : existing)
  {
    if (!isValidMeshNamedGroup(group))
    {
      continue;
    }

    MeshNamedGroup remapped;
    remapped.name = group.name;
    remapped.kind = group.kind;
    std::unordered_set<std::string> seenTargets;

    for (const auto& oldTargetId : group.targetGeometryIds)
    {
      bool mappedAny = false;
      if (const auto it = oldToNew.find(oldTargetId); it != oldToNew.end())
      {
        for (const auto& newId : it->second)
        {
          const auto kindIt = entityKinds.find(newId);
          if (kindIt != entityKinds.end()
            && meshNamedGroupMatchesEntityKind(group.kind, kindIt->second))
          {
            if (seenTargets.insert(newId).second)
            {
              remapped.targetGeometryIds.push_back(newId);
            }
            mappedAny = true;
          }
        }
      }
      else
      {
        std::string candidateId;
        const std::string_view ownerId = extractTopologyOwnerId(oldTargetId);
        if (!ownerId.empty() && newDocument.revision > 0
            && unchangedOwners.count(ownerId) > 0)
        {
          candidateId = rewriteTopologyIdRevision(oldTargetId, newDocument.revision);
        }
        if (candidateId.empty())
        {
          candidateId = oldTargetId;
        }
        const auto kindIt = entityKinds.find(candidateId);
        if (kindIt != entityKinds.end()
          && meshNamedGroupMatchesEntityKind(group.kind, kindIt->second))
        {
          if (seenTargets.insert(candidateId).second)
          {
            remapped.targetGeometryIds.push_back(std::move(candidateId));
          }
          mappedAny = true;
        }
      }

      if (!mappedAny)
      {
        result.droppedTargetIds.push_back(oldTargetId);
      }
    }

    if (remapped.targetGeometryIds.empty())
    {
      result.droppedGroupNames.push_back(group.name);
      continue;
    }
    result.groups.push_back(std::move(remapped));
  }

  result.groups = canonicalizeMeshNamedGroups(std::move(result.groups));
  return result;
}
}
