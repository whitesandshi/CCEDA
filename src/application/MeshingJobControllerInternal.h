#pragma once

#include "application/MeshingJobController.h"

#include "meshing/GmshExecutableJobWorkspace.h"
#include "meshing/GmshWorkerClient.h"
#include "meshing/MeshQualityJson.h"

#include <QByteArray>
#include <QJsonObject>
#include <QSet>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace cceda::application::detail
{
inline constexpr qint64 MaximumManifestBytes = 1024 * 1024;
inline constexpr qint64 MaximumGeometryMapBytes = 16LL * 1024LL * 1024LL;
inline constexpr qint64 MaximumNeutralMeshBytes = 512LL * 1024LL * 1024LL;
inline constexpr qint64 MaximumQualityBytes =
  static_cast<qint64>(meshing::DefaultMeshQualityJsonMaximumBytes);
inline constexpr qint64 HashBufferBytes = 1024 * 1024;

struct ActiveJob
{
  bool isOptimization = false;
  MeshingJobSubmission submission;
  MeshOptimizationJobSubmission optimizationSubmission;
  std::shared_ptr<const domain::MeshModel> preOptimizationMesh;
  domain::GeometryRevision sourceGeometryRevision = 0;
  QString workspace;
  domain::MeshGenerationSettings attemptSettings;
  domain::MeshingResourceLimits attemptResourceLimits;
  std::uint32_t attemptNumber = 1;
  std::uint64_t peakWorkingSetBytes = 0;
  std::optional<meshing::PreparedGmshExecutableJob> preparedJob;
  std::optional<meshing::GmshWorkerResult> workerResult;

  [[nodiscard]] const QString& jobId() const noexcept
  {
    return isOptimization ? optimizationSubmission.jobId : submission.jobId;
  }
};

struct ArtifactValidation
{
  bool valid = false;
  QString detail;
  std::optional<domain::MeshModel> mesh;
  std::optional<meshing::MeshQualityJsonArtifact> quality;
  std::optional<mesh_quality::MeshQualityIssueDetails> issueElementDetails;
  std::optional<mesh_quality::MeshQualityReport> qualityReport;
  std::optional<domain::MeshOptimizationResult> optimizationResult;
};

// Shared artifact verification helpers (MeshingArtifactVerifier.cpp)
[[nodiscard]] ArtifactValidation invalidArtifact(QString detail);
[[nodiscard]] bool hasOnlyKeys(const QJsonObject& object, const QSet<QString>& allowed);
[[nodiscard]] bool sameResourceLimits(
  const domain::MeshingResourceLimits& left,
  const domain::MeshingResourceLimits& right) noexcept;
[[nodiscard]] bool resourceLimitsMatch(
  const QJsonObject& object,
  const domain::MeshingResourceLimits& expected);
[[nodiscard]] bool statisticsMatch(
  const QJsonObject& object,
  const meshing::GmshWorkerResult& expected);
[[nodiscard]] bool readHashedNeutralMesh(
  const QString& path,
  qint64 expectedSize,
  const QString& expectedSha256,
  const QString& label,
  std::vector<std::uint8_t>& outBytes,
  QString& error);

// Generation artifact verification (MeshingArtifactVerifier.cpp)
[[nodiscard]] ArtifactValidation validateGenerationArtifacts(const ActiveJob& active);

// Optimization workspace staging and artifact verification (MeshingOptimizationVerifier.cpp)
[[nodiscard]] meshing::GmshJobWorkspaceResult prepareOptimizationWorkspace(
  const QString& workspace,
  const QString& jobId,
  const domain::MeshOptimizationRequest& request,
  const domain::MeshingResourceLimits& resourceLimits,
  const std::shared_ptr<const domain::MeshModel>& preMesh);
[[nodiscard]] ArtifactValidation validateOptimizationArtifacts(const ActiveJob& active);
}
