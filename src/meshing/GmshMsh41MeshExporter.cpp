#include "GmshMsh41MeshExporter.h"

#include <QFile>
#include <QLocale>
#include <QStringConverter>
#include <QTextStream>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::meshing
{
namespace
{
using RegionPair = std::pair<domain::MeshRegionId, domain::MeshRegionId>;
using SurfaceKey = std::tuple<domain::MeshRegionId, RegionPair, std::string_view>;
using VolumeKey = std::pair<domain::MeshRegionId, std::string_view>;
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

struct PhysicalNameEntry
{
  int dimension = 0;
  int tag = 0;
  std::string name;
};

struct ElementGroup
{
  domain::MeshRegionId regionId = 0;
  RegionPair interfaceRegions{0, 0};
  std::string_view geometryId;
  int entityTag = 0;
  std::vector<int> physicalTags;
  std::vector<const domain::MeshElement*> elements;
};

struct Bounds
{
  double minimumX = std::numeric_limits<double>::infinity();
  double minimumY = std::numeric_limits<double>::infinity();
  double minimumZ = std::numeric_limits<double>::infinity();
  double maximumX = -std::numeric_limits<double>::infinity();
  double maximumY = -std::numeric_limits<double>::infinity();
  double maximumZ = -std::numeric_limits<double>::infinity();
};

struct ExportPlan
{
  std::vector<const domain::MeshNode*> nodes;
  std::vector<ElementGroup> surfaces;
  std::vector<ElementGroup> volumes;
  std::map<domain::MeshNodeId, const domain::MeshNode*> nodesById;
  std::vector<PhysicalNameEntry> physicalNames;
};

struct NodeClassification
{
  int dimension = 0;
  int entityTag = 0;

  [[nodiscard]] bool operator<(const NodeClassification& other) const noexcept
  {
    return std::tie(dimension, entityTag)
      < std::tie(other.dimension, other.entityTag);
  }
};

[[nodiscard]] bool supports(const domain::MeshExportSettings& settings)
{
  return settings.formatId == "gmsh-msh"
    && settings.formatVersion.has_value()
    && settings.formatVersion->major == 4
    && settings.formatVersion->minor == 1
    && (settings.encoding == domain::MeshExportEncoding::Ascii
      || settings.encoding == domain::MeshExportEncoding::Binary)
    && settings.regionPolicyId == "physical-groups";
}

[[nodiscard]] FacetKey sortedFacet(
  domain::MeshNodeId a, domain::MeshNodeId b, domain::MeshNodeId c) noexcept
{
  FacetKey key{a, b, c};
  if (key[0] > key[1]) { std::swap(key[0], key[1]); }
  if (key[1] > key[2]) { std::swap(key[1], key[2]); }
  if (key[0] > key[1]) { std::swap(key[0], key[1]); }
  return key;
}

[[nodiscard]] std::string sanitizePhysicalName(
  std::string_view prefix,
  std::string_view raw)
{
  std::string result(prefix);
  result.reserve(prefix.size() + raw.size());
  for (const unsigned char ch : raw)
  {
    if ((ch >= 'A' && ch <= 'Z')
      || (ch >= 'a' && ch <= 'z')
      || (ch >= '0' && ch <= '9')
      || ch == '.' || ch == '_' || ch == '-' || ch == '/' || ch == ':')
    {
      result.push_back(static_cast<char>(ch));
    }
    else
    {
      result.push_back('_');
    }
  }
  return result;
}

[[nodiscard]] std::vector<ElementGroup> makeSurfaceGroups(
  std::map<SurfaceKey, std::vector<const domain::MeshElement*>> grouped)
{
  if (grouped.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
  {
    throw std::length_error("too many MSH surface entity groups");
  }

  std::vector<ElementGroup> result;
  result.reserve(grouped.size());
  int entityTag = 1;
  for (auto& [key, elements] : grouped)
  {
    ElementGroup group;
    group.regionId = std::get<0>(key);
    group.interfaceRegions = std::get<1>(key);
    group.geometryId = std::get<2>(key);
    group.entityTag = entityTag++;
    group.physicalTags.push_back(static_cast<int>(group.regionId));
    group.elements = std::move(elements);
    std::sort(group.elements.begin(), group.elements.end(),
      [](const domain::MeshElement* left, const domain::MeshElement* right)
      {
        return left->id < right->id;
      });
    result.push_back(std::move(group));
  }
  return result;
}

[[nodiscard]] std::vector<ElementGroup> makeVolumeGroups(
  std::map<VolumeKey, std::vector<const domain::MeshElement*>> grouped)
{
  if (grouped.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
  {
    throw std::length_error("too many MSH volume entity groups");
  }

  std::vector<ElementGroup> result;
  result.reserve(grouped.size());
  int entityTag = 1;
  for (auto& [key, elements] : grouped)
  {
    ElementGroup group;
    group.regionId = key.first;
    group.geometryId = key.second;
    group.entityTag = entityTag++;
    group.physicalTags.push_back(static_cast<int>(group.regionId));
    group.elements = std::move(elements);
    std::sort(group.elements.begin(), group.elements.end(),
      [](const domain::MeshElement* left, const domain::MeshElement* right)
      {
        return left->id < right->id;
      });
    result.push_back(std::move(group));
  }
  return result;
}

[[nodiscard]] ExportPlan makePlan(
  const domain::MeshModel& mesh,
  const std::vector<domain::MeshNamedGroup>& namedGroups)
{
  ExportPlan plan;
  domain::MeshRegionId maxRegionId = 0;
  std::unordered_map<domain::MeshRegionId, std::unordered_set<std::string_view>>
    regionSolidIds;
  regionSolidIds.reserve(mesh.regions.size());
  for (const domain::MeshRegion& region : mesh.regions)
  {
    if (region.id > static_cast<domain::MeshRegionId>(
        std::numeric_limits<int>::max()))
    {
      throw std::range_error("a region ID exceeds the MSH physical-tag range");
    }
    maxRegionId = (std::max)(maxRegionId, region.id);
    auto& solidSet = regionSolidIds[region.id];
    for (const std::string& id : region.sourceGeometryIds)
    {
      solidSet.insert(id);
    }
  }

  plan.nodes.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    plan.nodes.push_back(&node);
    plan.nodesById.emplace(node.id, &node);
  }
  std::sort(plan.nodes.begin(), plan.nodes.end(),
    [](const domain::MeshNode* left, const domain::MeshNode* right)
    {
      return left->id < right->id;
    });

  // For conformal multi-region meshes, detect shared interface Triangle3 facets
  // directly from Tetrahedron4 region adjacency so interface groups can be
  // emitted deterministically without any CAD or Gmsh dependency.
  std::unordered_map<const domain::MeshElement*, RegionPair> conformalInterfaceByTri;
  if (mesh.conformity == domain::MeshConformity::Conformal && mesh.regions.size() > 1)
  {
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
        conformalInterfaceByTri.emplace(triangleList[idx], pair);
      }
    }
  }

  std::set<domain::MeshRegionId> surfaceRegions;
  std::set<domain::MeshRegionId> volumeRegions;
  std::map<SurfaceKey, std::vector<const domain::MeshElement*>> surfaces;
  std::map<VolumeKey, std::vector<const domain::MeshElement*>> volumes;
  for (const domain::MeshElement& element : mesh.elements)
  {
    const std::string_view geomId = mesh.elementGeometryId(element);
    if (element.type == domain::MeshElementType::Triangle3)
    {
      RegionPair iface{0, 0};
      const auto found = conformalInterfaceByTri.find(&element);
      if (found != conformalInterfaceByTri.end())
      {
        iface = found->second;
      }
      surfaces[{element.regionId, iface, geomId}].push_back(&element);
      surfaceRegions.insert(element.regionId);
    }
    else
    {
      volumes[{element.regionId, geomId}].push_back(&element);
      volumeRegions.insert(element.regionId);
    }
  }
  plan.surfaces = makeSurfaceGroups(std::move(surfaces));
  plan.volumes = makeVolumeGroups(std::move(volumes));

  std::set<domain::MeshRegionId> allRegions = surfaceRegions;
  allRegions.insert(volumeRegions.begin(), volumeRegions.end());
  std::unordered_set<std::string> usedSurfaceNames;
  std::unordered_set<std::string> usedVolumeNames;
  for (const domain::MeshRegionId regionId : allRegions)
  {
    if (surfaceRegions.count(regionId) != 0)
    {
      std::string name = "region-" + std::to_string(regionId) + "-surface";
      usedSurfaceNames.insert(name);
      plan.physicalNames.push_back({2, static_cast<int>(regionId), std::move(name)});
    }
    if (volumeRegions.count(regionId) != 0)
    {
      std::string name = "region-" + std::to_string(regionId) + "-volume";
      usedVolumeNames.insert(name);
      plan.physicalNames.push_back({
        3,
        static_cast<int>(regionId),
        std::move(name),
      });
    }
  }

  std::set<std::string_view> distinctSurfaceFaces;
  std::set<RegionPair> distinctInterfaces;
  for (const ElementGroup& group : plan.surfaces)
  {
    const auto solidIt = regionSolidIds.find(group.regionId);
    const bool isSolidAssociation = solidIt != regionSolidIds.end()
      && solidIt->second.count(group.geometryId) != 0;
    if (!group.geometryId.empty() && !isSolidAssociation)
    {
      distinctSurfaceFaces.insert(group.geometryId);
    }
    if (group.interfaceRegions.first != 0 && group.interfaceRegions.second != 0)
    {
      distinctInterfaces.insert(group.interfaceRegions);
    }
  }

  std::uint64_t nextSurfaceTag = maxRegionId + 1;
  const auto allocateSurfaceTag = [&]() -> int {
    if (nextSurfaceTag > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
    {
      throw std::range_error("surface Physical Group tag exceeds the MSH physical-tag range");
    }
    return static_cast<int>(nextSurfaceTag++);
  };

  std::unordered_map<std::string_view, int> facePhysicalTagById;
  facePhysicalTagById.reserve(distinctSurfaceFaces.size());
  for (const std::string_view faceId : distinctSurfaceFaces)
  {
    const int tag = allocateSurfaceTag();
    std::string name = sanitizePhysicalName("surface-", faceId);
    if (!usedSurfaceNames.insert(name).second)
    {
      name += "-tag-" + std::to_string(tag);
      usedSurfaceNames.insert(name);
    }
    facePhysicalTagById.emplace(faceId, tag);
    plan.physicalNames.push_back({2, tag, std::move(name)});
  }

  std::map<RegionPair, int> interfacePhysicalTagByPair;
  for (const RegionPair& pair : distinctInterfaces)
  {
    const int tag = allocateSurfaceTag();
    std::string name = "interface-" + std::to_string(pair.first) + "-"
      + std::to_string(pair.second);
    if (!usedSurfaceNames.insert(name).second)
    {
      name += "-tag-" + std::to_string(tag);
      usedSurfaceNames.insert(name);
    }
    interfacePhysicalTagByPair.emplace(pair, tag);
    plan.physicalNames.push_back({2, tag, std::move(name)});
  }

  for (ElementGroup& group : plan.surfaces)
  {
    const auto faceIt = facePhysicalTagById.find(group.geometryId);
    if (faceIt != facePhysicalTagById.end())
    {
      group.physicalTags.push_back(faceIt->second);
    }
    if (group.interfaceRegions.first != 0 && group.interfaceRegions.second != 0)
    {
      const auto ifaceIt = interfacePhysicalTagByPair.find(group.interfaceRegions);
      if (ifaceIt != interfacePhysicalTagByPair.end())
      {
        group.physicalTags.push_back(ifaceIt->second);
      }
    }
  }

  if (!namedGroups.empty())
  {
    const auto canonicalGroups = domain::canonicalizeMeshNamedGroups(namedGroups);
    for (const domain::MeshNamedGroup& namedGroup : canonicalGroups)
    {
      std::unordered_set<std::string_view> targetSet;
      targetSet.reserve(namedGroup.targetGeometryIds.size());
      for (const std::string& id : namedGroup.targetGeometryIds)
      {
        targetSet.insert(id);
      }

      if (namedGroup.kind == domain::MeshNamedGroupKind::Material)
      {
        std::vector<ElementGroup*> matchedVolumes;
        for (ElementGroup& group : plan.volumes)
        {
          if (!group.geometryId.empty() && targetSet.count(group.geometryId) != 0)
          {
            matchedVolumes.push_back(&group);
          }
        }
        if (matchedVolumes.empty())
        {
          continue;
        }
        const int tag = allocateSurfaceTag();
        std::string name = namedGroup.name;
        if (!usedVolumeNames.insert(name).second)
        {
          name += "-tag-" + std::to_string(tag);
          usedVolumeNames.insert(name);
        }
        plan.physicalNames.push_back({3, tag, std::move(name)});
        for (ElementGroup* group : matchedVolumes)
        {
          group->physicalTags.push_back(tag);
        }
      }
      else
      {
        std::vector<ElementGroup*> matchedSurfaces;
        for (ElementGroup& group : plan.surfaces)
        {
          if (!group.geometryId.empty() && targetSet.count(group.geometryId) != 0)
          {
            matchedSurfaces.push_back(&group);
          }
        }
        if (matchedSurfaces.empty())
        {
          continue;
        }
        const int tag = allocateSurfaceTag();
        std::string name = namedGroup.name;
        if (!usedSurfaceNames.insert(name).second)
        {
          name += "-tag-" + std::to_string(tag);
          usedSurfaceNames.insert(name);
        }
        plan.physicalNames.push_back({2, tag, std::move(name)});
        for (ElementGroup* group : matchedSurfaces)
        {
          group->physicalTags.push_back(tag);
        }
      }
    }
  }

  return plan;
}

[[nodiscard]] Bounds boundsFor(
  const ElementGroup& group,
  const std::map<domain::MeshNodeId, const domain::MeshNode*>& nodesById)
{
  Bounds bounds;
  for (const domain::MeshElement* element : group.elements)
  {
    const std::size_t nodeCount =
      element->type == domain::MeshElementType::Triangle3 ? 3 : 4;
    for (std::size_t index = 0; index < nodeCount; ++index)
    {
      const domain::MeshNode& node = *nodesById.at(element->nodeIds.at(index));
      bounds.minimumX = std::min(bounds.minimumX, node.x);
      bounds.minimumY = std::min(bounds.minimumY, node.y);
      bounds.minimumZ = std::min(bounds.minimumZ, node.z);
      bounds.maximumX = std::max(bounds.maximumX, node.x);
      bounds.maximumY = std::max(bounds.maximumY, node.y);
      bounds.maximumZ = std::max(bounds.maximumZ, node.z);
    }
  }
  return bounds;
}

void writeBounds(QTextStream& output, const Bounds& bounds)
{
  output << bounds.minimumX << ' ' << bounds.minimumY << ' ' << bounds.minimumZ
         << ' ' << bounds.maximumX << ' ' << bounds.maximumY << ' '
         << bounds.maximumZ;
}

void writePhysicalNames(QTextStream& output, const ExportPlan& plan)
{
  output << "$PhysicalNames\n"
         << static_cast<qulonglong>(plan.physicalNames.size()) << '\n';
  for (const PhysicalNameEntry& entry : plan.physicalNames)
  {
    output << entry.dimension << ' ' << entry.tag << " \""
           << QString::fromUtf8(entry.name.data(),
                static_cast<qsizetype>(entry.name.size()))
           << "\"\n";
  }
  output << "$EndPhysicalNames\n";
}

[[nodiscard]] std::map<domain::MeshRegionId, std::vector<int>>
collectBoundarySurfacesByRegion(const ExportPlan& plan)
{
  std::map<domain::MeshRegionId, std::vector<int>> boundarySurfacesByRegion;
  const auto addBoundary = [&](domain::MeshRegionId regionId, int surfaceTag) {
    auto& list = boundarySurfacesByRegion[regionId];
    if (std::find(list.begin(), list.end(), surfaceTag) == list.end())
    {
      list.push_back(surfaceTag);
    }
  };
  for (const ElementGroup& surface : plan.surfaces)
  {
    addBoundary(surface.regionId, surface.entityTag);
    if (surface.interfaceRegions.first != 0 && surface.interfaceRegions.second != 0)
    {
      addBoundary(surface.interfaceRegions.first, surface.entityTag);
      addBoundary(surface.interfaceRegions.second, surface.entityTag);
    }
  }
  for (auto& [regionId, list] : boundarySurfacesByRegion)
  {
    std::sort(list.begin(), list.end());
  }
  return boundarySurfacesByRegion;
}

void writeEntities(QTextStream& output, const ExportPlan& plan)
{
  const auto boundarySurfacesByRegion = collectBoundarySurfacesByRegion(plan);

  output << "$Entities\n0 0 "
         << static_cast<qulonglong>(plan.surfaces.size()) << ' '
         << static_cast<qulonglong>(plan.volumes.size()) << '\n';
  for (const ElementGroup& group : plan.surfaces)
  {
    output << group.entityTag << ' ';
    writeBounds(output, boundsFor(group, plan.nodesById));
    output << ' ' << static_cast<qulonglong>(group.physicalTags.size());
    for (const int physicalTag : group.physicalTags)
    {
      output << ' ' << physicalTag;
    }
    output << " 0\n";
  }
  for (const ElementGroup& group : plan.volumes)
  {
    output << group.entityTag << ' ';
    writeBounds(output, boundsFor(group, plan.nodesById));
    output << ' ' << static_cast<qulonglong>(group.physicalTags.size());
    for (const int physicalTag : group.physicalTags)
    {
      output << ' ' << physicalTag;
    }
    const auto boundary = boundarySurfacesByRegion.find(group.regionId);
    const std::size_t boundaryCount = boundary == boundarySurfacesByRegion.end()
      ? 0 : boundary->second.size();
    output << ' ' << static_cast<qulonglong>(boundaryCount);
    if (boundary != boundarySurfacesByRegion.end())
    {
      for (const int entityTag : boundary->second)
      {
        output << ' ' << entityTag;
      }
    }
    output << '\n';
  }
  output << "$EndEntities\n";
}

void writeNodes(QTextStream& output, const ExportPlan& plan)
{
  std::map<domain::MeshNodeId, NodeClassification> classifications;
  const auto classify = [&](const std::vector<ElementGroup>& groups, int dimension)
  {
    for (const ElementGroup& group : groups)
    {
      for (const domain::MeshElement* element : group.elements)
      {
        const std::size_t nodeCount = dimension == 2 ? 3 : 4;
        for (std::size_t index = 0; index < nodeCount; ++index)
        {
          classifications.try_emplace(
            element->nodeIds.at(index),
            NodeClassification{dimension, group.entityTag});
        }
      }
    }
  };
  classify(plan.volumes, 3);
  classify(plan.surfaces, 2);

  const NodeClassification fallback{3, plan.volumes.front().entityTag};
  std::map<NodeClassification, std::vector<const domain::MeshNode*>> nodeBlocks;
  for (const domain::MeshNode* node : plan.nodes)
  {
    const auto found = classifications.find(node->id);
    nodeBlocks[found == classifications.end() ? fallback : found->second]
      .push_back(node);
  }

  output << "$Nodes\n" << static_cast<qulonglong>(nodeBlocks.size()) << ' '
         << static_cast<qulonglong>(plan.nodes.size()) << ' '
         << static_cast<qulonglong>(plan.nodes.front()->id) << ' '
         << static_cast<qulonglong>(plan.nodes.back()->id) << '\n';
  for (const auto& [classification, nodes] : nodeBlocks)
  {
    output << classification.dimension << ' ' << classification.entityTag
           << " 0 " << static_cast<qulonglong>(nodes.size()) << '\n';
    for (const domain::MeshNode* node : nodes)
    {
      output << static_cast<qulonglong>(node->id) << '\n';
    }
    for (const domain::MeshNode* node : nodes)
    {
      output << node->x << ' ' << node->y << ' ' << node->z << '\n';
    }
  }
  output << "$EndNodes\n";
}

void writeElementGroup(
  QTextStream& output,
  const ElementGroup& group,
  int dimension,
  int elementType)
{
  output << dimension << ' ' << group.entityTag << ' ' << elementType << ' '
         << static_cast<qulonglong>(group.elements.size()) << '\n';
  const std::size_t nodeCount = elementType == 2 ? 3 : 4;
  for (const domain::MeshElement* element : group.elements)
  {
    output << static_cast<qulonglong>(element->id);
    for (std::size_t index = 0; index < nodeCount; ++index)
    {
      output << ' ' << static_cast<qulonglong>(element->nodeIds.at(index));
    }
    output << '\n';
  }
}

void writeElements(QTextStream& output, const ExportPlan& plan)
{
  domain::MeshElementId minimumTag = std::numeric_limits<domain::MeshElementId>::max();
  domain::MeshElementId maximumTag = 0;
  std::uint64_t elementCount = 0;
  const auto accumulate = [&](const std::vector<ElementGroup>& groups)
  {
    for (const ElementGroup& group : groups)
    {
      elementCount += group.elements.size();
      minimumTag = std::min(minimumTag, group.elements.front()->id);
      maximumTag = std::max(maximumTag, group.elements.back()->id);
    }
  };
  accumulate(plan.surfaces);
  accumulate(plan.volumes);

  output << "$Elements\n"
         << static_cast<qulonglong>(plan.surfaces.size() + plan.volumes.size())
         << ' ' << static_cast<qulonglong>(elementCount) << ' '
         << static_cast<qulonglong>(minimumTag) << ' '
         << static_cast<qulonglong>(maximumTag) << '\n';
  for (const ElementGroup& group : plan.surfaces)
  {
    writeElementGroup(output, group, 2, 2);
  }
  for (const ElementGroup& group : plan.volumes)
  {
    writeElementGroup(output, group, 3, 4);
  }
  output << "$EndElements\n";
}

void writeMsh41(QTextStream& output, const ExportPlan& plan)
{
  // Grammar: https://gmsh.info/doc/texinfo/gmsh.html#MSH-file-format
  output.setEncoding(QStringConverter::Utf8);
  output.setGenerateByteOrderMark(false);
  output.setLocale(QLocale::c());
  output.setRealNumberNotation(QTextStream::SmartNotation);
  output.setRealNumberPrecision(std::numeric_limits<double>::max_digits10);
  output << "$MeshFormat\n4.1 0 " << sizeof(std::size_t)
         << "\n$EndMeshFormat\n";
  writePhysicalNames(output, plan);
  writeEntities(output, plan);
  writeNodes(output, plan);
  writeElements(output, plan);
}

bool writeRawBytes(QFile& file, const void* data, qint64 size)
{
  return file.write(static_cast<const char*>(data), size) == size;
}

bool writeTextLiteral(QFile& file, const char* text)
{
  return writeRawBytes(file, text, static_cast<qint64>(std::strlen(text)));
}

bool writeLeInt32(QFile& file, std::int32_t value)
{
  const qint32 le = qToLittleEndian<qint32>(value);
  return writeRawBytes(file, &le, sizeof(le));
}

bool writeLeSize(QFile& file, std::uint64_t value)
{
  static_assert(sizeof(std::size_t) == sizeof(std::uint64_t),
    "CCEDA targets 64-bit platforms for binary MSH 4.1 export");
  const quint64 le = qToLittleEndian<quint64>(value);
  return writeRawBytes(file, &le, sizeof(le));
}

bool writeLeDouble(QFile& file, double value)
{
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  const quint64 le = qToLittleEndian<quint64>(bits);
  return writeRawBytes(file, &le, sizeof(le));
}

bool writeBinaryBounds(QFile& file, const Bounds& bounds)
{
  return writeLeDouble(file, bounds.minimumX)
    && writeLeDouble(file, bounds.minimumY)
    && writeLeDouble(file, bounds.minimumZ)
    && writeLeDouble(file, bounds.maximumX)
    && writeLeDouble(file, bounds.maximumY)
    && writeLeDouble(file, bounds.maximumZ);
}

bool writeMsh41Binary(QFile& file, const ExportPlan& plan)
{
  // Grammar: https://gmsh.info/doc/texinfo/gmsh.html#MSH-file-format
  if (!writeTextLiteral(file, "$MeshFormat\n4.1 1 8\n")
      || !writeLeInt32(file, 1)
      || !writeTextLiteral(file, "\n$EndMeshFormat\n"))
  {
    return false;
  }

  // $PhysicalNames is always ASCII in MSH 4.1 even in binary files.
  {
    QByteArray physicalNamesBytes;
    QTextStream physicalNamesStream(&physicalNamesBytes, QIODevice::WriteOnly);
    physicalNamesStream.setEncoding(QStringConverter::Utf8);
    physicalNamesStream.setGenerateByteOrderMark(false);
    physicalNamesStream.setLocale(QLocale::c());
    writePhysicalNames(physicalNamesStream, plan);
    physicalNamesStream.flush();
    if (physicalNamesStream.status() != QTextStream::Ok
        || !writeRawBytes(file, physicalNamesBytes.constData(), physicalNamesBytes.size()))
    {
      return false;
    }
  }

  // $Entities (binary)
  const auto boundarySurfacesByRegion = collectBoundarySurfacesByRegion(plan);
  if (!writeTextLiteral(file, "$Entities\n")
      || !writeLeSize(file, 0)
      || !writeLeSize(file, 0)
      || !writeLeSize(file, plan.surfaces.size())
      || !writeLeSize(file, plan.volumes.size()))
  {
    return false;
  }
  for (const ElementGroup& group : plan.surfaces)
  {
    if (!writeLeInt32(file, group.entityTag)
        || !writeBinaryBounds(file, boundsFor(group, plan.nodesById))
        || !writeLeSize(file, group.physicalTags.size()))
    {
      return false;
    }
    for (const int physicalTag : group.physicalTags)
    {
      if (!writeLeInt32(file, physicalTag))
      {
        return false;
      }
    }
    if (!writeLeSize(file, 0))
    {
      return false;
    }
  }
  for (const ElementGroup& group : plan.volumes)
  {
    const auto boundary = boundarySurfacesByRegion.find(group.regionId);
    const std::size_t boundaryCount = boundary == boundarySurfacesByRegion.end()
      ? 0 : boundary->second.size();
    if (!writeLeInt32(file, group.entityTag)
        || !writeBinaryBounds(file, boundsFor(group, plan.nodesById))
        || !writeLeSize(file, group.physicalTags.size()))
    {
      return false;
    }
    for (const int physicalTag : group.physicalTags)
    {
      if (!writeLeInt32(file, physicalTag))
      {
        return false;
      }
    }
    if (!writeLeSize(file, boundaryCount))
    {
      return false;
    }
    if (boundary != boundarySurfacesByRegion.end())
    {
      for (const int entityTag : boundary->second)
      {
        if (!writeLeInt32(file, entityTag))
        {
          return false;
        }
      }
    }
  }
  if (!writeTextLiteral(file, "\n$EndEntities\n"))
  {
    return false;
  }

  // $Nodes (binary)
  std::map<domain::MeshNodeId, NodeClassification> classifications;
  const auto classify = [&](const std::vector<ElementGroup>& groups, int dimension)
  {
    for (const ElementGroup& group : groups)
    {
      for (const domain::MeshElement* element : group.elements)
      {
        const std::size_t nodeCount = dimension == 2 ? 3 : 4;
        for (std::size_t index = 0; index < nodeCount; ++index)
        {
          classifications.try_emplace(
            element->nodeIds.at(index),
            NodeClassification{dimension, group.entityTag});
        }
      }
    }
  };
  classify(plan.volumes, 3);
  classify(plan.surfaces, 2);

  const NodeClassification fallback{3, plan.volumes.front().entityTag};
  std::map<NodeClassification, std::vector<const domain::MeshNode*>> nodeBlocks;
  for (const domain::MeshNode* node : plan.nodes)
  {
    const auto found = classifications.find(node->id);
    nodeBlocks[found == classifications.end() ? fallback : found->second]
      .push_back(node);
  }
  if (!writeTextLiteral(file, "$Nodes\n")
      || !writeLeSize(file, nodeBlocks.size())
      || !writeLeSize(file, plan.nodes.size())
      || !writeLeSize(file, plan.nodes.front()->id)
      || !writeLeSize(file, plan.nodes.back()->id))
  {
    return false;
  }
  for (const auto& [classification, nodes] : nodeBlocks)
  {
    if (!writeLeInt32(file, classification.dimension)
        || !writeLeInt32(file, classification.entityTag)
        || !writeLeInt32(file, 0)
        || !writeLeSize(file, nodes.size()))
    {
      return false;
    }
    for (const domain::MeshNode* node : nodes)
    {
      if (!writeLeSize(file, node->id))
      {
        return false;
      }
    }
    for (const domain::MeshNode* node : nodes)
    {
      if (!writeLeDouble(file, node->x)
          || !writeLeDouble(file, node->y)
          || !writeLeDouble(file, node->z))
      {
        return false;
      }
    }
  }
  if (!writeTextLiteral(file, "\n$EndNodes\n"))
  {
    return false;
  }

  // $Elements (binary)
  domain::MeshElementId minimumTag = std::numeric_limits<domain::MeshElementId>::max();
  domain::MeshElementId maximumTag = 0;
  std::uint64_t elementCount = 0;
  const auto accumulate = [&](const std::vector<ElementGroup>& groups)
  {
    for (const ElementGroup& group : groups)
    {
      elementCount += group.elements.size();
      minimumTag = std::min(minimumTag, group.elements.front()->id);
      maximumTag = std::max(maximumTag, group.elements.back()->id);
    }
  };
  accumulate(plan.surfaces);
  accumulate(plan.volumes);

  if (!writeTextLiteral(file, "$Elements\n")
      || !writeLeSize(file, plan.surfaces.size() + plan.volumes.size())
      || !writeLeSize(file, elementCount)
      || !writeLeSize(file, minimumTag)
      || !writeLeSize(file, maximumTag))
  {
    return false;
  }
  const auto writeBinaryGroup = [&](const ElementGroup& group, int dimension, int elementType)
  {
    if (!writeLeInt32(file, dimension)
        || !writeLeInt32(file, group.entityTag)
        || !writeLeInt32(file, elementType)
        || !writeLeSize(file, group.elements.size()))
    {
      return false;
    }
    const std::size_t nodeCount = elementType == 2 ? 3 : 4;
    for (const domain::MeshElement* element : group.elements)
    {
      if (!writeLeSize(file, element->id))
      {
        return false;
      }
      for (std::size_t index = 0; index < nodeCount; ++index)
      {
        if (!writeLeSize(file, element->nodeIds.at(index)))
        {
          return false;
        }
      }
    }
    return true;
  };
  for (const ElementGroup& group : plan.surfaces)
  {
    if (!writeBinaryGroup(group, 2, 2))
    {
      return false;
    }
  }
  for (const ElementGroup& group : plan.volumes)
  {
    if (!writeBinaryGroup(group, 3, 4))
    {
      return false;
    }
  }
  return writeTextLiteral(file, "\n$EndElements\n");
}
}

application::MeshExportStageResult GmshMsh41MeshExporter::writeStagedMesh(
  const domain::MeshModel& mesh,
  const domain::MeshExportSettings& settings,
  const std::filesystem::path& stagingPath) noexcept
{
  using application::MeshExportStageResult;
  using application::MeshExportStageStatus;

  QFile file(stagingPath);
  bool stagingFileOwned = false;
  const auto removeCreatedFile = [&file, &stagingFileOwned]() noexcept {
    if (!stagingFileOwned)
    {
      return true;
    }
    file.close();
    if (!file.remove())
    {
      return false;
    }
    stagingFileOwned = false;
    return true;
  };

  try
  {
    if (!application::isValidMeshExportStageRequest(mesh, settings, stagingPath))
    {
      return {MeshExportStageStatus::InvalidRequest, "invalid export request"};
    }
    if (!supports(settings))
    {
      return {MeshExportStageStatus::UnsupportedSettings,
        "unsupported MSH export settings"};
    }

    const ExportPlan plan = makePlan(mesh, settings.namedGroups);
    // NewOnly is an OS-guaranteed exclusive create operation.
    // Source: https://doc.qt.io/qt-6/qiodevicebase.html#OpenModeFlag-enum
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
      return {MeshExportStageStatus::WriteFailed,
        "staging file cannot be created exclusively"};
    }
    stagingFileOwned = true;
    bool writeOk = false;
    if (settings.encoding == domain::MeshExportEncoding::Binary)
    {
      writeOk = writeMsh41Binary(file, plan) && file.flush();
    }
    else
    {
      QTextStream output(&file);
      writeMsh41(output, plan);
      output.flush();
      writeOk = output.status() == QTextStream::Ok && file.flush();
    }
    if (!writeOk)
    {
      const bool removed = removeCreatedFile();
      return {MeshExportStageStatus::WriteFailed,
        "staging file write failed", !removed};
    }
    file.close();
    return {MeshExportStageStatus::Succeeded, {}, true};
  }
  catch (const std::bad_alloc&)
  {
    const bool removed = removeCreatedFile();
    return {MeshExportStageStatus::WriteFailed,
      "insufficient memory while preparing MSH output", !removed};
  }
  catch (const std::exception& exception)
  {
    const bool removed = removeCreatedFile();
    return {MeshExportStageStatus::InvalidRequest, exception.what(), !removed};
  }
  catch (...)
  {
    const bool removed = removeCreatedFile();
    return {MeshExportStageStatus::WriteFailed,
      "unexpected MSH export failure", !removed};
  }
}
}
