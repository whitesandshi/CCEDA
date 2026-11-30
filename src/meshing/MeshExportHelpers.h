#pragma once

#include "domain/MeshModel.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::meshing::detail
{
using RegionPair = std::pair<domain::MeshRegionId, domain::MeshRegionId>;
using FacetKey = std::array<domain::MeshNodeId, 3>;

struct FacetKeyHash
{
  [[nodiscard]] std::size_t operator()(const FacetKey& key) const noexcept
  {
    std::size_t seed = std::hash<domain::MeshNodeId>{}(key[0]);
    seed ^= std::hash<domain::MeshNodeId>{}(key[1]) + 0x9e3779b97f4a7c15ULL
      + (seed << 6) + (seed >> 2);
    seed ^= std::hash<domain::MeshNodeId>{}(key[2]) + 0x9e3779b97f4a7c15ULL
      + (seed << 6) + (seed >> 2);
    return seed;
  }
};

[[nodiscard]] inline FacetKey sortedFacet(
  domain::MeshNodeId a,
  domain::MeshNodeId b,
  domain::MeshNodeId c) noexcept
{
  FacetKey key{a, b, c};
  if (key[0] > key[1]) { std::swap(key[0], key[1]); }
  if (key[1] > key[2]) { std::swap(key[1], key[2]); }
  if (key[0] > key[1]) { std::swap(key[0], key[1]); }
  return key;
}

[[nodiscard]] inline std::unordered_map<
  domain::MeshRegionId,
  std::unordered_set<std::string_view>>
collectRegionSolidIds(const domain::MeshModel& mesh)
{
  std::unordered_map<domain::MeshRegionId, std::unordered_set<std::string_view>>
    regionSolidIds;
  regionSolidIds.reserve(mesh.regions.size());
  for (const domain::MeshRegion& region : mesh.regions)
  {
    auto& solidSet = regionSolidIds[region.id];
    for (const std::string& id : region.sourceGeometryIds)
    {
      solidSet.insert(id);
    }
  }
  return regionSolidIds;
}

[[nodiscard]] inline std::unordered_map<const domain::MeshElement*, RegionPair>
detectConformalInterfaces(const domain::MeshModel& mesh)
{
  std::unordered_map<const domain::MeshElement*, RegionPair> result;
  if (mesh.conformity != domain::MeshConformity::Conformal
    || mesh.regions.size() <= 1)
  {
    return result;
  }

  std::vector<const domain::MeshElement*> triangleList;
  std::unordered_map<FacetKey, std::size_t, FacetKeyHash> triByFacet;
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3)
    {
      const std::size_t idx = triangleList.size();
      triangleList.push_back(&element);
      triByFacet.emplace(
        sortedFacet(element.nodeIds[0], element.nodeIds[1], element.nodeIds[2]),
        idx);
    }
  }

  std::vector<RegionPair> adjacentRegions(triangleList.size(), {0, 0});
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type != domain::MeshElementType::Tetrahedron4)
    {
      continue;
    }
    const auto& n = element.nodeIds;
    const std::array<FacetKey, 4> facets{
      sortedFacet(n[0], n[1], n[2]),
      sortedFacet(n[0], n[1], n[3]),
      sortedFacet(n[0], n[2], n[3]),
      sortedFacet(n[1], n[2], n[3]),
    };
    for (const FacetKey& facet : facets)
    {
      const auto found = triByFacet.find(facet);
      if (found == triByFacet.end())
      {
        continue;
      }
      auto& pair = adjacentRegions[found->second];
      if (pair.first == 0)
      {
        pair.first = element.regionId;
      }
      else if (pair.first != element.regionId && pair.second == 0)
      {
        pair.second = element.regionId;
      }
    }
  }

  for (std::size_t idx = 0; idx < triangleList.size(); ++idx)
  {
    auto pair = adjacentRegions[idx];
    if (pair.first != 0 && pair.second != 0 && pair.first != pair.second)
    {
      if (pair.first > pair.second)
      {
        std::swap(pair.first, pair.second);
      }
      result.emplace(triangleList[idx], pair);
    }
  }
  return result;
}
}
