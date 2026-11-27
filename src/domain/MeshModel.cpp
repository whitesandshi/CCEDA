#include "MeshModel.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace cceda::domain
{
namespace
{
void addIssue(
  MeshValidationReport& report,
  MeshValidationCode code,
  MeshNodeId nodeId = 0,
  MeshElementId elementId = 0,
  MeshRegionId regionId = 0)
{
  report.issues.push_back({code, nodeId, elementId, regionId});
}

class CompactIdSet
{
public:
  template <typename Range, typename IdGetter>
  void configure(const Range& range, IdGetter getId)
  {
    if (range.empty())
    {
      return;
    }

    std::uint64_t minId = (std::numeric_limits<std::uint64_t>::max)();
    std::uint64_t maxId = 0;
    std::size_t positiveCount = 0;
    for (const auto& item : range)
    {
      const std::uint64_t id = getId(item);
      if (id == 0)
      {
        continue;
      }
      if (id < minId)
      {
        minId = id;
      }
      if (id > maxId)
      {
        maxId = id;
      }
      ++positiveCount;
    }
    if (positiveCount == 0)
    {
      return;
    }

    const std::uint64_t diff = maxId - minId;
    constexpr std::uint64_t HardMaxSpan = std::uint64_t{1} << 28; // 32 MiB max bitset
    const std::uint64_t denseThreshold = (std::min)(
      HardMaxSpan,
      (std::max)(static_cast<std::uint64_t>(positiveCount) * 8ULL, std::uint64_t{65536}));
    if (diff < denseThreshold)
    {
      useBitset_ = true;
      minId_ = minId;
      maxId_ = maxId;
      const std::uint64_t span = diff + 1;
      bits_.assign(static_cast<std::size_t>((span + 63ULL) / 64ULL), 0ULL);
    }
    else
    {
      useBitset_ = false;
      fallback_.reserve(positiveCount);
    }
  }

  bool insert(std::uint64_t id)
  {
    if (useBitset_)
    {
      const std::uint64_t offset = id - minId_;
      const std::size_t word = static_cast<std::size_t>(offset >> 6);
      const std::uint64_t mask = std::uint64_t{1} << (offset & 63ULL);
      if ((bits_[word] & mask) != 0ULL)
      {
        return false;
      }
      bits_[word] |= mask;
      return true;
    }
    return fallback_.insert(id).second;
  }

  [[nodiscard]] bool contains(std::uint64_t id) const noexcept
  {
    if (useBitset_)
    {
      if (id < minId_ || id > maxId_)
      {
        return false;
      }
      const std::uint64_t offset = id - minId_;
      const std::size_t word = static_cast<std::size_t>(offset >> 6);
      const std::uint64_t mask = std::uint64_t{1} << (offset & 63ULL);
      return (bits_[word] & mask) != 0ULL;
    }
    return fallback_.find(id) != fallback_.end();
  }

private:
  bool useBitset_ = false;
  std::uint64_t minId_ = 0;
  std::uint64_t maxId_ = 0;
  std::vector<std::uint64_t> bits_;
  std::unordered_set<std::uint64_t> fallback_;
};
} // namespace

MeshGeometryIdIndex MeshModel::internGeometryId(std::string_view geometryId)
{
  if (geometryId.empty())
  {
    return NoMeshGeometryId;
  }
  for (std::size_t index = 0; index < geometryIds.size(); ++index)
  {
    if (geometryIds[index] == geometryId)
    {
      return static_cast<MeshGeometryIdIndex>(index + 1);
    }
  }
  if (geometryIds.size() >= static_cast<std::size_t>(
        (std::numeric_limits<MeshGeometryIdIndex>::max)()))
  {
    return NoMeshGeometryId;
  }
  geometryIds.emplace_back(geometryId);
  return static_cast<MeshGeometryIdIndex>(geometryIds.size());
}

MeshValidationReport validateMeshModel(
  const MeshModel& mesh,
  MeshValidationMode mode)
{
  MeshValidationReport report;
  report.nodeCount = static_cast<std::uint64_t>(mesh.nodes.size());
  report.regionCount = static_cast<std::uint64_t>(mesh.regions.size());

  if (mode == MeshValidationMode::WorkerArtifact && mesh.meshRevision != 0)
  {
    addIssue(report, MeshValidationCode::WorkerMeshRevisionNotZero);
  }
  if (mode == MeshValidationMode::CommittedMesh && mesh.meshRevision == 0)
  {
    addIssue(report, MeshValidationCode::CommittedMeshRevisionMissing);
  }
  if (mesh.sourceGeometryRevision == 0)
  {
    addIssue(report, MeshValidationCode::SourceGeometryRevisionMissing);
  }
  if (mesh.creationTimeUtc.empty())
  {
    addIssue(report, MeshValidationCode::CreationTimeMissing);
  }
  if (mesh.backendId.empty() || mesh.backendVersion.empty())
  {
    addIssue(report, MeshValidationCode::BackendTraceMissing);
  }
  if (mesh.conformity != MeshConformity::NonConformal
    && mesh.conformity != MeshConformity::Conformal)
  {
    addIssue(report, MeshValidationCode::ConformityMissing);
  }

  std::vector<std::uint8_t> validGeometryIndex(mesh.geometryIds.size() + 1, 0);
  for (std::size_t index = 0; index < mesh.geometryIds.size(); ++index)
  {
    validGeometryIndex[index + 1] = mesh.geometryIds[index].empty() ? 0 : 1;
  }
  const auto hasValidGeometryIndex = [&](MeshGeometryIdIndex index) noexcept {
    return index != NoMeshGeometryId
      && static_cast<std::size_t>(index) < validGeometryIndex.size()
      && validGeometryIndex[static_cast<std::size_t>(index)] != 0;
  };

  CompactIdSet nodeIds;
  nodeIds.configure(mesh.nodes, [](const MeshNode& node) noexcept { return node.id; });
  if (mesh.nodes.empty())
  {
    addIssue(report, MeshValidationCode::NodeSetEmpty);
  }
  for (const MeshNode& node : mesh.nodes)
  {
    if (node.id == 0)
    {
      addIssue(report, MeshValidationCode::NodeIdInvalid, node.id);
    }
    else if (!nodeIds.insert(node.id))
    {
      addIssue(report, MeshValidationCode::DuplicateNodeId, node.id);
    }
    if (!std::isfinite(node.x) || !std::isfinite(node.y) || !std::isfinite(node.z))
    {
      addIssue(report, MeshValidationCode::NonFiniteNodeCoordinate, node.id);
    }
    if (node.geometryIdIndex != NoMeshGeometryId
      && !hasValidGeometryIndex(node.geometryIdIndex))
    {
      addIssue(report, MeshValidationCode::NodeGeometryAssociationInvalid, node.id);
    }
  }

  CompactIdSet regionIds;
  regionIds.configure(mesh.regions, [](const MeshRegion& region) noexcept { return region.id; });
  if (mesh.regions.empty())
  {
    addIssue(report, MeshValidationCode::RegionSetEmpty);
  }
  for (const MeshRegion& region : mesh.regions)
  {
    if (region.id == 0)
    {
      addIssue(report, MeshValidationCode::RegionIdInvalid, 0, 0, region.id);
    }
    else if (!regionIds.insert(region.id))
    {
      addIssue(report, MeshValidationCode::DuplicateRegionId, 0, 0, region.id);
    }

    bool mappingMissing = region.sourceGeometryIds.empty();
    for (const std::string& geometryId : region.sourceGeometryIds)
    {
      if (geometryId.empty())
      {
        mappingMissing = true;
        break;
      }
    }
    if (mappingMissing)
    {
      addIssue(report, MeshValidationCode::RegionGeometryMappingMissing, 0, 0, region.id);
    }
  }

  CompactIdSet elementIds;
  elementIds.configure(mesh.elements, [](const MeshElement& element) noexcept { return element.id; });
  if (mesh.elements.empty())
  {
    addIssue(report, MeshValidationCode::ElementSetEmpty);
  }
  for (const MeshElement& element : mesh.elements)
  {
    if (element.id == 0)
    {
      addIssue(report, MeshValidationCode::ElementIdInvalid, 0, element.id);
    }
    else if (!elementIds.insert(element.id))
    {
      addIssue(report, MeshValidationCode::DuplicateElementId, 0, element.id);
    }

    std::size_t requiredNodeCount = 0;
    switch (element.type)
    {
      case MeshElementType::Triangle3:
        ++report.triangleCount;
        requiredNodeCount = 3;
        if (element.nodeIds[3] != 0)
        {
          addIssue(report, MeshValidationCode::TriangleFourthNodeNotZero,
            element.nodeIds[3], element.id);
        }
        break;
      case MeshElementType::Tetrahedron4:
        ++report.tetrahedronCount;
        requiredNodeCount = 4;
        break;
      default:
        addIssue(report, MeshValidationCode::UnsupportedElementType,
          0, element.id, element.regionId);
        break;
    }

    for (std::size_t index = 0; index < requiredNodeCount; ++index)
    {
      const MeshNodeId nodeId = element.nodeIds[index];
      if (nodeId == 0 || !nodeIds.contains(nodeId))
      {
        addIssue(report, MeshValidationCode::ElementNodeMissing, nodeId, element.id);
      }
      if (nodeId != 0)
      {
        for (std::size_t previous = 0; previous < index; ++previous)
        {
          if (element.nodeIds[previous] == nodeId)
          {
            addIssue(report, MeshValidationCode::ElementNodeRepeated, nodeId, element.id);
            break;
          }
        }
      }
    }

    if (element.regionId == 0 || !regionIds.contains(element.regionId))
    {
      addIssue(report, MeshValidationCode::ElementRegionMissing,
        0, element.id, element.regionId);
    }
    if (!hasValidGeometryIndex(element.geometryIdIndex))
    {
      addIssue(report, MeshValidationCode::ElementGeometryAssociationMissing,
        0, element.id, element.regionId);
    }
  }

  if (report.triangleCount == 0)
  {
    addIssue(report, MeshValidationCode::TriangleSetEmpty);
  }
  if (report.tetrahedronCount == 0)
  {
    addIssue(report, MeshValidationCode::TetrahedronSetEmpty);
  }

  return report;
}
}
