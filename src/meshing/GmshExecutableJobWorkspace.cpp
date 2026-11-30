#include "meshing/GmshExecutableJobWorkspace.h"
#include "meshing/GeometryMap.h"
#include "meshing/MeshConstraintProtocol.h"

#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <cmath>
#include <limits>

namespace cceda::meshing
{
namespace
{
constexpr int ProtocolMajor = 0;
constexpr int ProtocolMinor = 1;
constexpr qint64 CopyBufferBytes = 1024 * 1024;

GmshJobWorkspaceResult fail(
  GmshJobWorkspaceErrorCode error,
  QString detail)
{
  return {
    std::nullopt,
    error,
    std::move(detail),
  };
}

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

QString algorithmId(domain::MeshGenerationAlgorithm algorithm)
{
  switch (algorithm)
  {
    case domain::MeshGenerationAlgorithm::Delaunay:
      return "delaunay";
    case domain::MeshGenerationAlgorithm::Hxt:
      return "hxt";
  }
  return {};
}

QString modeId(domain::MeshGenerationMode mode)
{
  return mode == domain::MeshGenerationMode::ConformalMultiRegion
    ? QStringLiteral("conformal-multi-region")
    : QStringLiteral("independent-solids");
}

QString optimizationModeId(domain::MeshOptimizationMode mode)
{
  return mode == domain::MeshOptimizationMode::MultiPass
    ? QStringLiteral("multi-pass")
    : QStringLiteral("standard");
}

QString optimizationBackendId(domain::MeshOptimizationBackend backend)
{
  return backend == domain::MeshOptimizationBackend::Native
    ? QStringLiteral("native")
    : QStringLiteral("gmsh");
}

bool isEmptyDirectory(const QString& path)
{
  const QDir directory(path);
  return directory.entryList(
    QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
    .isEmpty();
}

struct CopiedArtifact
{
  QString path;
  QString sha256;
  std::uint64_t bytes = 0;
};

struct ArtifactCopyResult
{
  std::optional<CopiedArtifact> artifact;
  GmshJobWorkspaceErrorCode error = GmshJobWorkspaceErrorCode::None;
  QString detail;
};

ArtifactCopyResult copyArtifact(
  const QString& sourcePath,
  const QString& destinationPath,
  const QString& expectedSha256,
  std::uint64_t maximumBytes,
  GmshJobWorkspaceErrorCode readError,
  GmshJobWorkspaceErrorCode writeError,
  QStringView label)
{
  const QFileInfo sourceInfo(sourcePath);
  if (sourceInfo.size() <= 0)
  {
    return {std::nullopt, readError, QString("Source %1 is empty").arg(label)};
  }
  if (static_cast<std::uint64_t>(sourceInfo.size()) > maximumBytes)
  {
    return {std::nullopt, GmshJobWorkspaceErrorCode::GeometryTooLarge,
      QString("Source %1 exceeds the snapshot byte budget").arg(label)};
  }

  QFile source(sourcePath);
  if (!source.open(QIODevice::ReadOnly))
  {
    return {std::nullopt, readError,
      QString("Cannot open source %1: %2").arg(label, source.errorString())};
  }
  QSaveFile output(destinationPath);
  if (!output.open(QIODevice::WriteOnly))
  {
    return {std::nullopt, writeError,
      QString("Cannot create %1 snapshot: %2").arg(label, output.errorString())};
  }

  QCryptographicHash hash(QCryptographicHash::Sha256);
  std::uint64_t copiedBytes = 0;
  while (!source.atEnd())
  {
    const QByteArray chunk = source.read(CopyBufferBytes);
    if (chunk.isEmpty() && source.error() != QFileDevice::NoError)
    {
      return {std::nullopt, readError,
        QString("Cannot read source %1: %2").arg(label, source.errorString())};
    }
    if (chunk.isEmpty())
    {
      break;
    }
    if (static_cast<std::uint64_t>(chunk.size()) > maximumBytes - copiedBytes)
    {
      return {std::nullopt, GmshJobWorkspaceErrorCode::GeometryTooLarge,
        QString("Source %1 grew beyond the snapshot byte budget").arg(label)};
    }
    if (output.write(chunk) != chunk.size())
    {
      return {std::nullopt, writeError,
        QString("Cannot write %1 snapshot: %2").arg(label, output.errorString())};
    }
    hash.addData(QByteArrayView(chunk));
    copiedBytes += static_cast<std::uint64_t>(chunk.size());
  }
  if (copiedBytes != static_cast<std::uint64_t>(sourceInfo.size()))
  {
    return {std::nullopt, readError,
      QString("Source %1 size changed while preparing the job").arg(label)};
  }

  const QString actualSha256 = QString::fromLatin1(hash.result().toHex());
  if (actualSha256 != expectedSha256)
  {
    return {std::nullopt, GmshJobWorkspaceErrorCode::SnapshotHashMismatch,
      QString("Source %1 SHA-256 does not match snapshot metadata").arg(label)};
  }
  if (!output.commit())
  {
    return {std::nullopt, writeError,
      QString("Cannot publish %1 snapshot: %2").arg(label, output.errorString())};
  }
  return {CopiedArtifact{destinationPath, actualSha256, copiedBytes},
    GmshJobWorkspaceErrorCode::None, {}};
}
}

GmshJobWorkspaceResult prepareGmshSnapshotJobWorkspace(
  const GmshSnapshotJobWorkspaceRequest& request)
{
  const QFileInfo brepInfo(request.sourceBrep);
  const QFileInfo mapInfo(request.sourceGeometryMap);
  const QFileInfo workspaceInfo(request.workspace);
  const bool revisionFitsJson = request.sourceGeometryRevision
    <= static_cast<domain::GeometryRevision>(std::numeric_limits<qint64>::max());
  if (!QDir::isAbsolutePath(request.workspace)
    || !QDir::isAbsolutePath(request.sourceBrep)
    || !QDir::isAbsolutePath(request.sourceGeometryMap)
    || !brepInfo.isFile() || brepInfo.isSymbolicLink()
    || brepInfo.suffix().compare("brep", Qt::CaseInsensitive) != 0
    || !mapInfo.isFile() || mapInfo.isSymbolicLink()
    || mapInfo.fileName() != "geometry-map.json"
    || !isSha256(request.expectedGeometrySha256)
    || !isSha256(request.expectedGeometryMapSha256)
    || !hasValidJobId(request.jobId)
    || request.sourceGeometryRevision == 0
    || !revisionFitsJson
    || !domain::isValidMeshGenerationMode(request.mode)
    || request.maximumSnapshotBytes == 0
    || !domain::isValidMeshGenerationSettings(request.settings)
    || !domain::isValidMeshingResourceLimits(request.resourceLimits)
    || !domain::isValidMeshConstraintList(request.localConstraints)
    || (workspaceInfo.exists()
      && (!workspaceInfo.isDir() || workspaceInfo.isSymbolicLink())))
  {
    return fail(GmshJobWorkspaceErrorCode::InvalidRequest,
      "Workspace, snapshot inputs, identity, revision, budget, or settings are invalid");
  }
  if (workspaceInfo.exists() && !isEmptyDirectory(request.workspace))
  {
    return fail(GmshJobWorkspaceErrorCode::WorkspaceNotEmpty,
      "Job workspace must be empty");
  }
  if (brepInfo.size() <= 0 || mapInfo.size() <= 0)
  {
    return fail(GmshJobWorkspaceErrorCode::GeometryReadFailed,
      "Snapshot artifacts must be non-empty");
  }
  const auto brepBytes = static_cast<std::uint64_t>(brepInfo.size());
  const auto mapBytes = static_cast<std::uint64_t>(mapInfo.size());
  if (brepBytes > request.maximumSnapshotBytes
    || mapBytes > request.maximumSnapshotBytes - brepBytes)
  {
    return fail(GmshJobWorkspaceErrorCode::GeometryTooLarge,
      "Source snapshot exceeds the combined byte budget");
  }

  const QString workspace = QDir::cleanPath(request.workspace);
  const QDir root(workspace);
  if (!QDir().mkpath(root.filePath("geometry"))
    || !QDir().mkpath(root.filePath("output"))
    || !QDir().mkpath(root.filePath("logs")))
  {
    return fail(GmshJobWorkspaceErrorCode::DirectoryCreationFailed,
      "Cannot create controlled job workspace directories");
  }

  const ArtifactCopyResult brep = copyArtifact(
    request.sourceBrep,
    root.filePath("geometry/input.brep"),
    request.expectedGeometrySha256,
    request.maximumSnapshotBytes,
    GmshJobWorkspaceErrorCode::GeometryReadFailed,
    GmshJobWorkspaceErrorCode::GeometryWriteFailed,
    u"BREP");
  if (!brep.artifact)
  {
    return fail(brep.error, brep.detail);
  }
  const ArtifactCopyResult map = copyArtifact(
    request.sourceGeometryMap,
    root.filePath("geometry/geometry-map.json"),
    request.expectedGeometryMapSha256,
    request.maximumSnapshotBytes - brep.artifact->bytes,
    GmshJobWorkspaceErrorCode::GeometryMapReadFailed,
    GmshJobWorkspaceErrorCode::GeometryMapWriteFailed,
    u"geometry map");
  if (!map.artifact)
  {
    return fail(map.error, map.detail);
  }

  GeometryMapReadLimits mapLimits;
  mapLimits.maximumInputBytes = map.artifact->bytes;
  mapLimits.maximumRegions = map.artifact->bytes;
  mapLimits.maximumFaceReferences = map.artifact->bytes;
  mapLimits.maximumSharedFaceCandidates = map.artifact->bytes;
  mapLimits.maximumExclusions = map.artifact->bytes;
  mapLimits.maximumIdentityCharacters = map.artifact->bytes;
  QFile copiedMap(map.artifact->path);
  if (!copiedMap.open(QIODevice::ReadOnly))
  {
    return fail(GmshJobWorkspaceErrorCode::GeometryMapReadFailed,
      QString("Cannot reopen copied geometry map: %1").arg(copiedMap.errorString()));
  }
  const GeometryMapReadResult parsed = readGeometryMap(copiedMap, mapLimits);
  if (!parsed.succeeded()
    || parsed.map->sourceGeometryRevision != request.sourceGeometryRevision
    || parsed.map->mode != modeId(request.mode))
  {
    return fail(GmshJobWorkspaceErrorCode::GeometryMapInvalid,
      parsed.succeeded()
        ? "Geometry map revision does not match the submitted revision"
        : QString("Geometry map is invalid: %1").arg(parsed.detail));
  }

  const QString requestPath = root.filePath("request.json");
  QJsonObject requestJson{
    {"protocol", QJsonObject{{"major", ProtocolMajor}, {"minor", ProtocolMinor}}},
    {"jobId", request.jobId},
    {"sourceGeometryRevision", static_cast<qint64>(request.sourceGeometryRevision)},
    {"geometry", QJsonObject{
      {"schema", QJsonObject{{"major", GeometryMapSchemaMajor},
        {"minor", GeometryMapSchemaMinor}}},
      {"mode", modeId(request.mode)},
      {"canonicalUnit", "mm"},
      {"brep", QJsonObject{{"path", "geometry/input.brep"},
        {"sha256", brep.artifact->sha256}}},
      {"map", QJsonObject{{"path", "geometry/geometry-map.json"},
        {"sha256", map.artifact->sha256}}},
    }},
    {"output", QJsonObject{
      {"meshBinaryPath", "output/result.meshbin"},
      {"geometryMapResultPath", "output/geometry-map-result.json"},
      {"resultPath", "output/result.json"},
      {"qualityPath", "output/quality.json"},
    }},
    {"settings", QJsonObject{
      {"minimumSizeMm", request.settings.minimumSizeMm},
      {"maximumSizeMm", request.settings.maximumSizeMm},
      {"curvatureElementsPerCircle",
        static_cast<qint64>(request.settings.curvatureElementsPerCircle)},
      {"optimizeTetrahedra", request.settings.optimizeTetrahedra},
      {"maximumThreads",
        static_cast<qint64>(request.settings.maximumThreads)},
      {"algorithm", algorithmId(request.settings.algorithm)},
    }},
    {"resourceLimits", QJsonObject{
      {"maximumElapsedMilliseconds",
        static_cast<qint64>(request.resourceLimits.maximumElapsedMilliseconds)},
      {"maximumWorkingSetBytes",
        static_cast<qint64>(request.resourceLimits.maximumWorkingSetBytes)},
    }},
  };
  if (!request.localConstraints.empty())
  {
    requestJson.insert(
      "localConstraints",
      serializeMeshConstraintsArray(request.localConstraints));
  }
  const QByteArray requestBytes =
    QJsonDocument(requestJson).toJson(QJsonDocument::Indented);
  QSaveFile requestOutput(requestPath);
  if (!requestOutput.open(QIODevice::WriteOnly)
    || requestOutput.write(requestBytes) != requestBytes.size()
    || !requestOutput.commit())
  {
    return fail(GmshJobWorkspaceErrorCode::RequestWriteFailed,
      QString("Cannot seal request.json: %1").arg(requestOutput.errorString()));
  }

  return {
    PreparedGmshExecutableJob{
      workspace,
      requestPath,
      brep.artifact->path,
      brep.artifact->sha256,
      map.artifact->path,
      map.artifact->sha256,
      {},
      {},
      {},
      root.filePath("output/result.meshbin"),
      root.filePath("output/geometry-map-result.json"),
      root.filePath("output/quality.json"),
      root.filePath("output/result.json"),
    },
    GmshJobWorkspaceErrorCode::None,
    {},
  };
}

GmshJobWorkspaceResult prepareGmshOptimizeJobWorkspace(
  const GmshOptimizeJobWorkspaceRequest& request)
{
  const QFileInfo meshBinaryInfo(request.sourceMeshBinary);
  const QFileInfo workspaceInfo(request.workspace);
  const bool revisionFitsJson =
    request.optimization.sourceGeometryRevision
      <= static_cast<domain::GeometryRevision>(std::numeric_limits<qint64>::max())
    && request.optimization.targetMeshRevision
      <= static_cast<domain::MeshRevision>(std::numeric_limits<qint64>::max());
  if (!QDir::isAbsolutePath(request.workspace)
    || !QDir::isAbsolutePath(request.sourceMeshBinary)
    || !meshBinaryInfo.isFile() || meshBinaryInfo.isSymbolicLink()
    || meshBinaryInfo.suffix().compare("meshbin", Qt::CaseInsensitive) != 0
    || !isSha256(request.expectedMeshBinarySha256)
    || !hasValidJobId(request.jobId)
    || !revisionFitsJson
    || request.maximumMeshBinaryBytes == 0
    || !domain::isValidMeshOptimizationRequest(request.optimization)
    || !domain::isValidMeshingResourceLimits(request.resourceLimits)
    || (workspaceInfo.exists()
      && (!workspaceInfo.isDir() || workspaceInfo.isSymbolicLink())))
  {
    return fail(GmshJobWorkspaceErrorCode::InvalidRequest,
      "Workspace, input mesh, identity, revisions, budget, or optimization settings are invalid");
  }
  if (workspaceInfo.exists() && !isEmptyDirectory(request.workspace))
  {
    return fail(GmshJobWorkspaceErrorCode::WorkspaceNotEmpty,
      "Job workspace must be empty");
  }
  if (meshBinaryInfo.size() <= 0)
  {
    return fail(GmshJobWorkspaceErrorCode::GeometryReadFailed,
      "Input neutral mesh must be non-empty");
  }
  if (static_cast<std::uint64_t>(meshBinaryInfo.size())
    > request.maximumMeshBinaryBytes)
  {
    return fail(GmshJobWorkspaceErrorCode::GeometryTooLarge,
      "Input neutral mesh exceeds the byte budget");
  }

  const QString workspace = QDir::cleanPath(request.workspace);
  const QDir root(workspace);
  if (!QDir().mkpath(root.filePath("mesh"))
    || !QDir().mkpath(root.filePath("output"))
    || !QDir().mkpath(root.filePath("logs")))
  {
    return fail(GmshJobWorkspaceErrorCode::DirectoryCreationFailed,
      "Cannot create controlled optimization workspace directories");
  }

  const ArtifactCopyResult inputMesh = copyArtifact(
    request.sourceMeshBinary,
    root.filePath("mesh/input.meshbin"),
    request.expectedMeshBinarySha256,
    request.maximumMeshBinaryBytes,
    GmshJobWorkspaceErrorCode::GeometryReadFailed,
    GmshJobWorkspaceErrorCode::GeometryWriteFailed,
    u"neutral mesh");
  if (!inputMesh.artifact)
  {
    return fail(inputMesh.error, inputMesh.detail);
  }

  const QString requestPath = root.filePath("request.json");
  const QJsonObject requestJson{
    {"protocol", QJsonObject{{"major", ProtocolMajor}, {"minor", ProtocolMinor}}},
    {"jobKind", "optimize"},
    {"jobId", request.jobId},
    {"sourceGeometryRevision",
      static_cast<qint64>(request.optimization.sourceGeometryRevision)},
    {"targetMeshRevision",
      static_cast<qint64>(request.optimization.targetMeshRevision)},
    {"input", QJsonObject{
      {"meshBinaryPath", "mesh/input.meshbin"},
      {"sha256", inputMesh.artifact->sha256},
    }},
    {"output", QJsonObject{
      {"meshBinaryPath", "output/result.meshbin"},
      {"resultPath", "output/result.json"},
      {"qualityPath", "output/quality.json"},
    }},
    {"optimization", QJsonObject{
      {"mode", optimizationModeId(request.optimization.mode)},
      {"maximumThreads",
        static_cast<qint64>(request.optimization.maximumThreads)},
      {"backend", optimizationBackendId(request.optimization.backend)},
    }},
    {"resourceLimits", QJsonObject{
      {"maximumElapsedMilliseconds",
        static_cast<qint64>(request.resourceLimits.maximumElapsedMilliseconds)},
      {"maximumWorkingSetBytes",
        static_cast<qint64>(request.resourceLimits.maximumWorkingSetBytes)},
    }},
  };
  const QByteArray requestBytes =
    QJsonDocument(requestJson).toJson(QJsonDocument::Indented);
  QSaveFile requestOutput(requestPath);
  if (!requestOutput.open(QIODevice::WriteOnly)
    || requestOutput.write(requestBytes) != requestBytes.size()
    || !requestOutput.commit())
  {
    return fail(GmshJobWorkspaceErrorCode::RequestWriteFailed,
      QString("Cannot seal optimization request.json: %1")
        .arg(requestOutput.errorString()));
  }

  return {
    PreparedGmshExecutableJob{
      workspace,
      requestPath,
      {},
      {},
      {},
      {},
      inputMesh.artifact->path,
      inputMesh.artifact->sha256,
      {},
      root.filePath("output/result.meshbin"),
      {},
      root.filePath("output/quality.json"),
      root.filePath("output/result.json"),
    },
    GmshJobWorkspaceErrorCode::None,
    {},
  };
}

}
