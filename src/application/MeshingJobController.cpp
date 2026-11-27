#include "application/MeshingJobController.h"
#include "application/WorkerMeshArtifactValidator.h"

#include "meshing/GmshExecutableJobWorkspace.h"
#include "meshing/GeometryMap.h"
#include "meshing/GmshWorkerClient.h"
#include "meshing/MeshQualityJson.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QByteArrayView>
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

#include <cmath>
#include <new>
#include <utility>
#include <vector>

namespace cceda::application
{
namespace
{
constexpr qint64 MaximumManifestBytes = 64 * 1024;
constexpr qint64 MaximumGeometryMapBytes = 16LL * 1024LL * 1024LL;
constexpr qint64 MaximumNeutralMeshBytes = 512LL * 1024LL * 1024LL;
constexpr qint64 MaximumQualityBytes =
  static_cast<qint64>(meshing::DefaultMeshQualityJsonMaximumBytes);
constexpr qint64 HashBufferBytes = 1024 * 1024;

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

bool hasValidJobId(const QString& jobId)
{
  static const QRegularExpression pattern(
    QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
  return pattern.match(jobId).hasMatch();
}

bool isSha256(const QString& digest)
{
  static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
  return pattern.match(digest).hasMatch();
}

bool hasValidSettings(const MeshingJobSubmission& submission)
{
  return domain::isValidMeshGenerationSettings(submission.settings)
    && domain::isValidMeshGenerationMode(submission.mode);
}

QString modeId(domain::MeshGenerationMode mode)
{
  return mode == domain::MeshGenerationMode::ConformalMultiRegion
    ? QStringLiteral("conformal-multi-region")
    : QStringLiteral("independent-solids");
}

domain::MeshGenerationAlgorithm fallbackAlgorithm(
  domain::MeshGenerationAlgorithm algorithm) noexcept
{
  return algorithm == domain::MeshGenerationAlgorithm::Delaunay
    ? domain::MeshGenerationAlgorithm::Hxt
    : domain::MeshGenerationAlgorithm::Delaunay;
}

bool sameResourceLimits(
  const domain::MeshingResourceLimits& left,
  const domain::MeshingResourceLimits& right) noexcept
{
  return left.maximumElapsedMilliseconds == right.maximumElapsedMilliseconds
    && left.maximumWorkingSetBytes == right.maximumWorkingSetBytes;
}

MeshingJobFailure makeFailure(
  MeshingJobFailureKind kind,
  const QString& jobId,
  domain::GeometryRevision sourceGeometryRevision,
  QString code,
  QString stage,
  QString detail,
  bool retryable = false,
  std::uint32_t attemptCount = 0,
  QStringList sourceGeometryIds = {})
{
  return {
    kind,
    jobId,
    sourceGeometryRevision,
    std::move(code),
    std::move(stage),
    std::move(detail),
    retryable,
    attemptCount,
    std::move(sourceGeometryIds),
  };
}

ArtifactValidation invalidArtifact(QString detail)
{
  return {
    false,
    std::move(detail),
    std::nullopt,
    std::nullopt,
    std::nullopt,
    std::nullopt,
    std::nullopt,
  };
}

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

bool hasOnlyKeys(const QJsonObject& object, const QSet<QString>& allowed)
{
  for (auto it = object.constBegin(); it != object.constEnd(); ++it)
  {
    if (!allowed.contains(it.key()))
    {
      return false;
    }
  }
  return true;
}

bool optimizationSettingsMatch(
  const QJsonObject& object,
  const domain::MeshOptimizationRequest& expected)
{
  if (!hasOnlyKeys(object, {"mode", "maximumThreads"}) || object.size() != 2
    || !object.value("mode").isString())
  {
    return false;
  }
  const qint64 threads = object.value("maximumThreads").toInteger(-1);
  const QString expectedMode =
    expected.mode == domain::MeshOptimizationMode::MultiPass
      ? QStringLiteral("multi-pass")
      : QStringLiteral("standard");
  return threads >= 0
    && object.value("maximumThreads").toDouble() == static_cast<double>(threads)
    && static_cast<std::uint64_t>(threads) == expected.maximumThreads
    && object.value("mode").toString() == expectedMode;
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

bool sameSettings(
  const domain::MeshGenerationSettings& left,
  const domain::MeshGenerationSettings& right) noexcept
{
  return left.minimumSizeMm == right.minimumSizeMm
    && left.maximumSizeMm == right.maximumSizeMm
    && left.curvatureElementsPerCircle == right.curvatureElementsPerCircle
    && left.optimizeTetrahedra == right.optimizeTetrahedra
    && left.maximumThreads == right.maximumThreads
    && left.algorithm == right.algorithm;
}

bool settingsMatch(
  const QJsonObject& object,
  const domain::MeshGenerationSettings& expected)
{
  if (!hasOnlyKeys(object, {
      "minimumSizeMm", "maximumSizeMm", "curvatureElementsPerCircle",
      "optimizeTetrahedra", "maximumThreads", "algorithm"})
    || object.size() != 6
    || !object.value("minimumSizeMm").isDouble()
    || !object.value("maximumSizeMm").isDouble()
    || !object.value("curvatureElementsPerCircle").isDouble()
    || !object.value("optimizeTetrahedra").isBool()
    || !object.value("maximumThreads").isDouble()
    || !object.value("algorithm").isString())
  {
    return false;
  }
  const qint64 curvature =
    object.value("curvatureElementsPerCircle").toInteger(-1);
  const qint64 threads = object.value("maximumThreads").toInteger(-1);
  return curvature >= 0 && threads >= 0
    && object.value("curvatureElementsPerCircle").toDouble()
      == static_cast<double>(curvature)
    && object.value("maximumThreads").toDouble()
      == static_cast<double>(threads)
    && object.value("minimumSizeMm").toDouble() == expected.minimumSizeMm
    && object.value("maximumSizeMm").toDouble() == expected.maximumSizeMm
    && static_cast<std::uint64_t>(curvature)
      == expected.curvatureElementsPerCircle
    && object.value("optimizeTetrahedra").toBool()
      == expected.optimizeTetrahedra
    && static_cast<std::uint64_t>(threads) == expected.maximumThreads
    && object.value("algorithm").toString()
      == (expected.algorithm == domain::MeshGenerationAlgorithm::Hxt
        ? "hxt" : "delaunay");
}

bool resourceLimitsMatch(
  const QJsonObject& object,
  const domain::MeshingResourceLimits& expected)
{
  if (!hasOnlyKeys(object,
      {"maximumElapsedMilliseconds", "maximumWorkingSetBytes"})
    || object.size() != 2)
  {
    return false;
  }
  const qint64 elapsed =
    object.value("maximumElapsedMilliseconds").toInteger(-1);
  const qint64 workingSet =
    object.value("maximumWorkingSetBytes").toInteger(-1);
  return elapsed >= 0 && workingSet >= 0
    && object.value("maximumElapsedMilliseconds").toDouble()
      == static_cast<double>(elapsed)
    && object.value("maximumWorkingSetBytes").toDouble()
      == static_cast<double>(workingSet)
    && static_cast<std::uint64_t>(elapsed)
      == expected.maximumElapsedMilliseconds
    && static_cast<std::uint64_t>(workingSet)
      == expected.maximumWorkingSetBytes;
}

bool statisticsMatch(
  const QJsonObject& object,
  const meshing::GmshWorkerResult& expected)
{
  if (!hasOnlyKeys(object, {"elapsedMilliseconds", "peakWorkingSetBytes"})
    || object.size() != 2)
  {
    return false;
  }
  const qint64 elapsed = object.value("elapsedMilliseconds").toInteger(-1);
  const qint64 peakWorkingSet = object.value("peakWorkingSetBytes").toInteger(-1);
  return elapsed >= 0 && peakWorkingSet >= 0
    && object.value("elapsedMilliseconds").toDouble()
      == static_cast<double>(elapsed)
    && object.value("peakWorkingSetBytes").toDouble()
      == static_cast<double>(peakWorkingSet)
    && static_cast<std::uint64_t>(elapsed) == expected.elapsedMilliseconds
    && static_cast<std::uint64_t>(peakWorkingSet)
      == expected.peakWorkingSetBytes;
}

ArtifactValidation validateArtifacts(
  const ActiveJob& active)
{
  if (!active.preparedJob || !active.workerResult)
  {
    return invalidArtifact("Controller has no prepared job or Worker result");
  }

  const auto& prepared = *active.preparedJob;
  const auto& worker = *active.workerResult;
  const QString reportedManifest =
    QDir::cleanPath(QDir(prepared.workspace).filePath(worker.resultPath));
  if (reportedManifest != QDir::cleanPath(prepared.resultPath))
  {
    return invalidArtifact("Worker reported an unexpected result manifest path");
  }

  const QFileInfo manifestInfo(prepared.resultPath);
  const QFileInfo meshBinaryInfo(prepared.meshBinaryPath);
  const QFileInfo qualityInfo(prepared.qualityPath);
  const QFileInfo mapResultInfo(prepared.geometryMapResultPath);
  if (!manifestInfo.isFile() || manifestInfo.isSymbolicLink()
    || manifestInfo.size() <= 0 || manifestInfo.size() > MaximumManifestBytes
    || !meshBinaryInfo.isFile() || meshBinaryInfo.isSymbolicLink()
    || meshBinaryInfo.size() <= 0
    || meshBinaryInfo.size() > MaximumNeutralMeshBytes
    || !mapResultInfo.isFile() || mapResultInfo.isSymbolicLink()
    || mapResultInfo.size() <= 0 || mapResultInfo.size() > MaximumGeometryMapBytes
    || !qualityInfo.isFile() || qualityInfo.isSymbolicLink()
    || qualityInfo.size() <= 0 || qualityInfo.size() > MaximumQualityBytes
    || worker.meshBinarySha256.size() != 64
    || worker.geometryMapResultSha256.size() != 64
    || worker.qualitySha256.size() != 64)
  {
    return invalidArtifact("Worker output files are missing, unsafe, empty, or oversized");
  }

  QFile manifestFile(prepared.resultPath);
  if (!manifestFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read result manifest: %1").arg(manifestFile.errorString()));
  }
  const QByteArray manifestBytes = manifestFile.read(MaximumManifestBytes + 1);
  if (manifestFile.error() != QFileDevice::NoError
    || manifestBytes.size() > MaximumManifestBytes
    || !manifestFile.atEnd()
    || manifestFile.size() != manifestInfo.size())
  {
    return invalidArtifact("Worker result manifest changed or failed while reading");
  }
  QJsonParseError parseError;
  const QJsonDocument manifest =
    QJsonDocument::fromJson(manifestBytes, &parseError);
  if (parseError.error != QJsonParseError::NoError || !manifest.isObject())
  {
    return invalidArtifact("Worker result manifest is not valid JSON");
  }

  const QJsonObject root = manifest.object();
  const QJsonObject counts = root.value("counts").toObject();
  const QJsonObject effectiveSettings =
    root.value("effectiveSettings").toObject();
  const QJsonObject effectiveResourceLimits =
    root.value("effectiveResourceLimits").toObject();
  const QJsonObject statistics = root.value("statistics").toObject();
  if (!hasOnlyKeys(root, {
      "experimental", "format", "jobId", "sourceGeometryRevision",
      "backendId", "backendVersion",
      "meshBinaryPath", "meshBinarySha256",
      "geometryMapResultPath", "geometryMapResultSha256",
      "qualityPath", "qualitySha256", "effectiveSettings",
      "effectiveResourceLimits", "statistics", "counts"})
    || !hasOnlyKeys(counts,
      {"nodes", "elements", "triangles", "tetrahedra"})
    || root.value("format").toString() != "gmsh-sdk-neutral-meshbin"
    || root.value("jobId").toString() != active.submission.jobId
    || root.value("sourceGeometryRevision").toInteger(-1)
      != static_cast<qint64>(active.sourceGeometryRevision)
    || root.value("backendId").toString() != "gmsh"
    || !sameSettings(worker.effectiveSettings, active.attemptSettings)
    || !settingsMatch(effectiveSettings, worker.effectiveSettings)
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
      root.value("geometryMapResultPath").toString()))
      != QDir::cleanPath(prepared.geometryMapResultPath)
    || root.value("geometryMapResultSha256").toString().compare(
      worker.geometryMapResultSha256, Qt::CaseInsensitive) != 0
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
      "Worker result manifest does not match the submitted job or control result");
  }

  QFile meshBinaryFile(prepared.meshBinaryPath);
  if (!meshBinaryFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read neutral mesh: %1").arg(meshBinaryFile.errorString()));
  }
  QCryptographicHash meshBinaryHash(QCryptographicHash::Sha256);
  std::vector<std::uint8_t> meshBinaryBytes;
  try
  {
    meshBinaryBytes.reserve(static_cast<std::size_t>(meshBinaryInfo.size()));
    while (!meshBinaryFile.atEnd())
    {
      const QByteArray chunk = meshBinaryFile.read(HashBufferBytes);
      if (chunk.isEmpty())
      {
        return invalidArtifact(meshBinaryFile.error() == QFileDevice::NoError
          ? "Neutral mesh stopped yielding data before end of file"
          : QString("Cannot hash neutral mesh: %1")
              .arg(meshBinaryFile.errorString()));
      }
      if (static_cast<std::uint64_t>(chunk.size())
        > static_cast<std::uint64_t>(MaximumNeutralMeshBytes)
          - static_cast<std::uint64_t>(meshBinaryBytes.size()))
      {
        return invalidArtifact("Neutral mesh grew beyond the byte budget while reading");
      }
      meshBinaryHash.addData(QByteArrayView(chunk));
      const auto* begin = reinterpret_cast<const std::uint8_t*>(chunk.constData());
      meshBinaryBytes.insert(
        meshBinaryBytes.end(), begin, begin + chunk.size());
    }
  }
  catch (const std::bad_alloc&)
  {
    return invalidArtifact("Neutral mesh exceeds available validation memory");
  }
  if (meshBinaryFile.size() != meshBinaryInfo.size()
    || meshBinaryBytes.size()
      != static_cast<std::size_t>(meshBinaryInfo.size()))
  {
    return invalidArtifact("Neutral mesh size changed during verification");
  }
  const QString actualMeshBinaryHash =
    QString::fromLatin1(meshBinaryHash.result().toHex());
  if (actualMeshBinaryHash.compare(
    worker.meshBinarySha256, Qt::CaseInsensitive) != 0)
  {
    return invalidArtifact(
      "Neutral mesh SHA-256 does not match the Worker result");
  }

  QFile qualityFile(prepared.qualityPath);
  if (!qualityFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read quality result: %1").arg(qualityFile.errorString()));
  }
  const QByteArray qualityBytes = qualityFile.read(MaximumQualityBytes + 1);
  if (qualityFile.error() != QFileDevice::NoError
    || qualityBytes.size() > MaximumQualityBytes
    || !qualityFile.atEnd()
    || qualityFile.size() != qualityInfo.size())
  {
    return invalidArtifact("Quality result changed or failed while reading");
  }
  const QString actualQualityHash = QString::fromLatin1(
    QCryptographicHash::hash(
      qualityBytes, QCryptographicHash::Sha256).toHex());
  if (actualQualityHash.compare(
    worker.qualitySha256, Qt::CaseInsensitive) != 0)
  {
    return invalidArtifact(
      "Quality result SHA-256 does not match the Worker result");
  }

  QBuffer qualityBuffer;
  qualityBuffer.setData(qualityBytes);
  if (!qualityBuffer.open(QIODevice::ReadOnly))
  {
    return invalidArtifact("Cannot parse the verified quality result");
  }
  meshing::MeshQualityJsonReadResult quality =
    meshing::readMeshQualityJson(qualityBuffer);
  if (!quality.succeeded()
    || quality.artifact->jobId != active.submission.jobId
    || quality.artifact->sourceGeometryRevision
      != active.sourceGeometryRevision
    || quality.artifact->triangleCount != worker.triangleCount
    || quality.artifact->tetrahedronCount != worker.tetrahedronCount
    || !quality.artifact->validForCommit)
  {
    return invalidArtifact(quality.succeeded()
      ? "Quality result identity, counts, or commit validity are invalid"
      : QString("Quality result is invalid: %1").arg(quality.detail));
  }

  QFile mapResultFile(prepared.geometryMapResultPath);
  if (!mapResultFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read geometry-map result: %1").arg(mapResultFile.errorString()));
  }
  const QByteArray mapResultBytes = mapResultFile.read(MaximumGeometryMapBytes + 1);
  if (mapResultFile.error() != QFileDevice::NoError
    || mapResultBytes.size() > MaximumGeometryMapBytes
    || !mapResultFile.atEnd()
    || mapResultFile.size() != mapResultInfo.size())
  {
    return invalidArtifact("Geometry-map result changed or failed while reading");
  }
  const QString actualMapHash = QString::fromLatin1(
    QCryptographicHash::hash(mapResultBytes, QCryptographicHash::Sha256).toHex());
  if (actualMapHash.compare(
    worker.geometryMapResultSha256, Qt::CaseInsensitive) != 0)
  {
    return invalidArtifact(
      "Geometry-map result SHA-256 does not match the Worker result");
  }

  QJsonParseError mapParseError;
  const QJsonDocument mapResultDocument =
    QJsonDocument::fromJson(mapResultBytes, &mapParseError);
  if (mapParseError.error != QJsonParseError::NoError
    || !mapResultDocument.isObject())
  {
    return invalidArtifact("Geometry-map result is not valid JSON");
  }
  const QJsonObject mapRoot = mapResultDocument.object();
  const QJsonObject mapSchema = mapRoot.value("schema").toObject();
  const QJsonArray mappedRegions = mapRoot.value("regions").toArray();
  if (!hasOnlyKeys(mapRoot,
      {"schema", "jobId", "sourceGeometryRevision", "mode", "regions", "faces"})
    || !hasOnlyKeys(mapSchema, {"name", "major", "minor"})
    || mapSchema.value("name").toString() != "cceda.geometry-map-result"
    || mapSchema.value("major").toInt(-1) != 0
    || mapSchema.value("minor").toInt(-1) != 1
    || mapRoot.value("jobId").toString() != active.submission.jobId
    || mapRoot.value("sourceGeometryRevision").toInteger(-1)
      != static_cast<qint64>(active.sourceGeometryRevision)
    || mapRoot.value("mode").toString() != modeId(active.submission.mode)
    || mappedRegions.isEmpty())
  {
    return invalidArtifact("Geometry-map result identity or schema is invalid");
  }

  const QFileInfo inputMapInfo(prepared.geometryMapPath);
  QFile inputMapFile(prepared.geometryMapPath);
  if (!inputMapInfo.isFile() || inputMapInfo.isSymbolicLink()
    || inputMapInfo.size() <= 0 || inputMapInfo.size() > MaximumGeometryMapBytes
    || !inputMapFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact("Submitted geometry map is missing, unsafe, or oversized");
  }
  const QByteArray inputMapBytes = inputMapFile.read(MaximumGeometryMapBytes + 1);
  if (inputMapFile.error() != QFileDevice::NoError
    || inputMapBytes.size() > MaximumGeometryMapBytes
    || !inputMapFile.atEnd() || inputMapFile.size() != inputMapInfo.size())
  {
    return invalidArtifact("Submitted geometry map changed or failed while reading");
  }
  const QString actualInputMapHash = QString::fromLatin1(
    QCryptographicHash::hash(inputMapBytes, QCryptographicHash::Sha256).toHex());
  if (actualInputMapHash.compare(
    prepared.geometryMapSha256, Qt::CaseInsensitive) != 0)
  {
    return invalidArtifact("Submitted geometry map SHA-256 changed after sealing");
  }

  QBuffer inputMapBuffer;
  inputMapBuffer.setData(inputMapBytes);
  if (!inputMapBuffer.open(QIODevice::ReadOnly))
  {
    return invalidArtifact("Cannot parse the verified submitted geometry map");
  }
  const meshing::GeometryMapReadLimits inputMapLimits{
    static_cast<std::uint64_t>(MaximumGeometryMapBytes),
    100'000,
    2'000'000,
    100'000,
    100'000,
    4096,
  };
  const auto inputMap = meshing::readGeometryMap(inputMapBuffer, inputMapLimits);
  if (!inputMap.succeeded()
    || mappedRegions.size()
      != static_cast<qsizetype>(inputMap.map->regions.size()))
  {
    return invalidArtifact(
      "Geometry-map result does not cover every submitted snapshot region");
  }
  std::vector<WorkerMeshArtifactRegionExpectation> expectedRegions;
  expectedRegions.reserve(inputMap.map->regions.size());
  QSet<qint64> uniqueRegionIds;
  QSet<int> uniqueVolumeTags;
  for (const QJsonValue& value : mappedRegions)
  {
    const QJsonObject mappedRegion = value.toObject();
    const qint64 regionId = mappedRegion.value("regionId").toInteger(-1);
    const auto expected = std::find_if(
      inputMap.map->regions.begin(), inputMap.map->regions.end(),
      [regionId](const meshing::GeometryMapRegion& region) {
        return region.regionId == static_cast<std::uint64_t>(regionId);
      });
    const QJsonArray volumeTags =
      mappedRegion.value("gmshVolumeEntityTags").toArray();
    if (!value.isObject()
      || !hasOnlyKeys(mappedRegion,
        {"regionId", "sourceSolidGeometryId", "sourceSolidGeometryIds",
          "gmshVolumeEntityTags"})
      || !mappedRegion.value("regionId").isDouble()
      || mappedRegion.value("regionId").toDouble()
        != static_cast<double>(regionId)
      || regionId <= 0 || uniqueRegionIds.contains(regionId)
      || expected == inputMap.map->regions.end()
      || mappedRegion.value("sourceSolidGeometryId").toString()
        != expected->solidGeometryId
      || volumeTags.isEmpty())
    {
      return invalidArtifact(
        "Geometry-map result does not match the submitted snapshot regions");
    }
    const QJsonArray sourceIds = mappedRegion.value("sourceSolidGeometryIds").toArray();
    if (active.submission.mode == domain::MeshGenerationMode::ConformalMultiRegion)
    {
      if (sourceIds.isEmpty()
        || sourceIds.size() != expected->sourceSolidGeometryIds.size())
      {
        return invalidArtifact(
          "Conformal geometry-map result is missing source Solid mappings");
      }
      for (const QString& sourceId : expected->sourceSolidGeometryIds)
      {
        bool found = false;
        for (const QJsonValue& sourceValue : sourceIds)
        {
          if (sourceValue.toString() == sourceId)
          {
            found = true;
            break;
          }
        }
        if (!found)
        {
          return invalidArtifact(
            "Conformal geometry-map result source Solid mapping changed");
        }
      }
    }
    uniqueRegionIds.insert(regionId);
    for (const QJsonValue& tagValue : volumeTags)
    {
      const int tag = tagValue.toInt(-1);
      if (!tagValue.isDouble()
        || tagValue.toDouble() != static_cast<double>(tag)
        || tag <= 0 || uniqueVolumeTags.contains(tag))
      {
        return invalidArtifact(
          "Geometry-map result contains invalid Gmsh volume tags");
      }
      uniqueVolumeTags.insert(tag);
    }
    expectedRegions.push_back({
      expected->regionId,
      expected->solidGeometryId.toStdString(),
      {},
    });
  }

  if (!inputMap.map->brepFaces.empty())
  {
    const QJsonArray mappedFaces = mapRoot.value("faces").toArray();
    if (!mapRoot.value("faces").isArray()
      || mappedFaces.size() != static_cast<qsizetype>(inputMap.map->brepFaces.size()))
    {
      return invalidArtifact(
        "Geometry-map result does not cover every submitted BREP face");
    }
    QSet<int> uniqueSurfaceTags;
    QSet<qint64> uniqueBrepFaceIndices;
    std::unordered_map<domain::MeshRegionId, std::vector<std::string>> facesByRegion;
    for (const QJsonValue& value : mappedFaces)
    {
      const QJsonObject faceObj = value.toObject();
      const int surfaceTag = faceObj.value("gmshSurfaceEntityTag").toInt(-1);
      const qint64 brepFaceIndex = faceObj.value("brepFaceIndex").toInteger(-1);
      const QJsonArray faceRegionIds = faceObj.value("regionIds").toArray();
      if (!value.isObject()
        || !hasOnlyKeys(faceObj,
          {"gmshSurfaceEntityTag", "brepFaceIndex", "sourceFaceGeometryId", "regionIds"})
        || !faceObj.value("gmshSurfaceEntityTag").isDouble()
        || faceObj.value("gmshSurfaceEntityTag").toDouble()
          != static_cast<double>(surfaceTag)
        || surfaceTag <= 0 || uniqueSurfaceTags.contains(surfaceTag)
        || !faceObj.value("brepFaceIndex").isDouble()
        || faceObj.value("brepFaceIndex").toDouble()
          != static_cast<double>(brepFaceIndex)
        || brepFaceIndex <= 0
        || static_cast<std::size_t>(brepFaceIndex) > inputMap.map->brepFaces.size()
        || uniqueBrepFaceIndices.contains(brepFaceIndex)
        || !faceObj.value("regionIds").isArray())
      {
        return invalidArtifact(
          "Geometry-map result contains invalid Gmsh surface face mappings");
      }
      const auto& expectedFace =
        inputMap.map->brepFaces.at(static_cast<std::size_t>(brepFaceIndex - 1));
      if (faceObj.value("sourceFaceGeometryId").toString()
            != expectedFace.sourceFaceGeometryId
        || faceRegionIds.size()
            != static_cast<qsizetype>(expectedFace.regionIds.size()))
      {
        return invalidArtifact(
          "Geometry-map result face mapping does not match the submitted BREP face");
      }
      for (std::size_t rIdx = 0; rIdx < expectedFace.regionIds.size(); ++rIdx)
      {
        const qint64 reportedRegion = faceRegionIds.at(static_cast<qsizetype>(rIdx)).toInteger(-1);
        if (reportedRegion <= 0
          || static_cast<std::uint64_t>(reportedRegion) != expectedFace.regionIds[rIdx])
        {
          return invalidArtifact(
            "Geometry-map result face regions do not match the submitted BREP face");
        }
        facesByRegion[expectedFace.regionIds[rIdx]].push_back(
          expectedFace.sourceFaceGeometryId.toStdString());
      }
      uniqueSurfaceTags.insert(surfaceTag);
      uniqueBrepFaceIndices.insert(brepFaceIndex);
    }
    for (auto& expectedRegion : expectedRegions)
    {
      auto found = facesByRegion.find(expectedRegion.regionId);
      if (found == facesByRegion.end() || found->second.empty())
      {
        return invalidArtifact(
          "Submitted BREP faces do not cover every mapped region");
      }
      expectedRegion.allowedFaceGeometryIds = std::move(found->second);
    }
  }

  meshing::MeshBinaryLimits meshLimits;
  meshLimits.maximumFileBytes =
    static_cast<std::uint64_t>(MaximumNeutralMeshBytes);
  WorkerMeshArtifactValidationResult meshValidation =
    validateWorkerMeshArtifact(
      meshBinaryBytes,
      {
        active.sourceGeometryRevision,
        root.value("backendId").toString().toStdString(),
        root.value("backendVersion").toString().toStdString(),
        worker.nodeCount,
        worker.triangleCount,
        worker.tetrahedronCount,
        expectedRegions,
      },
      meshLimits);
  if (!meshValidation.succeeded())
  {
    return invalidArtifact(QString::fromStdString(meshValidation.detail));
  }
  mesh_quality::MeshQualityEvaluationResult recomputed =
    mesh_quality::evaluateMeshQuality(
      *meshValidation.mesh,
      domain::MeshValidationMode::WorkerArtifact);
  if (!recomputed.succeeded() || !recomputed.report->validForCommit())
  {
    return invalidArtifact(
      "Main-process quality evaluation rejected the neutral mesh");
  }
  const meshing::MeshQualityJsonWriteResult canonicalQuality =
    meshing::writeMeshQualityJson(
      *recomputed.report, active.submission.jobId);
  if (!canonicalQuality.succeeded()
    || canonicalQuality.bytes != qualityBytes)
  {
    return invalidArtifact(canonicalQuality.succeeded()
      ? "Quality result does not match main-process evaluation"
      : QString("Cannot canonicalize recomputed quality: %1")
          .arg(canonicalQuality.detail));
  }
  std::optional<mesh_quality::MeshQualityIssueDetails> issueElementDetails =
    mesh_quality::buildMeshQualityIssueDetails(
      *meshValidation.mesh, *recomputed.report);
  if (!issueElementDetails)
  {
    return invalidArtifact(
      "Cannot bind quality issue details to the verified neutral mesh");
  }

  return {
    true,
    {},
    std::move(*meshValidation.mesh),
    std::move(*quality.artifact),
    std::move(*issueElementDetails),
    std::move(*recomputed.report),
    std::nullopt,
  };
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
  if (!hasOnlyKeys(root, {
      "experimental", "jobKind", "format", "jobId", "sourceGeometryRevision",
      "targetMeshRevision", "backendId", "backendVersion",
      "meshBinaryPath", "meshBinarySha256", "qualityPath",
      "qualitySha256", "effectiveOptimization", "effectiveResourceLimits",
      "statistics", "counts"})
    || !hasOnlyKeys(counts,
      {"nodes", "elements", "triangles", "tetrahedra"})
    || root.value("jobKind").toString() != "optimize"
    || root.value("format").toString() != "gmsh-sdk-neutral-meshbin"
    || root.value("jobId").toString() != active.jobId()
    || root.value("sourceGeometryRevision").toInteger(-1)
      != static_cast<qint64>(active.sourceGeometryRevision)
    || root.value("targetMeshRevision").toInteger(-1)
      != static_cast<qint64>(optRequest.targetMeshRevision)
    || root.value("backendId").toString() != "gmsh"
    || worker.effectiveOptimization->mode != optRequest.mode
    || worker.effectiveOptimization->maximumThreads != optRequest.maximumThreads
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

  QFile meshBinaryFile(prepared.meshBinaryPath);
  if (!meshBinaryFile.open(QIODevice::ReadOnly))
  {
    return invalidArtifact(
      QString("Cannot read optimized neutral mesh: %1")
        .arg(meshBinaryFile.errorString()));
  }
  QCryptographicHash meshBinaryHash(QCryptographicHash::Sha256);
  std::vector<std::uint8_t> meshBinaryBytes;
  try
  {
    meshBinaryBytes.reserve(static_cast<std::size_t>(meshBinaryInfo.size()));
    while (!meshBinaryFile.atEnd())
    {
      const QByteArray chunk = meshBinaryFile.read(HashBufferBytes);
      if (chunk.isEmpty())
      {
        return invalidArtifact(
          "Optimized neutral mesh stopped yielding data before end of file");
      }
      if (static_cast<std::uint64_t>(chunk.size())
        > static_cast<std::uint64_t>(MaximumNeutralMeshBytes)
          - static_cast<std::uint64_t>(meshBinaryBytes.size()))
      {
        return invalidArtifact(
          "Optimized neutral mesh grew beyond the byte budget while reading");
      }
      meshBinaryHash.addData(QByteArrayView(chunk));
      const auto* begin =
        reinterpret_cast<const std::uint8_t*>(chunk.constData());
      meshBinaryBytes.insert(meshBinaryBytes.end(), begin, begin + chunk.size());
    }
  }
  catch (const std::bad_alloc&)
  {
    return invalidArtifact("Optimized neutral mesh exceeds available memory");
  }
  if (meshBinaryFile.size() != meshBinaryInfo.size()
    || meshBinaryBytes.size() != static_cast<std::size_t>(meshBinaryInfo.size())
    || QString::fromLatin1(meshBinaryHash.result().toHex()).compare(
      worker.meshBinarySha256, Qt::CaseInsensitive) != 0)
  {
    return invalidArtifact(
      "Optimized neutral mesh SHA-256 does not match the Worker result");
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

class MeshingJobController::Implementation
{
public:
  Implementation(
    MeshingJobController* owner,
    domain::ProjectState& projectState,
    MeshingRuntimeConfiguration configuration)
    : owner_(owner)
    , projectState_(projectState)
    , configuration_(std::move(configuration))
    , workerClient_(owner)
  {
    // A QObject context makes these functor connections disconnect when the
    // controller is destroyed.
    // https://doc.qt.io/qt-6.8/qobject.html#connect-4
    QObject::connect(&preparationWatcher_,
      &QFutureWatcher<meshing::GmshJobWorkspaceResult>::finished,
      owner_,
      [this] { preparationFinished(); });
    QObject::connect(&validationWatcher_,
      &QFutureWatcher<ArtifactValidation>::finished,
      owner_,
      [this] { validationFinished(); });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::progressChanged,
      owner_, [this](const meshing::GmshWorkerProgress& progress) {
        workerProgressed(progress);
      });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::succeeded,
      owner_, [this](const meshing::GmshWorkerResult& result) {
        workerSucceeded(result);
      });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::cancelled,
      owner_, [this](const meshing::GmshWorkerCancellation& cancellation) {
        workerCancelled(cancellation);
      });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::failed,
      owner_, [this](const meshing::GmshWorkerFailure& failure) {
        workerFailed(failure);
      });
  }

  std::optional<MeshingJobFailure> submit(const MeshingJobSubmission& submission)
  {
    const domain::GeometryRevision revision = projectState_.geometryRevision();
    if (state_ != State::Idle)
    {
      return makeFailure(
        MeshingJobFailureKind::AlreadyRunning,
        submission.jobId,
        revision,
        "MESH_JOB_ALREADY_RUNNING",
        "validating",
        "This project already has an active mesh job");
    }
    if (!hasValidSubmission(submission, revision))
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        submission.jobId,
        revision,
        "MESH_INPUT_INVALID",
        "validating",
        "Meshing paths, job identity, revision, size budget, settings, or resource limits are invalid");
    }

    ActiveJob active;
    active.isOptimization = false;
    active.submission = submission;
    active.sourceGeometryRevision = revision;
    active_ = std::move(active);
    jobTimer_.start();
    lastStage_ = "initializing";
    startPreparation();
    return std::nullopt;
  }

  std::optional<MeshingJobFailure> optimize(
    const MeshOptimizationJobSubmission& submission)
  {
    const domain::GeometryRevision revision = projectState_.geometryRevision();
    if (state_ != State::Idle)
    {
      return makeFailure(
        MeshingJobFailureKind::AlreadyRunning,
        submission.jobId,
        revision,
        "MESH_JOB_ALREADY_RUNNING",
        "validating",
        "This project already has an active mesh job");
    }
    const auto currentMesh = projectState_.currentMeshHandle();
    if (!projectState_.isOwnerThread()
      || projectState_.meshState() != domain::MeshState::Ready
      || !currentMesh
      || projectState_.meshRevision() == 0)
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        submission.jobId,
        revision,
        "MESH_OPTIMIZATION_UNAVAILABLE",
        "validating",
        "A ready committed mesh is required before running mesh optimization");
    }
    if (!hasValidOptimizationSubmission(
        submission, projectState_.meshRevision(), revision))
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        submission.jobId,
        revision,
        "MESH_INPUT_INVALID",
        "validating",
        "Optimization job identity, revisions, settings, or resource limits are invalid");
    }

    ActiveJob active;
    active.isOptimization = true;
    active.optimizationSubmission = submission;
    active.preOptimizationMesh = currentMesh;
    active.sourceGeometryRevision = revision;
    active_ = std::move(active);
    jobTimer_.start();
    lastStage_ = "initializing";
    startPreparation();
    return std::nullopt;
  }

  std::optional<MeshingJobFailure> cancel(
    const QString& reason,
    int deadlineMilliseconds)
  {
    const QString cleanReason = reason.trimmed();
    if (!active_ || state_ == State::Idle || isCancelling()
      || cleanReason.isEmpty() || cleanReason.size() > 256
      || deadlineMilliseconds <= 0 || deadlineMilliseconds > 60'000)
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        active_ ? active_->jobId() : QString{},
        active_ ? active_->sourceGeometryRevision : projectState_.geometryRevision(),
        "MESH_CANCELLATION_INVALID",
        "cancelling",
        "Cancellation requires one active job, a bounded reason, and a valid deadline");
    }

    if (state_ == State::Running)
    {
      if (const auto failure =
          workerClient_.cancel(cleanReason, deadlineMilliseconds))
      {
        return makeFailure(
          MeshingJobFailureKind::InvalidRequest,
          active_->jobId(),
          active_->sourceGeometryRevision,
          failure->code,
          failure->stage,
          failure->detail,
          failure->retryable);
      }
    }

    cancellation_ = MeshingJobCancellation{
      active_->jobId(),
      active_->sourceGeometryRevision,
      cleanReason,
      lastStage_,
      false,
    };
    switch (state_)
    {
      case State::Preparing:
        state_ = State::CancellingPreparation;
        break;
      case State::Running:
        state_ = State::CancellingWorker;
        break;
      case State::Verifying:
        state_ = State::CancellingVerification;
        break;
      default:
        break;
    }
    emit owner_->cancelling(*cancellation_);
    return std::nullopt;
  }

  bool isRunning() const noexcept
  {
    return state_ != State::Idle;
  }

  bool isCancelling() const noexcept
  {
    return state_ == State::CancellingPreparation
      || state_ == State::CancellingWorker
      || state_ == State::CancellingVerification;
  }

private:
  enum class State
  {
    Idle,
    Preparing,
    Running,
    Verifying,
    CancellingPreparation,
    CancellingWorker,
    CancellingVerification,
  };

  bool hasValidSubmission(
    const MeshingJobSubmission& submission,
    domain::GeometryRevision revision) const
  {
    const QFileInfo workerInfo(configuration_.workerExecutable);
    const QFileInfo backendInfo(configuration_.backendExecutable);
    const QFileInfo brepInfo(submission.geometrySnapshotBrep);
    const QFileInfo mapInfo(submission.geometrySnapshotMap);
    return revision > 0
      && hasValidJobId(submission.jobId)
      && hasValidSettings(submission)
      && domain::isValidMeshingResourceLimits(submission.resourceLimits)
      && domain::isValidMeshingRetryPolicy(submission.retryPolicy)
      && QDir::isAbsolutePath(configuration_.jobsRoot)
      && QDir::isAbsolutePath(configuration_.workerExecutable)
      && workerInfo.isFile()
      && (configuration_.backendExecutable.isEmpty()
        || (QDir::isAbsolutePath(configuration_.backendExecutable)
          && backendInfo.isFile()))
      && !configuration_.mainBuildId.isEmpty()
      && configuration_.maximumGeometryBytes > 0
      && QDir::isAbsolutePath(submission.geometrySnapshotBrep)
      && QDir::isAbsolutePath(submission.geometrySnapshotMap)
      && brepInfo.isFile() && !brepInfo.isSymbolicLink()
      && mapInfo.isFile() && !mapInfo.isSymbolicLink()
      && isSha256(submission.geometrySnapshotSha256)
      && isSha256(submission.geometrySnapshotMapSha256);
  }

  bool hasValidOptimizationSubmission(
    const MeshOptimizationJobSubmission& submission,
    domain::MeshRevision currentMeshRevision,
    domain::GeometryRevision currentGeometryRevision) const
  {
    const QFileInfo workerInfo(configuration_.workerExecutable);
    const QFileInfo backendInfo(configuration_.backendExecutable);
    return currentGeometryRevision > 0
      && currentMeshRevision > 0
      && hasValidJobId(submission.jobId)
      && domain::isValidMeshOptimizationRequest(submission.request)
      && submission.request.targetMeshRevision == currentMeshRevision
      && submission.request.sourceGeometryRevision == currentGeometryRevision
      && domain::isValidMeshingResourceLimits(submission.resourceLimits)
      && QDir::isAbsolutePath(configuration_.jobsRoot)
      && QDir::isAbsolutePath(configuration_.workerExecutable)
      && workerInfo.isFile()
      && (configuration_.backendExecutable.isEmpty()
        || (QDir::isAbsolutePath(configuration_.backendExecutable)
          && backendInfo.isFile()))
      && !configuration_.mainBuildId.isEmpty();
  }

  bool geometryIsCurrent() const
  {
    if (!active_
      || active_->sourceGeometryRevision != projectState_.geometryRevision())
    {
      return false;
    }
    if (active_->isOptimization)
    {
      return projectState_.meshState() == domain::MeshState::Ready
        && active_->preOptimizationMesh != nullptr
        && projectState_.meshRevision() == active_->preOptimizationMesh->meshRevision;
    }
    return true;
  }

  MeshingJobFailure staleFailure() const
  {
    return makeFailure(
      MeshingJobFailureKind::StaleGeometry,
      active_->jobId(),
      active_->sourceGeometryRevision,
      "MESH_RESULT_STALE",
      "completed",
      active_->isOptimization
        ? "Geometry or committed mesh changed after this optimization job was submitted"
        : "Geometry changed after this mesh job was submitted");
  }

  std::uint32_t attemptLimit() const noexcept
  {
    if (!active_ || active_->isOptimization)
    {
      return 1;
    }
    return active_->submission.retryPolicy.automaticRetry
      ? active_->submission.retryPolicy.maximumAttempts : 1;
  }

  void startPreparation()
  {
    if (!active_)
    {
      return;
    }

    active_->preparedJob.reset();
    active_->workerResult.reset();
    state_ = State::Preparing;

    if (active_->isOptimization)
    {
      active_->attemptResourceLimits =
        active_->optimizationSubmission.resourceLimits;
      active_->workspace = QDir::cleanPath(
        QDir(configuration_.jobsRoot).filePath(active_->jobId()));
      const QString workspace = active_->workspace;
      const QString jobId = active_->jobId();
      const domain::MeshOptimizationRequest optRequest =
        active_->optimizationSubmission.request;
      const domain::MeshingResourceLimits resourceLimits =
        active_->attemptResourceLimits;
      const auto preMesh = active_->preOptimizationMesh;
      preparationWatcher_.setFuture(
        QtConcurrent::run([workspace, jobId, optRequest, resourceLimits, preMesh] {
          return prepareOptimizationWorkspace(
            workspace, jobId, optRequest, resourceLimits, preMesh);
        }));
      return;
    }

    active_->attemptSettings = active_->submission.settings;
    if (active_->attemptNumber > 1)
    {
      active_->attemptSettings.algorithm = fallbackAlgorithm(
        active_->submission.settings.algorithm);
    }
    active_->attemptResourceLimits = active_->submission.resourceLimits;
    if (active_->attemptResourceLimits.maximumElapsedMilliseconds > 0)
    {
      const std::uint64_t elapsed = static_cast<std::uint64_t>(
        std::max<qint64>(0, jobTimer_.elapsed()));
      if (elapsed >= active_->attemptResourceLimits.maximumElapsedMilliseconds)
      {
        finishFailure(makeFailure(
          MeshingJobFailureKind::WorkerFailure,
          active_->jobId(),
          active_->sourceGeometryRevision,
          "MESH_RESOURCE_LIMIT",
          "initializing",
          "The total meshing time budget was exhausted before the next attempt",
          false,
          active_->attemptNumber));
        return;
      }
      active_->attemptResourceLimits.maximumElapsedMilliseconds -= elapsed;
    }

    const QString workspaceName = active_->attemptNumber == 1
      ? active_->submission.jobId
      : QString("%1.attempt-%2")
          .arg(active_->submission.jobId)
          .arg(active_->attemptNumber);
    active_->workspace = QDir::cleanPath(
      QDir(configuration_.jobsRoot).filePath(workspaceName));
    const meshing::GmshSnapshotJobWorkspaceRequest request{
      active_->workspace,
      active_->submission.geometrySnapshotBrep,
      active_->submission.geometrySnapshotMap,
      active_->submission.geometrySnapshotSha256,
      active_->submission.geometrySnapshotMapSha256,
      active_->submission.jobId,
      active_->sourceGeometryRevision,
      active_->attemptSettings,
      active_->attemptResourceLimits,
      configuration_.maximumGeometryBytes,
      active_->submission.mode,
    };
    preparationWatcher_.setFuture(
      QtConcurrent::run([request] {
        return meshing::prepareGmshSnapshotJobWorkspace(request);
      }));
  }

  void preparationFinished()
  {
    if ((state_ != State::Preparing && state_ != State::CancellingPreparation)
      || !active_)
    {
      return;
    }
    const meshing::GmshJobWorkspaceResult result = preparationWatcher_.result();
    if (state_ == State::CancellingPreparation)
    {
      finishCancelled();
      return;
    }
    if (!result.succeeded())
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::WorkspacePreparationFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_WORKSPACE_PREPARATION_FAILED",
        "initializing",
        result.detail));
      return;
    }
    active_->preparedJob = *result.job;
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }

    state_ = State::Running;
    lastStage_ = "initializing";
    const auto startFailure = workerClient_.start({
      configuration_.workerExecutable,
      configuration_.backendExecutable,
      active_->preparedJob->workspace,
      active_->jobId(),
      active_->sourceGeometryRevision,
      configuration_.mainBuildId,
      active_->attemptResourceLimits,
      active_->isOptimization
        ? meshing::GmshWorkerJobKind::Optimize
        : meshing::GmshWorkerJobKind::Generate,
      active_->isOptimization && active_->preOptimizationMesh
        ? active_->preOptimizationMesh->meshRevision : 0,
    });
    if (startFailure)
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::WorkerFailure,
        active_->jobId(),
        active_->sourceGeometryRevision,
        startFailure->code,
        startFailure->stage,
        startFailure->detail,
        startFailure->retryable));
    }
  }

  void workerProgressed(const meshing::GmshWorkerProgress& progress)
  {
    if ((state_ == State::Running || state_ == State::CancellingWorker) && active_)
    {
      lastStage_ = progress.stage;
      active_->peakWorkingSetBytes = std::max(
        active_->peakWorkingSetBytes, progress.workingSetBytes);
      if (state_ == State::Running)
      {
        emit owner_->progressChanged({
          active_->jobId(),
          active_->sourceGeometryRevision,
          progress.stage,
          progress.percent,
          static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
          progress.workingSetBytes,
          active_->attemptNumber,
          attemptLimit(),
        });
      }
    }
  }

  void workerSucceeded(const meshing::GmshWorkerResult& result)
  {
    if (state_ != State::Running || !active_)
    {
      return;
    }
    active_->workerResult = result;
    active_->peakWorkingSetBytes = std::max(
      active_->peakWorkingSetBytes, result.peakWorkingSetBytes);
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }

    state_ = State::Verifying;
    lastStage_ = "writing-result";
    const ActiveJob active = *active_;
    validationWatcher_.setFuture(
      QtConcurrent::run([active] {
        return active.isOptimization
          ? validateOptimizationArtifacts(active)
          : validateArtifacts(active);
      }));
  }

  void workerFailed(const meshing::GmshWorkerFailure& failure)
  {
    if ((state_ != State::Running && state_ != State::CancellingWorker)
      || !active_)
    {
      return;
    }
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }
    if (state_ == State::Running
      && !active_->isOptimization
      && failure.retryable
      && active_->attemptNumber < attemptLimit())
    {
      removePublishedArtifacts();
      ++active_->attemptNumber;
      lastStage_ = "retrying";
      emit owner_->progressChanged({
        active_->jobId(),
        active_->sourceGeometryRevision,
        lastStage_,
        std::nullopt,
        static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
        active_->peakWorkingSetBytes,
        active_->attemptNumber,
        attemptLimit(),
      });
      startPreparation();
      return;
    }
    finishFailure(makeFailure(
      MeshingJobFailureKind::WorkerFailure,
      active_->jobId(),
      active_->sourceGeometryRevision,
      failure.code,
      failure.stage,
      failure.detail,
      failure.retryable,
      active_->attemptNumber,
      failure.sourceGeometryIds));
  }

  void workerCancelled(const meshing::GmshWorkerCancellation& cancellation)
  {
    if (state_ != State::CancellingWorker || !active_ || !cancellation_)
    {
      return;
    }
    cancellation_->stage = cancellation.stage;
    cancellation_->forced = cancellation.forced;
    finishCancelled();
  }

  void validationFinished()
  {
    if ((state_ != State::Verifying && state_ != State::CancellingVerification)
      || !active_
      || !active_->preparedJob || !active_->workerResult)
    {
      return;
    }
    ArtifactValidation validation = validationWatcher_.future().takeResult();
    if (state_ == State::CancellingVerification)
    {
      finishCancelled();
      return;
    }
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }
    if (!validation.valid)
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::OutputValidationFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_OUTPUT_CORRUPT",
        "writing-result",
        validation.detail));
      return;
    }

    if (active_->isOptimization)
    {
      if (!validation.optimizationResult)
      {
        finishFailure(makeFailure(
          MeshingJobFailureKind::OutputValidationFailed,
          active_->jobId(),
          active_->sourceGeometryRevision,
          "MESH_OUTPUT_CORRUPT",
          "writing-result",
          "Optimization verification did not produce an optimization summary"));
        return;
      }

      const auto& prepared = *active_->preparedJob;
      const auto& worker = *active_->workerResult;
      domain::MeshOptimizationResult optimizationResult =
        std::move(*validation.optimizationResult);
      std::shared_ptr<AcceptedMeshQuality> acceptedQuality;

      if (!optimizationResult.rolledBack)
      {
        if (!validation.mesh || !validation.quality
          || !validation.issueElementDetails)
        {
          finishFailure(makeFailure(
            MeshingJobFailureKind::OutputValidationFailed,
            active_->jobId(),
            active_->sourceGeometryRevision,
            "MESH_OUTPUT_CORRUPT",
            "writing-result",
            "Verified optimization output did not retain mesh and quality data"));
          return;
        }
        std::shared_ptr<mesh_quality::MeshQualityReport> elementMetrics;
        if (validation.qualityReport)
        {
          elementMetrics = std::make_shared<mesh_quality::MeshQualityReport>(
            std::move(*validation.qualityReport));
        }
        acceptedQuality = makeAcceptedMeshQuality(
          std::move(*validation.quality),
          std::move(*validation.issueElementDetails),
          0,
          elementMetrics);
        lastStage_ = "committing";
        if (!projectState_.commitMesh(std::move(*validation.mesh)))
        {
          finishFailure(makeFailure(
            MeshingJobFailureKind::ProjectCommitFailed,
            active_->jobId(),
            active_->sourceGeometryRevision,
            "MESH_COMMIT_REJECTED",
            "committing",
            "Project state rejected the optimized Worker mesh"));
          return;
        }
        const domain::MeshRevision committedMeshRevision =
          projectState_.meshRevision();
        acceptedQuality->meshRevision = committedMeshRevision;
        if (elementMetrics)
        {
          elementMetrics->meshRevision = committedMeshRevision;
        }
        optimizationResult.resultingMeshRevision = committedMeshRevision;
        optimizationResult.optimizedQuality.meshRevision = committedMeshRevision;
      }

      MeshOptimizationJobResult optJobResult{
        active_->jobId(),
        prepared.workspace,
        prepared.resultPath,
        prepared.meshPath,
        worker.meshSha256.toLower(),
        prepared.meshBinaryPath,
        worker.meshBinarySha256.toLower(),
        prepared.qualityPath,
        worker.qualitySha256.toLower(),
        std::move(optimizationResult),
        std::move(acceptedQuality),
        worker.nodeCount,
        worker.triangleCount,
        worker.tetrahedronCount,
        static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
        active_->peakWorkingSetBytes,
      };
      state_ = State::Idle;
      active_.reset();
      cancellation_.reset();
      emit owner_->optimizationCompleted(optJobResult);
      return;
    }

    if (!validation.mesh || !validation.quality
      || !validation.issueElementDetails)
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::OutputValidationFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_OUTPUT_CORRUPT",
        "writing-result",
        "Verified output did not retain mesh and quality data"));
      return;
    }
    std::shared_ptr<mesh_quality::MeshQualityReport> elementMetrics;
    if (validation.qualityReport)
    {
      elementMetrics = std::make_shared<mesh_quality::MeshQualityReport>(
        std::move(*validation.qualityReport));
    }
    std::shared_ptr<AcceptedMeshQuality> quality =
      makeAcceptedMeshQuality(
        std::move(*validation.quality),
        std::move(*validation.issueElementDetails),
        0,
        elementMetrics);

    lastStage_ = "committing";
    if (!projectState_.commitMesh(std::move(*validation.mesh)))
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::ProjectCommitFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_COMMIT_REJECTED",
        "committing",
        "Project state rejected the verified Worker mesh"));
      return;
    }
    const auto& prepared = *active_->preparedJob;
    const auto& worker = *active_->workerResult;
    const domain::MeshRevision committedMeshRevision =
      projectState_.meshRevision();
    quality->meshRevision = committedMeshRevision;
    if (elementMetrics)
    {
      elementMetrics->meshRevision = committedMeshRevision;
    }
    ExperimentalMeshingJobResult result{
      active_->submission.jobId,
      active_->sourceGeometryRevision,
      prepared.workspace,
      prepared.resultPath,
      prepared.meshPath,
      worker.meshSha256.toLower(),
      prepared.meshBinaryPath,
      worker.meshBinarySha256.toLower(),
      prepared.geometryMapResultPath,
      worker.geometryMapResultSha256.toLower(),
      prepared.qualityPath,
      worker.qualitySha256.toLower(),
      worker.nodeCount,
      worker.triangleCount,
      worker.tetrahedronCount,
      static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
      active_->peakWorkingSetBytes,
      committedMeshRevision,
      worker.effectiveSettings,
      worker.effectiveResourceLimits,
      quality,
      active_->attemptNumber,
    };
    state_ = State::Idle;
    active_.reset();
    cancellation_.reset();
    emit owner_->experimentalSucceeded(result);
  }

  void finishCancelled()
  {
    if (!active_ || !cancellation_)
    {
      return;
    }
    removePublishedArtifacts();
    const MeshingJobCancellation cancellation = *cancellation_;
    state_ = State::Idle;
    active_.reset();
    cancellation_.reset();
    emit owner_->cancelled(cancellation);
  }

  void finishFailure(MeshingJobFailure failure)
  {
    if (active_ && failure.attemptCount == 0)
    {
      failure.attemptCount = active_->attemptNumber;
    }
    removePublishedArtifacts();
    state_ = State::Idle;
    active_.reset();
    cancellation_.reset();
    emit owner_->failed(failure);
  }

  void removePublishedArtifacts()
  {
    if (!active_ || !active_->preparedJob)
    {
      return;
    }
    QFile::remove(active_->preparedJob->meshPath);
    QFile::remove(active_->preparedJob->meshBinaryPath);
    QFile::remove(active_->preparedJob->geometryMapResultPath);
    QFile::remove(active_->preparedJob->qualityPath);
    QFile::remove(active_->preparedJob->resultPath);
  }

  MeshingJobController* owner_ = nullptr;
  domain::ProjectState& projectState_;
  MeshingRuntimeConfiguration configuration_;
  meshing::GmshWorkerClient workerClient_;
  QFutureWatcher<meshing::GmshJobWorkspaceResult> preparationWatcher_;
  QFutureWatcher<ArtifactValidation> validationWatcher_;
  QElapsedTimer jobTimer_;
  std::optional<ActiveJob> active_;
  std::optional<MeshingJobCancellation> cancellation_;
  QString lastStage_ = "initializing";
  State state_ = State::Idle;
};

MeshingJobController::MeshingJobController(
  domain::ProjectState& projectState,
  MeshingRuntimeConfiguration configuration,
  QObject* parent)
  : QObject(parent)
  , implementation_(std::make_unique<Implementation>(
      this, projectState, std::move(configuration)))
{
}

MeshingJobController::~MeshingJobController() = default;

std::optional<MeshingJobFailure> MeshingJobController::submit(
  const MeshingJobSubmission& submission)
{
  return implementation_->submit(submission);
}

std::optional<MeshingJobFailure> MeshingJobController::optimize(
  const MeshOptimizationJobSubmission& submission)
{
  return implementation_->optimize(submission);
}

std::optional<MeshingJobFailure> MeshingJobController::cancel(
  const QString& reason,
  int deadlineMilliseconds)
{
  return implementation_->cancel(reason, deadlineMilliseconds);
}

bool MeshingJobController::isRunning() const noexcept
{
  return implementation_->isRunning();
}

bool MeshingJobController::isCancelling() const noexcept
{
  return implementation_->isCancelling();
}
}
