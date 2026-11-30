#include "application/MeshingJobControllerInternal.h"
#include "application/WorkerMeshArtifactValidator.h"

#include "meshing/GeometryMap.h"
#include "meshing/MeshConstraintProtocol.h"

#include <QBuffer>
#include <QByteArrayView>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>

namespace cceda::application::detail
{
namespace
{
QString modeId(domain::MeshGenerationMode mode)
{
  return mode == domain::MeshGenerationMode::ConformalMultiRegion
    ? QStringLiteral("conformal-multi-region")
    : QStringLiteral("independent-solids");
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

bool sameResourceLimits(
  const domain::MeshingResourceLimits& left,
  const domain::MeshingResourceLimits& right) noexcept
{
  return left.maximumElapsedMilliseconds == right.maximumElapsedMilliseconds
    && left.maximumWorkingSetBytes == right.maximumWorkingSetBytes;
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

bool readHashedNeutralMesh(
  const QString& path,
  qint64 expectedSize,
  const QString& expectedSha256,
  const QString& label,
  std::vector<std::uint8_t>& outBytes,
  QString& error)
{
  QFile meshBinaryFile(path);
  if (!meshBinaryFile.open(QIODevice::ReadOnly))
  {
    error = QString("Cannot read %1: %2").arg(label, meshBinaryFile.errorString());
    return false;
  }
  QCryptographicHash meshBinaryHash(QCryptographicHash::Sha256);
  outBytes.clear();
  try
  {
    outBytes.reserve(static_cast<std::size_t>(expectedSize));
    while (!meshBinaryFile.atEnd())
    {
      const QByteArray chunk = meshBinaryFile.read(HashBufferBytes);
      if (chunk.isEmpty())
      {
        error = meshBinaryFile.error() == QFileDevice::NoError
          ? QString("%1 stopped yielding data before end of file").arg(label)
          : QString("Cannot hash %1: %2").arg(label, meshBinaryFile.errorString());
        return false;
      }
      if (static_cast<std::uint64_t>(chunk.size())
        > static_cast<std::uint64_t>(MaximumNeutralMeshBytes)
          - static_cast<std::uint64_t>(outBytes.size()))
      {
        error = QString("%1 grew beyond the byte budget while reading").arg(label);
        return false;
      }
      meshBinaryHash.addData(QByteArrayView(chunk));
      const auto* begin = reinterpret_cast<const std::uint8_t*>(chunk.constData());
      outBytes.insert(outBytes.end(), begin, begin + chunk.size());
    }
  }
  catch (const std::bad_alloc&)
  {
    error = QString("%1 exceeds available validation memory").arg(label);
    return false;
  }
  if (meshBinaryFile.size() != expectedSize
    || outBytes.size() != static_cast<std::size_t>(expectedSize))
  {
    error = QString("%1 size changed during verification").arg(label);
    return false;
  }
  const QString actualHash = QString::fromLatin1(meshBinaryHash.result().toHex());
  if (actualHash.compare(expectedSha256, Qt::CaseInsensitive) != 0)
  {
    error = QString("%1 SHA-256 does not match the Worker result").arg(label);
    return false;
  }
  return true;
}

ArtifactValidation validateGenerationArtifacts(const ActiveJob& active)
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
      "effectiveLocalConstraints",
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

  const auto expectedConstraints =
    domain::canonicalizeMeshConstraints(active.submission.localConstraints);
  if (expectedConstraints.empty())
  {
    if (root.contains("effectiveLocalConstraints"))
    {
      return invalidArtifact(
        "Worker result manifest reported unexpected local sizing constraints");
    }
  }
  else
  {
    std::vector<domain::MeshConstraint> reportedConstraints;
    QString constraintError;
    if (!root.contains("effectiveLocalConstraints")
      || !meshing::parseMeshConstraintsArray(
        root.value("effectiveLocalConstraints"), reportedConstraints, constraintError)
      || reportedConstraints != expectedConstraints)
    {
      return invalidArtifact(
        "Worker result manifest local sizing constraints do not match the submitted job");
    }
  }

  std::vector<std::uint8_t> meshBinaryBytes;
  QString meshReadError;
  if (!readHashedNeutralMesh(
      prepared.meshBinaryPath,
      meshBinaryInfo.size(),
      worker.meshBinarySha256,
      QStringLiteral("Neutral mesh"),
      meshBinaryBytes,
      meshReadError))
  {
    return invalidArtifact(std::move(meshReadError));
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
}
