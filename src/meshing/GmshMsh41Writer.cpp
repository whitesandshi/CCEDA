#include "meshing/GmshMsh41Writer.h"

#include <algorithm>
#include <cstddef>
#include <iomanip>
#include <limits>
#include <map>
#include <ostream>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace cceda::meshing
{
namespace
{
using ElementKey = std::pair<domain::MeshRegionId, std::string_view>;

struct ElementGroup
{
  domain::MeshRegionId regionId = 0;
  std::string geometryId;
  int entityTag = 0;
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

std::vector<ElementGroup> makeGroups(
  std::map<ElementKey, std::vector<const domain::MeshElement*>> grouped,
  int& nextTag)
{
  std::vector<ElementGroup> result;
  result.reserve(grouped.size());
  for (auto& [key, elements] : grouped)
  {
    ElementGroup group;
    group.regionId = key.first;
    group.geometryId = std::string(key.second);
    group.entityTag = nextTag++;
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

Bounds boundsFor(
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
      bounds.minimumX = (std::min)(bounds.minimumX, node.x);
      bounds.minimumY = (std::min)(bounds.minimumY, node.y);
      bounds.minimumZ = (std::min)(bounds.minimumZ, node.z);
      bounds.maximumX = (std::max)(bounds.maximumX, node.x);
      bounds.maximumY = (std::max)(bounds.maximumY, node.y);
      bounds.maximumZ = (std::max)(bounds.maximumZ, node.z);
    }
  }
  return bounds;
}

void writeBounds(std::ostream& output, const Bounds& bounds)
{
  output << bounds.minimumX << ' ' << bounds.minimumY << ' ' << bounds.minimumZ
         << ' ' << bounds.maximumX << ' ' << bounds.maximumY << ' '
         << bounds.maximumZ;
}
} // namespace

GmshMsh41WriteResult writeGmshMsh41ForOptimization(
  const domain::MeshModel& mesh,
  std::ostream& output)
{
  const domain::MeshValidationReport validation =
    domain::validateMeshModel(mesh, domain::MeshValidationMode::CommittedMesh);
  if (!validation.valid())
  {
    return {std::nullopt, "Input mesh failed neutral mesh validation"};
  }

  std::vector<const domain::MeshNode*> nodes;
  std::map<domain::MeshNodeId, const domain::MeshNode*> nodesById;
  nodes.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    nodes.push_back(&node);
    nodesById.emplace(node.id, &node);
  }
  std::sort(nodes.begin(), nodes.end(),
    [](const domain::MeshNode* left, const domain::MeshNode* right)
    {
      return left->id < right->id;
    });

  std::map<ElementKey, std::vector<const domain::MeshElement*>> groupedSurfaces;
  std::map<ElementKey, std::vector<const domain::MeshElement*>> groupedVolumes;
  for (const domain::MeshElement& element : mesh.elements)
  {
    const ElementKey key{element.regionId, mesh.elementGeometryId(element)};
    if (element.type == domain::MeshElementType::Triangle3)
    {
      groupedSurfaces[key].push_back(&element);
    }
    else
    {
      groupedVolumes[key].push_back(&element);
    }
  }
  if (groupedSurfaces.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())
    || groupedVolumes.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
  {
    return {std::nullopt, "Too many MSH entity groups for optimization"};
  }

  int nextSurfaceTag = 1;
  int nextVolumeTag = 1;
  const std::vector<ElementGroup> surfaces =
    makeGroups(std::move(groupedSurfaces), nextSurfaceTag);
  const std::vector<ElementGroup> volumes =
    makeGroups(std::move(groupedVolumes), nextVolumeTag);

  std::map<domain::MeshRegionId, std::vector<int>> boundarySurfacesByRegion;
  for (const ElementGroup& surface : surfaces)
  {
    boundarySurfacesByRegion[surface.regionId].push_back(surface.entityTag);
  }

  output << std::setprecision(std::numeric_limits<double>::max_digits10);
  output << "$MeshFormat\n4.1 0 8\n$EndMeshFormat\n";

  output << "$Entities\n0 0 "
         << surfaces.size() << ' ' << volumes.size() << '\n';
  for (const ElementGroup& group : surfaces)
  {
    output << group.entityTag << ' ';
    writeBounds(output, boundsFor(group, nodesById));
    output << " 0 0\n";
  }
  for (const ElementGroup& group : volumes)
  {
    output << group.entityTag << ' ';
    writeBounds(output, boundsFor(group, nodesById));
    output << " 0";
    const auto boundary = boundarySurfacesByRegion.find(group.regionId);
    const std::size_t boundaryCount =
      boundary == boundarySurfacesByRegion.end() ? 0 : boundary->second.size();
    output << ' ' << boundaryCount;
    if (boundary != boundarySurfacesByRegion.end())
    {
      for (const int surfaceTag : boundary->second)
      {
        output << ' ' << surfaceTag;
      }
    }
    output << '\n';
  }
  output << "$EndEntities\n";

  // Classify surface boundary nodes first (dim 2) so Gmsh Relocate3D keeps
  // boundary/interface nodes fixed and only moves interior volume nodes (dim 3).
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
  classify(surfaces, 2);
  classify(volumes, 3);

  const NodeClassification fallback{3, volumes.front().entityTag};
  std::map<NodeClassification, std::vector<const domain::MeshNode*>> nodeBlocks;
  for (const domain::MeshNode* node : nodes)
  {
    const auto found = classifications.find(node->id);
    nodeBlocks[found == classifications.end() ? fallback : found->second]
      .push_back(node);
  }

  output << "$Nodes\n" << nodeBlocks.size() << ' '
         << nodes.size() << ' '
         << nodes.front()->id << ' '
         << nodes.back()->id << '\n';
  for (const auto& [classification, blockNodes] : nodeBlocks)
  {
    output << classification.dimension << ' ' << classification.entityTag
           << " 0 " << blockNodes.size() << '\n';
    for (const domain::MeshNode* node : blockNodes)
    {
      output << node->id << '\n';
    }
    for (const domain::MeshNode* node : blockNodes)
    {
      output << node->x << ' ' << node->y << ' ' << node->z << '\n';
    }
  }
  output << "$EndNodes\n";

  domain::MeshElementId minimumTag = (std::numeric_limits<domain::MeshElementId>::max)();
  domain::MeshElementId maximumTag = 0;
  std::uint64_t elementCount = 0;
  const auto accumulate = [&](const std::vector<ElementGroup>& groups)
  {
    for (const ElementGroup& group : groups)
    {
      elementCount += group.elements.size();
      minimumTag = (std::min)(minimumTag, group.elements.front()->id);
      maximumTag = (std::max)(maximumTag, group.elements.back()->id);
    }
  };
  accumulate(surfaces);
  accumulate(volumes);

  output << "$Elements\n"
         << (surfaces.size() + volumes.size()) << ' '
         << elementCount << ' '
         << minimumTag << ' '
         << maximumTag << '\n';
  for (const ElementGroup& group : surfaces)
  {
    output << "2 " << group.entityTag << " 2 " << group.elements.size() << '\n';
    for (const domain::MeshElement* element : group.elements)
    {
      output << element->id << ' '
             << element->nodeIds[0] << ' '
             << element->nodeIds[1] << ' '
             << element->nodeIds[2] << '\n';
    }
  }
  for (const ElementGroup& group : volumes)
  {
    output << "3 " << group.entityTag << " 4 " << group.elements.size() << '\n';
    for (const domain::MeshElement* element : group.elements)
    {
      output << element->id << ' '
             << element->nodeIds[0] << ' '
             << element->nodeIds[1] << ' '
             << element->nodeIds[2] << ' '
             << element->nodeIds[3] << '\n';
    }
  }
  output << "$EndElements\n";
  output.flush();
  if (!output.good())
  {
    return {std::nullopt, "Failed writing MSH 4.1 stream for optimization"};
  }

  GmshMeshMapping mapping;
  mapping.regions = mesh.regions;
  mapping.entities.reserve(surfaces.size() + volumes.size());
  for (const ElementGroup& group : surfaces)
  {
    mapping.entities.push_back({
      2, group.entityTag, group.regionId, group.geometryId,
    });
  }
  for (const ElementGroup& group : volumes)
  {
    mapping.entities.push_back({
      3, group.entityTag, group.regionId, group.geometryId,
    });
  }
  return {std::move(mapping), {}};
}
}
