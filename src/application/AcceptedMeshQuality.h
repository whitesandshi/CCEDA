#pragma once
#include "mesh_quality/MeshQuality.h"

#include <QString>
#include <memory>

namespace cceda::meshing { struct MeshQualityJsonArtifact; }

namespace cceda::application
{
struct AcceptedMeshQualityNumericSummary
{
  mesh_quality::MeshQualityMetric metric =
    mesh_quality::MeshQualityMetric::TriangleArea;
  std::uint64_t sampleCount = 0;
  std::optional<double> minimum;
  std::optional<double> maximum;
  std::optional<double> mean;
};

struct AcceptedMeshQualityBooleanSummary
{
  mesh_quality::MeshQualityMetric metric =
    mesh_quality::MeshQualityMetric::TriangleNormalConsistent;
  std::uint64_t sampleCount = 0;
  std::uint64_t failedElementCount = 0;
};

// An immutable view of the quality result accepted for one exact committed
// mesh revision. Issue inspection uses direct-keyed issueElementDetails, while
// elementMetrics caches the evaluated per-element metrics so viewport quality
// coloring can re-classify bands without re-running full quality evaluation.
struct AcceptedMeshQuality
{
  domain::MeshRevision meshRevision = 0;
  domain::GeometryRevision sourceGeometryRevision = 0;
  QString metricVersion;
  bool validForCommit = false;
  std::uint64_t triangleCount = 0;
  std::uint64_t tetrahedronCount = 0;
  std::vector<AcceptedMeshQualityNumericSummary> numericSummaries;
  AcceptedMeshQualityBooleanSummary booleanSummary;
  std::vector<mesh_quality::MeshQualityIssue> issues;
  mesh_quality::MeshQualityIssueDetails issueElementDetails;
  std::shared_ptr<const mesh_quality::MeshQualityReport> elementMetrics;
};

[[nodiscard]] std::shared_ptr<AcceptedMeshQuality> makeAcceptedMeshQuality(
  meshing::MeshQualityJsonArtifact artifact,
  mesh_quality::MeshQualityIssueDetails issueElementDetails,
  domain::MeshRevision committedMeshRevision,
  std::shared_ptr<const mesh_quality::MeshQualityReport> elementMetrics = {});
}
