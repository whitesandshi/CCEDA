#include "application/MeshingJobControllerInternal.h"

#include "meshing/MeshBinaryCodec.h"

#include <QBuffer>
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::application::detail
{
namespace
{
struct SummaryAccumulator
{
  domain::MeshOptimizationNumericMetricSummary summary;

  void add(double value) noexcept
  {
    if (!std::isfinite(value))
    {
      return;
    }
    if (summary.sampleCount == 0)
    {
      summary.minimum = value;
      summary.maximum = value;
      summary.mean = value;
      summary.sampleCount = 1;
      return;
    }
    summary.minimum = (std::min)(*summary.minimum, value);
    summary.maximum = (std::max)(*summary.maximum, value);
    ++summary.sampleCount;
    const double nextCount = static_cast<double>(summary.sampleCount);
    const double previousWeight =
      static_cast<double>(summary.sampleCount - 1) / nextCount;
    summary.mean = std::clamp(
      *summary.mean * previousWeight + value / nextCount,
      *summary.minimum,
      *summary.maximum);
  }
};

domain::MeshOptimizationQualitySummary toOptimizationQualitySummary(
  const mesh_quality::MeshQualityReport& report,
  domain::MeshRevision meshRevision)
{
  SummaryAccumulator triArea{
    {domain::MeshOptimizationMetric::TriangleArea, 0, {}, {}, {}}};
  SummaryAccumulator triAspect{
    {domain::MeshOptimizationMetric::TriangleAspectRatio, 0, {}, {}, {}}};
  SummaryAccumulator triMinAngle{
    {domain::MeshOptimizationMetric::TriangleMinimumAngle, 0, {}, {}, {}}};
  SummaryAccumulator triMaxAngle{
    {domain::MeshOptimizationMetric::TriangleMaximumAngle, 0, {}, {}, {}}};
  SummaryAccumulator tetVolume{
    {domain::MeshOptimizationMetric::TetrahedronSignedVolume, 0, {}, {}, {}}};
  SummaryAccumulator tetAspect{
    {domain::MeshOptimizationMetric::TetrahedronAspectRatio, 0, {}, {}, {}}};
  SummaryAccumulator tetDihedral{
    {domain::MeshOptimizationMetric::TetrahedronMinimumDihedralAngle, 0, {}, {}, {}}};
  SummaryAccumulator tetJacobian{
    {domain::MeshOptimizationMetric::TetrahedronScaledJacobian, 0, {}, {}, {}}};

  std::uint64_t normalInconsistentCount = 0;
  for (const auto& tri : report.triangles)
  {
    triArea.add(tri.areaSquareMillimeters);
    if (tri.aspectRatio) { triAspect.add(*tri.aspectRatio); }
    if (tri.minimumAngleDegrees) { triMinAngle.add(*tri.minimumAngleDegrees); }
    if (tri.maximumAngleDegrees) { triMaxAngle.add(*tri.maximumAngleDegrees); }
    if (!tri.normalConsistent) { ++normalInconsistentCount; }
  }
  for (const auto& tet : report.tetrahedra)
  {
    tetVolume.add(tet.signedVolumeCubicMillimeters);
    if (tet.aspectRatio) { tetAspect.add(*tet.aspectRatio); }
    if (tet.minimumDihedralAngleDegrees)
    {
      tetDihedral.add(*tet.minimumDihedralAngleDegrees);
    }
    if (tet.scaledJacobian) { tetJacobian.add(*tet.scaledJacobian); }
  }

  domain::MeshOptimizationQualitySummary summary;
  summary.meshRevision = meshRevision;
  summary.sourceGeometryRevision = report.sourceGeometryRevision;
  summary.validForCommit = report.validForCommit();
  summary.triangleCount = report.triangles.size();
  summary.tetrahedronCount = report.tetrahedra.size();
  summary.totalIssueCount = report.issues.size();
  summary.normalInconsistentCount = normalInconsistentCount;
  summary.numericSummaries = {
    triArea.summary,
    triAspect.summary,
    triMinAngle.summary,
    triMaxAngle.summary,
    tetVolume.summary,
    tetAspect.summary,
    tetDihedral.summary,
    tetJacobian.summary,
  };
  return summary;
}

bool optimizationSettingsMatch(
  const QJsonObject& object,
  const domain::MeshOptimizationRequest& expected)
{
  const bool hasBackend = object.contains("backend");
  const qsizetype expectedSize = hasBackend ? 3 : 2;
  if (!hasOnlyKeys(object, {"mode", "maximumThreads", "backend"})
    || object.size() != expectedSize
    || !object.value("mode").isString()
    || (hasBackend && !object.value("backend").isString()))
  {
    return false;
  }
  const qint64 threads = object.value("maximumThreads").toInteger(-1);
  const QString expectedMode =
    expected.mode == domain::MeshOptimizationMode::MultiPass
      ? QStringLiteral("multi-pass")
      : QStringLiteral("standard");
  const QString expectedBackend =
    expected.backend == domain::MeshOptimizationBackend::Native
      ? QStringLiteral("native")
      : QStringLiteral("gmsh");
  const QString reportedBackend = hasBackend
    ? object.value("backend").toString()
    : QStringLiteral("gmsh");
  return threads >= 0
    && object.value("maximumThreads").toDouble() == static_cast<double>(threads)
    && static_cast<std::uint64_t>(threads) == expected.maximumThreads
    && object.value("mode").toString() == expectedMode
    && reportedBackend == expectedBackend;
}
}

meshing::GmshJobWorkspaceResult prepareOptimizationWorkspace(
  const QString& workspace,
  const QString& jobId,
  const domain::MeshOptimizationRequest& request,
  const domain::MeshingResourceLimits& resourceLimits,
  const std::shared_ptr<const domain::MeshModel>& preMesh)
{
  if (!preMesh)
  {
    return {
      std::nullopt,
      meshing::GmshJobWorkspaceErrorCode::InvalidRequest,
      "Pre-optimization mesh is unavailable",
    };
  }
  const meshing::MeshBinaryWriteResult encoded =
    meshing::writeMeshBinary(*preMesh, domain::MeshValidationMode::CommittedMesh);
  if (!encoded.succeeded() || encoded.bytes.empty())
  {
    return {
      std::nullopt,
      meshing::GmshJobWorkspaceErrorCode::GeometryReadFailed,
      QString("Cannot encode committed mesh for optimization: %1")
        .arg(QString::fromStdString(encoded.detail)),
    };
  }

  const QString stagingDir = QFileInfo(workspace).absolutePath();
  if (!QDir().mkpath(stagingDir))
  {
    return {
      std::nullopt,
      meshing::GmshJobWorkspaceErrorCode::DirectoryCreationFailed,
      "Cannot create optimization staging directory",
    };
  }
  const QString stagingPath = QDir(stagingDir).filePath(
    QString("%1.input.meshbin").arg(jobId));
  QSaveFile stagingFile(stagingPath);
  if (!stagingFile.open(QIODevice::WriteOnly)
    || stagingFile.write(
        reinterpret_cast<const char*>(encoded.bytes.data()),
        static_cast<qint64>(encoded.bytes.size()))
      != static_cast<qint64>(encoded.bytes.size())
    || !stagingFile.commit())
  {
    QFile::remove(stagingPath);
    return {
      std::nullopt,
      meshing::GmshJobWorkspaceErrorCode::GeometryWriteFailed,
      QString("Cannot write optimization input neutral mesh: %1")
        .arg(stagingFile.errorString()),
    };
  }

  const QString sha256Hex = QString::fromLatin1(
    QCryptographicHash::hash(
      QByteArrayView(
        reinterpret_cast<const char*>(encoded.bytes.data()),
        static_cast<qsizetype>(encoded.bytes.size())),
      QCryptographicHash::Sha256)
      .toHex());
  const meshing::GmshJobWorkspaceResult result =
    meshing::prepareGmshOptimizeJobWorkspace({
      workspace,
      stagingPath,
      sha256Hex,
      jobId,
      request,
      resourceLimits,
      static_cast<std::uint64_t>(MaximumNeutralMeshBytes),
    });
  QFile::remove(stagingPath);
  return result;
}

ArtifactValidation validateOptimizationArtifacts(const ActiveJob& active)
{
  if (!active.preparedJob || !active.workerResult || !active.preOptimizationMesh)
  {
    return invalidArtifact(
      "Controller has no prepared optimization job, mesh, or Worker result");
  }

  const auto& prepared = *active.preparedJob;
  const auto& worker = *active.workerResult;
  const auto& optRequest = active.optimizationSubmission.request;
  const QString reportedManifest =
    QDir::cleanPath(QDir(prepared.workspace).filePath(worker.resultPath));
  if (reportedManifest != QDir::cleanPath(prepared.resultPath))
  {
    return invalidArtifact(
      "Worker reported an unexpected optimization result manifest path");
  }

  const QFileInfo manifestInfo(prepared.resultPath);
  const QFileInfo meshBinaryInfo(prepared.meshBinaryPath);
  const QFileInfo qualityInfo(prepared.qualityPath);
  if (!manifestInfo.isFile() || manifestInfo.isSymbolicLink()
    || manifestInfo.size() <= 0 || manifestInfo.size() > MaximumManifestBytes
    || !meshBinaryInfo.isFile() || meshBinaryInfo.isSymbolicLink()
    || meshBinaryInfo.size() <= 0
    || meshBinaryInfo.size() > MaximumNeutralMeshBytes
    || !qualityInfo.isFile() || qualityInfo.isSymbolicLink()
    || qualityInfo.size() <= 0 || qualityInfo.size() > MaximumQualityBytes
    || !worker.effectiveOptimization
    || worker.meshBinarySha256.size() != 64
    || worker.qualitySha256.size() != 64)
  {
    return invalidArtifact(
      "Worker optimization output files are missing, unsafe, empty, or oversized");
  }

  QFile manifestFile(prepared.resultPath);
  if (!manifestFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read optimization result manifest: %1")
        .arg(manifestFile.errorString()));
  }
  const QByteArray manifestBytes = manifestFile.read(MaximumManifestBytes + 1);
  if (manifestFile.error() != QFileDevice::NoError
    || manifestBytes.size() > MaximumManifestBytes
    || !manifestFile.atEnd()
    || manifestFile.size() != manifestInfo.size())
  {
    return invalidArtifact(
      "Worker optimization result manifest changed or failed while reading");
  }
  QJsonParseError parseError;
  const QJsonDocument manifest =
    QJsonDocument::fromJson(manifestBytes, &parseError);
  if (parseError.error != QJsonParseError::NoError || !manifest.isObject())
  {
    return invalidArtifact(
      "Worker optimization result manifest is not valid JSON");
  }

  const QJsonObject root = manifest.object();
  const QJsonObject counts = root.value("counts").toObject();
  const QJsonObject effectiveOptJson =
    root.value("effectiveOptimization").toObject();
  const QJsonObject effectiveResourceLimits =
    root.value("effectiveResourceLimits").toObject();
  const QJsonObject statistics = root.value("statistics").toObject();
  const QString expectedBackendId =
    optRequest.backend == domain::MeshOptimizationBackend::Native
      ? QStringLiteral("native")
      : QStringLiteral("gmsh");
  const QString expectedFormatId =
    optRequest.backend == domain::MeshOptimizationBackend::Native
      ? QStringLiteral("native-neutral-meshbin")
      : QStringLiteral("gmsh-sdk-neutral-meshbin");
  if (!hasOnlyKeys(root, {
      "experimental", "jobKind", "format", "jobId", "sourceGeometryRevision",
      "targetMeshRevision", "backendId", "backendVersion",
      "meshBinaryPath", "meshBinarySha256", "qualityPath",
      "qualitySha256", "effectiveOptimization", "effectiveResourceLimits",
      "statistics", "counts"})
    || !hasOnlyKeys(counts,
      {"nodes", "elements", "triangles", "tetrahedra"})
    || root.value("jobKind").toString() != "optimize"
    || root.value("format").toString() != expectedFormatId
    || root.value("jobId").toString() != active.jobId()
    || root.value("sourceGeometryRevision").toInteger(-1)
      != static_cast<qint64>(active.sourceGeometryRevision)
    || root.value("targetMeshRevision").toInteger(-1)
      != static_cast<qint64>(optRequest.targetMeshRevision)
    || root.value("backendId").toString() != expectedBackendId
    || worker.effectiveOptimization->mode != optRequest.mode
    || worker.effectiveOptimization->maximumThreads != optRequest.maximumThreads
    || worker.effectiveOptimization->backend != optRequest.backend
    || !optimizationSettingsMatch(effectiveOptJson, optRequest)
    || !sameResourceLimits(
      worker.effectiveResourceLimits, active.attemptResourceLimits)
    || !resourceLimitsMatch(
      effectiveResourceLimits, worker.effectiveResourceLimits)
    || !statisticsMatch(statistics, worker)
    || QDir::cleanPath(QDir(prepared.workspace).filePath(
      root.value("meshBinaryPath").toString()))
      != QDir::cleanPath(prepared.meshBinaryPath)
    || root.value("meshBinarySha256").toString().compare(
      worker.meshBinarySha256, Qt::CaseInsensitive) != 0
    || QDir::cleanPath(QDir(prepared.workspace).filePath(
      root.value("qualityPath").toString()))
      != QDir::cleanPath(prepared.qualityPath)
    || root.value("qualitySha256").toString().compare(
      worker.qualitySha256, Qt::CaseInsensitive) != 0
    || counts.value("nodes").toInteger(-1) != static_cast<qint64>(worker.nodeCount)
    || counts.value("triangles").toInteger(-1)
      != static_cast<qint64>(worker.triangleCount)
    || counts.value("tetrahedra").toInteger(-1)
      != static_cast<qint64>(worker.tetrahedronCount))
  {
    return invalidArtifact(
      "Worker optimization result manifest does not match the submitted job");
  }

  std::vector<std::uint8_t> meshBinaryBytes;
  QString meshReadError;
  if (!readHashedNeutralMesh(
      prepared.meshBinaryPath,
      meshBinaryInfo.size(),
      worker.meshBinarySha256,
      QStringLiteral("Optimized neutral mesh"),
      meshBinaryBytes,
      meshReadError))
  {
    return invalidArtifact(std::move(meshReadError));
  }

  QFile qualityFile(prepared.qualityPath);
  if (!qualityFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read optimization quality result: %1")
        .arg(qualityFile.errorString()));
  }
  const QByteArray qualityBytes = qualityFile.read(MaximumQualityBytes + 1);
  if (qualityFile.error() != QFileDevice::NoError
    || qualityBytes.size() > MaximumQualityBytes
    || !qualityFile.atEnd()
    || qualityFile.size() != qualityInfo.size()
    || QString::fromLatin1(
        QCryptographicHash::hash(qualityBytes, QCryptographicHash::Sha256)
          .toHex()).compare(worker.qualitySha256, Qt::CaseInsensitive) != 0)
  {
    return invalidArtifact(
      "Optimization quality result SHA-256 or file state is invalid");
  }

  QBuffer qualityBuffer;
  qualityBuffer.setData(qualityBytes);
  if (!qualityBuffer.open(QIODevice::ReadOnly))
  {
    return invalidArtifact("Cannot parse optimization quality result");
  }
  meshing::MeshQualityJsonReadResult quality =
    meshing::readMeshQualityJson(qualityBuffer);
  if (!quality.succeeded()
    || quality.artifact->jobId != active.jobId()
    || quality.artifact->sourceGeometryRevision != active.sourceGeometryRevision
    || quality.artifact->triangleCount != worker.triangleCount
    || quality.artifact->tetrahedronCount != worker.tetrahedronCount)
  {
    return invalidArtifact(quality.succeeded()
      ? "Optimization quality identity or counts are invalid"
      : QString("Optimization quality result is invalid: %1").arg(quality.detail));
  }

  meshing::MeshBinaryLimits meshLimits;
  meshLimits.maximumFileBytes =
    static_cast<std::uint64_t>(MaximumNeutralMeshBytes);
  meshing::MeshBinaryReadResult decodedMesh = meshing::readMeshBinary(
    meshBinaryBytes, domain::MeshValidationMode::WorkerArtifact, meshLimits);
  if (!decodedMesh.succeeded())
  {
    return invalidArtifact(
      QString("Optimized neutral mesh binary is invalid: %1")
        .arg(QString::fromStdString(decodedMesh.detail)));
  }

  domain::MeshModel& optimizedMesh = *decodedMesh.mesh;
  std::uint64_t triangles = 0;
  std::uint64_t tetrahedra = 0;
  for (const auto& element : optimizedMesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3) { ++triangles; }
    else if (element.type == domain::MeshElementType::Tetrahedron4)
    {
      ++tetrahedra;
    }
  }
  if (optimizedMesh.sourceGeometryRevision != active.sourceGeometryRevision
    || optimizedMesh.backendId != root.value("backendId").toString().toStdString()
    || optimizedMesh.backendVersion
      != root.value("backendVersion").toString().toStdString()
    || optimizedMesh.nodes.size() != worker.nodeCount
    || triangles != worker.triangleCount
    || tetrahedra != worker.tetrahedronCount
    || optimizedMesh.conformity != active.preOptimizationMesh->conformity
    || optimizedMesh.regions.size()
      != active.preOptimizationMesh->regions.size())
  {
    return invalidArtifact(
      "Optimized neutral mesh metadata, counts, or regions do not match");
  }
  for (std::size_t idx = 0; idx < optimizedMesh.regions.size(); ++idx)
  {
    if (optimizedMesh.regions[idx].id
        != active.preOptimizationMesh->regions[idx].id
      || optimizedMesh.regions[idx].sourceGeometryIds
        != active.preOptimizationMesh->regions[idx].sourceGeometryIds)
    {
      return invalidArtifact(
        "Optimized neutral mesh region mappings changed unexpectedly");
    }
  }
  if (optRequest.backend == domain::MeshOptimizationBackend::Native)
  {
    // Native optimization allows interior 2-3 / 3-2 tetrahedral bistellar flips while
    // strictly preserving all surface/interface Triangle3 elements, boundary node
    // coordinates, regions, and per-region Solid geometry associations.
    std::vector<const domain::MeshElement*> beforeTriangles;
    std::unordered_map<domain::MeshRegionId, std::string> expectedRegionSolidId;
    std::unordered_set<domain::MeshNodeId> boundaryNodeIds;
    for (const auto& elem : active.preOptimizationMesh->elements)
    {
      if (elem.type == domain::MeshElementType::Triangle3)
      {
        beforeTriangles.push_back(&elem);
        boundaryNodeIds.insert(elem.nodeIds[0]);
        boundaryNodeIds.insert(elem.nodeIds[1]);
        boundaryNodeIds.insert(elem.nodeIds[2]);
      }
      else if (elem.type == domain::MeshElementType::Tetrahedron4)
      {
        expectedRegionSolidId.try_emplace(
          elem.regionId,
          std::string(active.preOptimizationMesh->elementGeometryId(elem)));
      }
    }

    std::vector<const domain::MeshElement*> afterTriangles;
    std::unordered_set<domain::MeshRegionId> afterTetRegions;
    for (const auto& elem : optimizedMesh.elements)
    {
      if (elem.type == domain::MeshElementType::Triangle3)
      {
        afterTriangles.push_back(&elem);
      }
      else if (elem.type == domain::MeshElementType::Tetrahedron4)
      {
        const auto regIt = expectedRegionSolidId.find(elem.regionId);
        if (regIt == expectedRegionSolidId.end()
          || optimizedMesh.elementGeometryId(elem) != regIt->second)
        {
          return invalidArtifact(
            "Native optimized tetrahedron region or Solid geometry association changed unexpectedly");
        }
        afterTetRegions.insert(elem.regionId);
      }
    }
    if (afterTriangles.size() != beforeTriangles.size()
      || afterTetRegions.size() != expectedRegionSolidId.size())
    {
      return invalidArtifact(
        "Native optimized mesh altered surface triangle count or emptied a volume region");
    }
    for (std::size_t idx = 0; idx < beforeTriangles.size(); ++idx)
    {
      const auto* beforeTri = beforeTriangles[idx];
      const auto* afterTri = afterTriangles[idx];
      if (afterTri->id != beforeTri->id
        || afterTri->nodeIds != beforeTri->nodeIds
        || afterTri->regionId != beforeTri->regionId
        || optimizedMesh.elementGeometryId(*afterTri)
          != active.preOptimizationMesh->elementGeometryId(*beforeTri))
      {
        return invalidArtifact(
          "Native optimized mesh altered a preserved boundary or interface triangle");
      }
    }
    std::unordered_map<domain::MeshNodeId, std::array<double, 3>> beforeBoundaryCoords;
    beforeBoundaryCoords.reserve(boundaryNodeIds.size());
    for (const auto& node : active.preOptimizationMesh->nodes)
    {
      if (boundaryNodeIds.count(node.id) > 0)
      {
        beforeBoundaryCoords.emplace(node.id, std::array<double, 3>{node.x, node.y, node.z});
      }
    }
    std::size_t matchedBoundaryNodes = 0;
    for (const auto& node : optimizedMesh.nodes)
    {
      const auto found = beforeBoundaryCoords.find(node.id);
      if (found != beforeBoundaryCoords.end())
      {
        if (node.x != found->second[0] || node.y != found->second[1]
          || node.z != found->second[2])
        {
          return invalidArtifact(
            "Native optimized mesh moved a pinned boundary or interface node");
        }
        ++matchedBoundaryNodes;
      }
    }
    if (matchedBoundaryNodes != beforeBoundaryCoords.size())
    {
      return invalidArtifact(
        "Native optimized mesh lost a boundary or interface node");
    }
  }
  else
  {
    if (optimizedMesh.elements.size() != active.preOptimizationMesh->elements.size())
    {
      return invalidArtifact(
        "Optimized neutral mesh element count changed unexpectedly");
    }
    for (std::size_t idx = 0; idx < optimizedMesh.elements.size(); ++idx)
    {
      const auto& afterElem = optimizedMesh.elements[idx];
      const auto& beforeElem = active.preOptimizationMesh->elements[idx];
      if (afterElem.id != beforeElem.id
        || afterElem.type != beforeElem.type
        || afterElem.regionId != beforeElem.regionId
        || optimizedMesh.elementGeometryId(afterElem)
          != active.preOptimizationMesh->elementGeometryId(beforeElem))
      {
        return invalidArtifact(
          "Optimized neutral mesh element geometry or region associations changed unexpectedly");
      }
    }
  }

  mesh_quality::MeshQualityEvaluationResult recomputed =
    mesh_quality::evaluateMeshQuality(
      optimizedMesh, domain::MeshValidationMode::WorkerArtifact);
  if (!recomputed.succeeded())
  {
    return invalidArtifact(
      "Main-process quality evaluation rejected the optimized mesh structure");
  }
  const meshing::MeshQualityJsonWriteResult canonicalQuality =
    meshing::writeMeshQualityJson(*recomputed.report, active.jobId());
  if (!canonicalQuality.succeeded() || canonicalQuality.bytes != qualityBytes)
  {
    return invalidArtifact(canonicalQuality.succeeded()
      ? "Optimization quality result does not match main-process evaluation"
      : QString("Cannot canonicalize recomputed optimization quality: %1")
          .arg(canonicalQuality.detail));
  }

  const mesh_quality::MeshQualityEvaluationResult originalEvaluated =
    mesh_quality::evaluateMeshQuality(
      *active.preOptimizationMesh, domain::MeshValidationMode::CommittedMesh);
  if (!originalEvaluated.succeeded())
  {
    return invalidArtifact(
      "Cannot evaluate quality of pre-optimization committed mesh");
  }

  const domain::MeshOptimizationQualitySummary originalSummary =
    toOptimizationQualitySummary(
      *originalEvaluated.report, active.preOptimizationMesh->meshRevision);
  const domain::MeshOptimizationQualitySummary optimizedSummary =
    toOptimizationQualitySummary(*recomputed.report, 0);

  domain::MeshOptimizationResult optimizationResult;
  optimizationResult.request = optRequest;
  optimizationResult.originalQuality = originalSummary;
  optimizationResult.optimizedQuality = optimizedSummary;

  if (domain::shouldRollBackMeshOptimization(originalSummary, optimizedSummary))
  {
    optimizationResult.rolledBack = true;
    optimizationResult.resultingMeshRevision =
      active.preOptimizationMesh->meshRevision;
    if (!optimizedSummary.validForCommit)
    {
      optimizationResult.rollbackReason =
        "Optimized mesh contains commit-blocking quality issues and was rolled back";
    }
    else if (optimizedSummary.totalIssueCount > originalSummary.totalIssueCount)
    {
      optimizationResult.rollbackReason =
        "Optimization increased mesh quality issue count and was rolled back";
    }
    else
    {
      optimizationResult.rollbackReason =
        "Optimization degraded a quality metric into the issue range and was rolled back";
    }
    return {
      true,
      {},
      std::nullopt,
      std::nullopt,
      std::nullopt,
      std::nullopt,
      std::move(optimizationResult),
    };
  }

  std::optional<mesh_quality::MeshQualityIssueDetails> issueElementDetails =
    mesh_quality::buildMeshQualityIssueDetails(optimizedMesh, *recomputed.report);
  if (!issueElementDetails)
  {
    return invalidArtifact(
      "Cannot bind quality issue details to the optimized neutral mesh");
  }
  optimizationResult.rolledBack = false;
  return {
    true,
    {},
    std::move(optimizedMesh),
    std::move(*quality.artifact),
    std::move(*issueElementDetails),
    std::move(*recomputed.report),
    std::move(optimizationResult),
  };
}
}
