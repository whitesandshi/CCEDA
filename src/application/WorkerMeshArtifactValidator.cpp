#include "application/WorkerMeshArtifactValidator.h"

#include <utility>
#include <unordered_map>
#include <unordered_set>

namespace cceda::application
{
namespace
{
WorkerMeshArtifactValidationResult fail(
  WorkerMeshArtifactValidationCode code,
  std::string detail)
{
  return {std::nullopt, code, std::move(detail)};
}
}

WorkerMeshArtifactValidationResult validateWorkerMeshArtifact(
  const std::vector<std::uint8_t>& bytes,
  const WorkerMeshArtifactExpectation& expectation,
  const meshing::MeshBinaryLimits& limits)
{
  if (expectation.sourceGeometryRevision == 0
    || expectation.backendId.empty() || expectation.backendVersion.empty()
    || expectation.nodeCount == 0 || expectation.triangleCount == 0
    || expectation.tetrahedronCount == 0 || expectation.regions.empty()
    || expectation.regions.size() > limits.maximumRegions)
  {
    return fail(WorkerMeshArtifactValidationCode::InvalidExpectation,
      "Worker mesh expectations must contain positive counts and stable identity");
  }

  struct ExpectedRegion
  {
    std::string solidGeometryId;
    std::unordered_set<std::string> allowedFaceGeometryIds;
  };
  std::unordered_map<domain::MeshRegionId, ExpectedRegion> expectedRegions;
  std::unordered_set<std::string> expectedSolidGeometryIds;
  std::unordered_set<std::string> expectedFaceGeometryIds;
  for (const WorkerMeshArtifactRegionExpectation& region : expectation.regions)
  {
    if (region.regionId == 0 || region.sourceSolidGeometryId.empty())
    {
      return fail(WorkerMeshArtifactValidationCode::InvalidExpectation,
        "Worker mesh region expectations must have unique positive IDs and stable Solid identities");
    }
    ExpectedRegion expectedRegion;
    expectedRegion.solidGeometryId = region.sourceSolidGeometryId;
    for (const std::string& faceId : region.allowedFaceGeometryIds)
    {
      if (faceId.empty())
      {
        return fail(WorkerMeshArtifactValidationCode::InvalidExpectation,
          "Worker mesh face expectations must contain non-empty Face identities");
      }
      expectedRegion.allowedFaceGeometryIds.insert(faceId);
      expectedFaceGeometryIds.insert(faceId);
    }
    if (!expectedRegions.emplace(region.regionId, std::move(expectedRegion)).second)
    {
      return fail(WorkerMeshArtifactValidationCode::InvalidExpectation,
        "Worker mesh region expectations must have unique positive IDs and stable Solid identities");
    }
    expectedSolidGeometryIds.insert(region.sourceSolidGeometryId);
  }

  meshing::MeshBinaryReadResult decoded = meshing::readMeshBinary(
    bytes, domain::MeshValidationMode::WorkerArtifact, limits);
  if (!decoded.succeeded())
  {
    return fail(WorkerMeshArtifactValidationCode::InvalidBinary,
      "Neutral mesh binary is invalid: " + decoded.detail);
  }

  domain::MeshModel& mesh = *decoded.mesh;
  std::uint64_t triangles = 0;
  std::uint64_t tetrahedra = 0;
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3)
    {
      ++triangles;
    }
    else if (element.type == domain::MeshElementType::Tetrahedron4)
    {
      ++tetrahedra;
    }
  }
  if (mesh.sourceGeometryRevision != expectation.sourceGeometryRevision
    || mesh.backendId != expectation.backendId
    || mesh.backendVersion != expectation.backendVersion
    || mesh.nodes.size() != expectation.nodeCount
    || triangles != expectation.triangleCount
    || tetrahedra != expectation.tetrahedronCount)
  {
    return fail(WorkerMeshArtifactValidationCode::MetadataMismatch,
      "Neutral mesh metadata or counts do not match the Worker result");
  }

  if (mesh.regions.size() != expectedRegions.size())
  {
    return fail(WorkerMeshArtifactValidationCode::MappingMismatch,
      "Neutral mesh regions do not match the submitted Solid mappings");
  }
  for (const domain::MeshRegion& region : mesh.regions)
  {
    const auto expected = expectedRegions.find(region.id);
    if (expected == expectedRegions.end()
      || region.sourceGeometryIds != std::vector<std::string>{expected->second.solidGeometryId})
    {
      return fail(WorkerMeshArtifactValidationCode::MappingMismatch,
        "Neutral mesh region does not match the submitted Solid mapping");
    }
  }
  std::vector<std::uint8_t> allowedNodeGeometry(mesh.geometryIds.size() + 1, 0);
  allowedNodeGeometry[0] = 1;
  for (std::size_t index = 0; index < mesh.geometryIds.size(); ++index)
  {
    if (expectedSolidGeometryIds.find(mesh.geometryIds[index])
          != expectedSolidGeometryIds.end()
      || expectedFaceGeometryIds.find(mesh.geometryIds[index])
          != expectedFaceGeometryIds.end())
    {
      allowedNodeGeometry[index + 1] = 1;
    }
  }
  for (const domain::MeshNode& node : mesh.nodes)
  {
    if (static_cast<std::size_t>(node.geometryIdIndex) >= allowedNodeGeometry.size()
      || allowedNodeGeometry[static_cast<std::size_t>(node.geometryIdIndex)] == 0)
    {
      return fail(WorkerMeshArtifactValidationCode::MappingMismatch,
        "Neutral mesh node references geometry outside the mapped Solids");
    }
  }
  for (const domain::MeshElement& element : mesh.elements)
  {
    const auto expected = expectedRegions.find(element.regionId);
    if (expected == expectedRegions.end())
    {
      return fail(WorkerMeshArtifactValidationCode::MappingMismatch,
        "Neutral mesh element references an unmapped region");
    }
    const std::string_view geomId = mesh.elementGeometryId(element);
    if (element.type == domain::MeshElementType::Triangle3
      && !expected->second.allowedFaceGeometryIds.empty())
    {
      if (expected->second.allowedFaceGeometryIds.find(std::string(geomId))
          == expected->second.allowedFaceGeometryIds.end())
      {
        return fail(WorkerMeshArtifactValidationCode::MappingMismatch,
          "Neutral mesh Triangle3 element does not match a mapped Face of its region");
      }
    }
    else if (geomId != expected->second.solidGeometryId)
    {
      return fail(WorkerMeshArtifactValidationCode::MappingMismatch,
        "Neutral mesh element does not match its mapped Solid region");
    }
  }
  return {std::move(mesh), WorkerMeshArtifactValidationCode::None, {}};
}
}
