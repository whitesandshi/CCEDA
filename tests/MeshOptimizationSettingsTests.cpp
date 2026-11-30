#include "domain/MeshOptimizationSettings.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace
{
int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

cceda::domain::MeshOptimizationQualitySummary makeHealthySummary(
  cceda::domain::MeshRevision meshRevision,
  cceda::domain::GeometryRevision geometryRevision)
{
  using namespace cceda::domain;
  MeshOptimizationQualitySummary summary;
  summary.meshRevision = meshRevision;
  summary.sourceGeometryRevision = geometryRevision;
  summary.validForCommit = true;
  summary.triangleCount = 12;
  summary.tetrahedronCount = 24;
  summary.totalIssueCount = 0;
  summary.normalInconsistentCount = 0;
  summary.numericSummaries = {
    {MeshOptimizationMetric::TriangleArea, 12, 0.25, 1.0, 0.5},
    {MeshOptimizationMetric::TriangleAspectRatio, 12, 1.0, 2.0, 1.4},
    {MeshOptimizationMetric::TriangleMinimumAngle, 12, 35.0, 60.0, 48.0},
    {MeshOptimizationMetric::TriangleMaximumAngle, 12, 60.0, 100.0, 80.0},
    {MeshOptimizationMetric::TetrahedronSignedVolume, 24, 0.05, 0.4, 0.2},
    {MeshOptimizationMetric::TetrahedronAspectRatio, 24, 1.1, 3.0, 1.8},
    {MeshOptimizationMetric::TetrahedronMinimumDihedralAngle, 24, 25.0, 70.0, 45.0},
    {MeshOptimizationMetric::TetrahedronScaledJacobian, 24, 0.4, 0.98, 0.75},
  };
  return summary;
}

void setMetricValues(
  cceda::domain::MeshOptimizationQualitySummary& summary,
  cceda::domain::MeshOptimizationMetric metric,
  double minimum,
  double maximum,
  double mean)
{
  for (auto& entry : summary.numericSummaries)
  {
    if (entry.metric == metric)
    {
      entry.minimum = minimum;
      entry.maximum = maximum;
      entry.mean = mean;
      return;
    }
  }
}
}

int main()
{
  using namespace cceda::domain;

  // Request validation
  MeshOptimizationRequest request;
  expect(!isValidMeshOptimizationRequest(request),
    "default request without target mesh and geometry revisions is invalid");

  request.targetMeshRevision = 1;
  request.sourceGeometryRevision = 1;
  request.mode = MeshOptimizationMode::Standard;
  request.maximumThreads = 4;
  expect(isValidMeshOptimizationRequest(request),
    "standard request with positive revisions and bounded threads is valid");

  request.mode = MeshOptimizationMode::MultiPass;
  expect(isValidMeshOptimizationRequest(request),
    "multi-pass optimization mode is valid");

  request.mode = static_cast<MeshOptimizationMode>(99);
  expect(!isValidMeshOptimizationRequest(request),
    "unknown optimization mode is rejected");
  request.mode = MeshOptimizationMode::Standard;

  expect(request.backend == MeshOptimizationBackend::Gmsh,
    "default optimization backend is Gmsh");
  request.backend = MeshOptimizationBackend::Native;
  expect(isValidMeshOptimizationRequest(request),
    "native optimization backend is valid");
  request.backend = static_cast<MeshOptimizationBackend>(77);
  expect(!isValidMeshOptimizationRequest(request),
    "unknown optimization backend is rejected");
  request.backend = MeshOptimizationBackend::Gmsh;

  request.maximumThreads = MaximumMeshingThreads + 1;
  expect(!isValidMeshOptimizationRequest(request),
    "out-of-range thread count is rejected");
  request.maximumThreads = 0;

  request.targetMeshRevision = 0;
  expect(!isValidMeshOptimizationRequest(request),
    "zero target mesh revision is rejected");
  request.targetMeshRevision = 1;
  request.sourceGeometryRevision = 0;
  expect(!isValidMeshOptimizationRequest(request),
    "zero source geometry revision is rejected");
  request.sourceGeometryRevision = 1;

  // Quality summary validation
  auto before = makeHealthySummary(1, 1);
  expect(isValidMeshOptimizationQualitySummary(before),
    "healthy quality summary with all 8 numeric metrics is valid");

  auto invalidSummary = before;
  invalidSummary.numericSummaries.pop_back();
  expect(!isValidMeshOptimizationQualitySummary(invalidSummary),
    "summary missing a numeric metric is rejected");

  auto nonFiniteSummary = before;
  setMetricValues(nonFiniteSummary, MeshOptimizationMetric::TetrahedronScaledJacobian,
    std::numeric_limits<double>::quiet_NaN(), 0.9, 0.5);
  expect(!isValidMeshOptimizationQualitySummary(nonFiniteSummary),
    "summary with non-finite metric values is rejected");

  auto unorderedSummary = before;
  setMetricValues(unorderedSummary, MeshOptimizationMetric::TetrahedronAspectRatio,
    2.5, 1.5, 2.0);
  expect(!isValidMeshOptimizationQualitySummary(unorderedSummary),
    "summary with minimum > maximum is rejected");

  // Materially worse and rollback checks
  auto improved = makeHealthySummary(2, 1);
  setMetricValues(improved, MeshOptimizationMetric::TetrahedronMinimumDihedralAngle,
    32.0, 70.0, 50.0);
  setMetricValues(improved, MeshOptimizationMetric::TetrahedronScaledJacobian,
    0.55, 0.99, 0.80);
  expect(!isOptimizationMateriallyWorse(before, improved),
    "improved quality is not materially worse");
  expect(!shouldRollBackMeshOptimization(before, improved),
    "improved quality does not trigger rollback");

  auto worseIssueCount = makeHealthySummary(0, 1);
  worseIssueCount.totalIssueCount = 1;
  expect(isOptimizationMateriallyWorse(before, worseIssueCount),
    "increased total issue count is materially worse");
  expect(shouldRollBackMeshOptimization(before, worseIssueCount),
    "increased total issue count triggers rollback");

  auto worseMinAngle = makeHealthySummary(0, 1);
  setMetricValues(worseMinAngle, MeshOptimizationMetric::TriangleMinimumAngle,
    18.0, 60.0, 45.0);
  expect(isOptimizationMateriallyWorse(before, worseMinAngle),
    "worst triangle minimum angle crossing into issue range is materially worse");
  expect(shouldRollBackMeshOptimization(before, worseMinAngle),
    "worst metric crossing into issue range triggers rollback");

  auto worseDihedral = makeHealthySummary(0, 1);
  setMetricValues(worseDihedral, MeshOptimizationMetric::TetrahedronMinimumDihedralAngle,
    4.0, 70.0, 40.0);
  expect(isOptimizationMateriallyWorse(before, worseDihedral),
    "worst tetrahedron dihedral angle crossing below 5 deg is materially worse");

  auto invalidCommit = makeHealthySummary(0, 1);
  invalidCommit.validForCommit = false;
  expect(shouldRollBackMeshOptimization(before, invalidCommit),
    "commit-invalid mesh triggers rollback even without other summary changes");

  // If before already had an issue on a metric and issue count didn't increase,
  // staying in issue range does not count as newly crossing from non-issue to issue.
  auto beforeWithPreexistingIssue = makeHealthySummary(1, 1);
  setMetricValues(beforeWithPreexistingIssue,
    MeshOptimizationMetric::TetrahedronMinimumDihedralAngle, 4.0, 70.0, 42.0);
  auto afterStillInIssue = makeHealthySummary(2, 1);
  setMetricValues(afterStillInIssue,
    MeshOptimizationMetric::TetrahedronMinimumDihedralAngle, 4.5, 70.0, 45.0);
  expect(!isOptimizationMateriallyWorse(beforeWithPreexistingIssue, afterStillInIssue),
    "metric remaining in issue range without crossing or new issues is not materially worse");

  // Result validation
  MeshOptimizationResult successResult;
  successResult.request = request;
  successResult.originalQuality = before;
  successResult.optimizedQuality = improved;
  successResult.resultingMeshRevision = 2;
  successResult.rolledBack = false;
  expect(isValidMeshOptimizationResult(successResult),
    "valid committed optimization result passes validation");

  auto badSuccess = successResult;
  badSuccess.optimizedQuality = worseIssueCount;
  badSuccess.optimizedQuality.meshRevision = 2;
  expect(!isValidMeshOptimizationResult(badSuccess),
    "non-rolled-back result with materially worse quality is invalid");

  MeshOptimizationResult rollbackResult;
  rollbackResult.request = request;
  rollbackResult.originalQuality = before;
  rollbackResult.optimizedQuality = worseDihedral;
  rollbackResult.resultingMeshRevision = 1;
  rollbackResult.rolledBack = true;
  rollbackResult.rollbackReason = "Minimum dihedral angle dropped into issue range";
  expect(isValidMeshOptimizationResult(rollbackResult),
    "valid rollback result preserving target mesh revision passes validation");

  auto missingReasonRollback = rollbackResult;
  missingReasonRollback.rollbackReason.clear();
  expect(!isValidMeshOptimizationResult(missingReasonRollback),
    "rollback result without a reason is rejected");

  auto wrongRevisionRollback = rollbackResult;
  wrongRevisionRollback.resultingMeshRevision = 2;
  expect(!isValidMeshOptimizationResult(wrongRevisionRollback),
    "rollback result advancing mesh revision is rejected");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
