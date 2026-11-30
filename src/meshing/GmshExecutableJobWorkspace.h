#pragma once

#include "domain/Revisions.h"
#include "domain/MeshConstraint.h"
#include "domain/MeshGenerationSettings.h"
#include "domain/MeshOptimizationSettings.h"
#include "domain/MeshingResourceLimits.h"

#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

namespace cceda::meshing
{
struct GmshSnapshotJobWorkspaceRequest
{
  QString workspace;
  QString sourceBrep;
  QString sourceGeometryMap;
  QString expectedGeometrySha256;
  QString expectedGeometryMapSha256;
  QString jobId;
  domain::GeometryRevision sourceGeometryRevision = 0;
  domain::MeshGenerationSettings settings;
  domain::MeshingResourceLimits resourceLimits;
  std::uint64_t maximumSnapshotBytes = 0;
  domain::MeshGenerationMode mode = domain::MeshGenerationMode::IndependentSolids;
  std::vector<domain::MeshConstraint> localConstraints;
};

struct GmshOptimizeJobWorkspaceRequest
{
  QString workspace;
  QString sourceMeshBinary;
  QString expectedMeshBinarySha256;
  QString jobId;
  domain::MeshOptimizationRequest optimization;
  domain::MeshingResourceLimits resourceLimits;
  std::uint64_t maximumMeshBinaryBytes = 0;
};

struct PreparedGmshExecutableJob
{
  QString workspace;
  QString requestPath;
  QString geometryPath;
  QString geometrySha256;
  QString geometryMapPath;
  QString geometryMapSha256;
  QString inputMeshBinaryPath;
  QString inputMeshBinarySha256;
  QString meshPath;
  QString meshBinaryPath;
  QString geometryMapResultPath;
  QString qualityPath;
  QString resultPath;
};

enum class GmshJobWorkspaceErrorCode
{
  None,
  InvalidRequest,
  WorkspaceNotEmpty,
  GeometryTooLarge,
  DirectoryCreationFailed,
  GeometryReadFailed,
  GeometryWriteFailed,
  GeometryMapReadFailed,
  GeometryMapWriteFailed,
  SnapshotHashMismatch,
  GeometryMapInvalid,
  RequestWriteFailed,
};

struct GmshJobWorkspaceResult
{
  std::optional<PreparedGmshExecutableJob> job;
  GmshJobWorkspaceErrorCode error = GmshJobWorkspaceErrorCode::None;
  QString detail;

  [[nodiscard]] bool succeeded() const noexcept
  {
    return error == GmshJobWorkspaceErrorCode::None && job.has_value();
  }
};

// Copies and seals an immutable protocol-0.1 BREP snapshot. The expected
// digests bind the job to the artifacts produced for one geometry revision.
[[nodiscard]] GmshJobWorkspaceResult prepareGmshSnapshotJobWorkspace(
  const GmshSnapshotJobWorkspaceRequest& request);

// Copies and seals a committed neutral mesh binary for Worker optimization.
[[nodiscard]] GmshJobWorkspaceResult prepareGmshOptimizeJobWorkspace(
  const GmshOptimizeJobWorkspaceRequest& request);
}
