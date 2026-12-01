#include "meshing/GmshWorkerInternal.h"

#include "meshing/MeshBinaryCodec.h"
#include "meshing/MeshConstraintProtocol.h"
#include "meshing/MeshQualityJson.h"

#include <gmsh.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::meshing::worker
{
namespace
{
using MappedRegion = MappedRegionInfo;

double computeModelDiagonalMm(const GeometryMap& map) noexcept
{
  if (map.regions.empty())
  {
    return 0.0;
  }
  double minX = std::numeric_limits<double>::infinity();
  double minY = std::numeric_limits<double>::infinity();
  double minZ = std::numeric_limits<double>::infinity();
  double maxX = -std::numeric_limits<double>::infinity();
  double maxY = -std::numeric_limits<double>::infinity();
  double maxZ = -std::numeric_limits<double>::infinity();
  for (const auto& region : map.regions)
  {
    const auto& b = region.brepBoundsMm;
    minX = std::min(minX, b[0]);
    minY = std::min(minY, b[1]);
    minZ = std::min(minZ, b[2]);
    maxX = std::max(maxX, b[3]);
    maxY = std::max(maxY, b[4]);
    maxZ = std::max(maxZ, b[5]);
  }
  const double dx = maxX - minX;
  const double dy = maxY - minY;
  const double dz = maxZ - minZ;
  const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
  return std::isfinite(diag) ? diag : 0.0;
}
} // namespace

int runGenerationJob(
  const QString& jobId,
  const QString& workspace,
  const QJsonObject& requestObject,
  const QString& backendVersion,
  ControlChannel& controlChannel,
  JobTelemetry& telemetry)
{
  QString error;
  if (!hasOnlyKeys(requestObject,
      {"protocol", "jobId", "sourceGeometryRevision", "geometry", "output",
        "settings", "resourceLimits", "localConstraints"})
    || requestObject.value("jobId").toString() != jobId
    || requestObject.value("protocol").toObject().value("major").toInt(-1) != ProtocolMajor)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "request contains unknown fields or mismatched identity");
  }

  std::vector<domain::MeshConstraint> localConstraints;
  if (requestObject.contains("localConstraints"))
  {
    if (!parseMeshConstraintsArray(
        requestObject.value("localConstraints"), localConstraints, error))
    {
      return fail(jobId, "MESH_INPUT_INVALID", "initializing", error);
    }
  }

  const qint64 geometryRevision = requestObject.value("sourceGeometryRevision").toInteger(-1);
  const QJsonObject geometry = requestObject.value("geometry").toObject();
  const QJsonObject output = requestObject.value("output").toObject();
  const QJsonObject settings = requestObject.value("settings").toObject();
  const QJsonObject resourceLimits =
    requestObject.value("resourceLimits").toObject();
  const auto curvatureElements = boundedUnsignedInteger(
    settings.value("curvatureElementsPerCircle"),
    domain::MaximumCurvatureElementsPerCircle);
  const auto maximumThreads = boundedUnsignedInteger(
    settings.value("maximumThreads"),
    domain::MaximumMeshingThreads);
  const auto algorithm = meshAlgorithm(settings.value("algorithm"));
  const auto maximumElapsedMilliseconds = boundedUnsignedInteger64(
    resourceLimits.value("maximumElapsedMilliseconds"),
    domain::MaximumMeshingElapsedMilliseconds);
  const auto maximumWorkingSetBytes = boundedUnsignedInteger64(
    resourceLimits.value("maximumWorkingSetBytes"),
    domain::MaximumMeshingWorkingSetBytes);
  const QJsonObject geometrySchema = geometry.value("schema").toObject();
  const QJsonObject brep = geometry.value("brep").toObject();
  const QJsonObject geometryMapArtifact = geometry.value("map").toObject();
  if (geometryRevision <= 0
    || !hasOnlyKeys(geometry,
      {"schema", "mode", "canonicalUnit", "brep", "map"})
    || !hasOnlyKeys(geometrySchema, {"major", "minor"})
    || geometrySchema.value("major").toInt(-1) != GeometryMapSchemaMajor
    || geometrySchema.value("minor").toInt(-1) != GeometryMapSchemaMinor
    || (geometry.value("mode").toString() != "independent-solids"
      && geometry.value("mode").toString() != "conformal-multi-region")
    || geometry.value("canonicalUnit").toString() != "mm"
    || !hasOnlyKeys(brep, {"path", "sha256"})
    || !hasOnlyKeys(geometryMapArtifact, {"path", "sha256"})
    || !hasOnlyKeys(output,
      {"meshPath", "meshBinaryPath", "geometryMapResultPath",
        "qualityPath", "resultPath"})
    || !hasOnlyKeys(settings, {
      "minimumSizeMm", "maximumSizeMm", "curvatureElementsPerCircle",
      "optimizeTetrahedra", "maximumThreads", "algorithm"})
    || !settings.value("minimumSizeMm").isDouble()
    || !settings.value("maximumSizeMm").isDouble()
    || !curvatureElements || !maximumThreads || !algorithm
    || !settings.value("optimizeTetrahedra").isBool()
    || !hasOnlyKeys(resourceLimits,
      {"maximumElapsedMilliseconds", "maximumWorkingSetBytes"})
    || !maximumElapsedMilliseconds || !maximumWorkingSetBytes)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "request fields are missing or unsupported");
  }

  const QString inputRelativePath = brep.value("path").toString();
  const QString expectedInputHash = brep.value("sha256").toString();
  if (inputRelativePath != "geometry/input.brep"
    || geometryMapArtifact.value("path").toString() != "geometry/geometry-map.json"
    || output.value("meshBinaryPath").toString() != "output/result.meshbin"
    || output.value("qualityPath").toString() != "output/quality.json"
    || output.value("geometryMapResultPath").toString() != "output/geometry-map-result.json"
    || output.value("resultPath").toString() != "output/result.json")
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Snapshot request paths do not match the protocol workspace layout");
  }

  const auto inputPath = workspacePath(workspace, inputRelativePath, error);
  if (!inputPath || !QFileInfo(*inputPath).isFile())
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      inputPath ? "Input geometry does not exist" : error);
  }
  const QString actualInputHash = sha256(*inputPath, error);
  if (actualInputHash.isEmpty()
    || actualInputHash.compare(expectedInputHash, Qt::CaseInsensitive) != 0)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      error.isEmpty() ? "Input geometry SHA-256 mismatch" : error);
  }

  const auto mapPath = workspacePath(
    workspace, geometryMapArtifact.value("path").toString(), error);
  if (!mapPath || !QFileInfo(*mapPath).isFile())
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      mapPath ? "Geometry map does not exist" : error);
  }
  const QString actualMapHash = sha256(*mapPath, error);
  if (actualMapHash.isEmpty()
    || actualMapHash.compare(
      geometryMapArtifact.value("sha256").toString(), Qt::CaseInsensitive) != 0)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      error.isEmpty() ? "Geometry map SHA-256 mismatch" : error);
  }

  QFile mapFile(*mapPath);
  if (!mapFile.open(QIODevice::ReadOnly))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      QString("Cannot open geometry map: %1").arg(mapFile.errorString()));
  }
  const GeometryMapReadLimits mapLimits{
    16ULL * 1024ULL * 1024ULL,
    100'000,
    2'000'000,
    100'000,
    100'000,
    4096,
  };
  const auto parsed = readGeometryMap(mapFile, mapLimits);
  if (!parsed.succeeded()
    || parsed.map->sourceGeometryRevision != static_cast<std::uint64_t>(geometryRevision)
    || parsed.map->mode != geometry.value("mode").toString())
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      parsed.succeeded()
        ? "Geometry map revision does not match request.json"
        : QString("Geometry map is invalid: %1").arg(parsed.detail));
  }
  const GeometryMap parsedGeometryMap = *parsed.map;

  const auto resolvedGeometryMapResultPath = workspacePath(
    workspace, output.value("geometryMapResultPath").toString(), error);
  const auto meshBinaryPath = workspacePath(
    workspace, output.value("meshBinaryPath").toString(), error);
  const auto qualityPath = workspacePath(
    workspace, output.value("qualityPath").toString(), error);
  const auto resultPath = workspacePath(
    workspace, output.value("resultPath").toString(), error);
  const auto logPath = workspacePath(workspace, "logs/gmsh.log", error);
  if (!resolvedGeometryMapResultPath || !meshBinaryPath
    || !qualityPath || !resultPath || !logPath)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing", error);
  }
  const QString geometryMapResultPath = *resolvedGeometryMapResultPath;
  if (QFileInfo(*meshBinaryPath).suffix().compare("meshbin", Qt::CaseInsensitive) != 0)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Neutral mesh output must use the .meshbin extension");
  }
  if (!QDir().mkpath(QFileInfo(*meshBinaryPath).absolutePath())
    || !QDir().mkpath(QFileInfo(*qualityPath).absolutePath())
    || !QDir().mkpath(QFileInfo(*resultPath).absolutePath())
    || !QDir().mkpath(QFileInfo(geometryMapResultPath).absolutePath())
    || !QDir().mkpath(QFileInfo(*logPath).absolutePath()))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Cannot create controlled output directories");
  }

  const domain::MeshGenerationSettings effectiveSettings{
    settings.value("minimumSizeMm").toDouble(),
    settings.value("maximumSizeMm").toDouble(),
    *curvatureElements,
    settings.value("optimizeTetrahedra").toBool(),
    *maximumThreads,
    *algorithm,
  };
  const domain::MeshingResourceLimits effectiveResourceLimits{
    *maximumElapsedMilliseconds,
    *maximumWorkingSetBytes,
  };
  if (!domain::isValidMeshGenerationSettings(effectiveSettings)
    || !domain::isValidMeshingResourceLimits(effectiveResourceLimits))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Meshing settings or resource limits are outside protocol-0.1 limits");
  }

  const auto removePublishedArtifacts = [&] {
    QFile::remove(*meshBinaryPath);
    QFile::remove(geometryMapResultPath);
    QFile::remove(*qualityPath);
    QFile::remove(*resultPath);
  };
  WorkerRuntimeGuard guard(
    jobId, controlChannel, telemetry, effectiveResourceLimits, removePublishedArtifacts);

  // Order snapshot regions by their exact 1-based BREP compound Solid index.
  std::vector<const GeometryMapRegion*> orderedRegions;
  orderedRegions.reserve(parsedGeometryMap.regions.size());
  for (const auto& region : parsedGeometryMap.regions)
  {
    orderedRegions.push_back(&region);
  }
  std::sort(orderedRegions.begin(), orderedRegions.end(),
    [](const GeometryMapRegion* left, const GeometryMapRegion* right) {
      return left->brepSolidIndex < right->brepSolidIndex;
    });
  for (std::size_t index = 0; index < orderedRegions.size(); ++index)
  {
    if (orderedRegions[index]->brepSolidIndex != static_cast<std::uint64_t>(index + 1))
    {
      return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
        "Geometry map brepSolidIndex values must form a contiguous 1..N sequence");
    }
  }

  sendProgress(jobId, "loading-geometry", 15, telemetry);
  if (const auto limited = guard.checkResourceLimits("loading-geometry"))
  {
    return *limited;
  }

  std::vector<std::string> diagnosticLog;
  std::vector<int> importedVolumeTags;
  std::vector<int> importedSurfaceTags;
  const std::string nativeInputPath = QFile::encodeName(*inputPath).toStdString();
  const auto importRun = guard.runMonitored(
    "loading-geometry", 15, [&](QString& workError) -> bool {
      GmshLoggerScope loggerScope(diagnosticLog);
      gmsh::clear();
      gmsh::model::add("mesh-job");
      gmsh::vectorpair importedDimTags;
      gmsh::model::occ::importShapes(
        nativeInputPath, importedDimTags, /*highestDimOnly=*/true, "brep");
      gmsh::model::occ::synchronize();

      importedVolumeTags.clear();
      for (const auto& [dim, tag] : importedDimTags)
      {
        if (dim == 3 && tag > 0)
        {
          importedVolumeTags.push_back(tag);
        }
      }
      gmsh::vectorpair importedSurfaces;
      gmsh::model::getEntities(importedSurfaces, 2);
      importedSurfaceTags.clear();
      importedSurfaceTags.reserve(importedSurfaces.size());
      for (const auto& [dim, tag] : importedSurfaces)
      {
        if (dim == 2 && tag > 0)
        {
          importedSurfaceTags.push_back(tag);
        }
      }
      std::sort(importedSurfaceTags.begin(), importedSurfaceTags.end());
      loggerScope.finish();
      if (importedVolumeTags.empty())
      {
        workError = "Gmsh SDK imported no 3D volumes from input.brep";
        return false;
      }
      return true;
    });
  writeDiagnosticLog(*logPath, diagnosticLog);
  if (importRun.terminalExitCode)
  {
    return *importRun.terminalExitCode;
  }
  if (!importRun.succeeded)
  {
    return fail(jobId, "MESH_GEOMETRY_LOAD_FAILED", "loading-geometry",
      importRun.error.isEmpty()
        ? QStringLiteral("Gmsh SDK could not load input.brep; see logs/gmsh.log")
        : importRun.error);
  }

  sendProgress(jobId, "preparing-topology", 25, telemetry);
  if (const auto limited = guard.checkResourceLimits("preparing-topology"))
  {
    return *limited;
  }
  if (const auto cancelled = guard.checkCancellation("preparing-topology"))
  {
    return *cancelled;
  }

  // Exact Gmsh SDK dimTag provenance: bind each snapshot region directly to the
  // volume dimTag(s) returned by occ::importShapes in deterministic BREP order.
  // This resolves nested, concentric, and identical-AABB Solids without relying
  // on approximate AABB matching.
  std::vector<MappedRegion> mappedRegions;
  mappedRegions.reserve(orderedRegions.size());
  if (orderedRegions.size() == 1)
  {
    MappedRegion single;
    single.region = orderedRegions.front();
    single.volumeTags = importedVolumeTags;
    std::sort(single.volumeTags.begin(), single.volumeTags.end());
    if (!collectBoundarySurfaces(single.volumeTags, single.surfaceTags, error))
    {
      return fail(jobId, "MESH_TOPOLOGY_PREPARATION_FAILED",
        "preparing-topology", error);
    }
    mappedRegions.push_back(std::move(single));
  }
  else
  {
    if (importedVolumeTags.size() != orderedRegions.size())
    {
      return fail(jobId, "MESH_TOPOLOGY_PREPARATION_FAILED", "preparing-topology",
        QString("Gmsh SDK imported %1 volume(s) from input.brep, expected %2 snapshot region(s)")
          .arg(static_cast<qulonglong>(importedVolumeTags.size()))
          .arg(static_cast<qulonglong>(orderedRegions.size())));
    }
    for (std::size_t index = 0; index < orderedRegions.size(); ++index)
    {
      MappedRegion mapped;
      mapped.region = orderedRegions[index];
      mapped.volumeTags = {importedVolumeTags[index]};
      if (!collectBoundarySurfaces(mapped.volumeTags, mapped.surfaceTags, error))
      {
        return fail(jobId, "MESH_TOPOLOGY_PREPARATION_FAILED", "preparing-topology",
          QString("Region %1 (%2): %3")
            .arg(static_cast<qulonglong>(mapped.region->regionId))
            .arg(mapped.region->solidGeometryId, error),
          {mapped.region->solidGeometryId});
      }
      mappedRegions.push_back(std::move(mapped));
    }
  }

  std::unordered_map<int, std::string> surfaceTagToFaceId;
  QJsonArray serializedFaces;
  if (!parsedGeometryMap.brepFaces.empty())
  {
    std::unordered_map<std::uint64_t, std::vector<int>> expectedSurfaceTagsByRegion;
    for (const auto& face : parsedGeometryMap.brepFaces)
    {
      if (face.brepFaceIndex > static_cast<std::uint64_t>((std::numeric_limits<int>::max)()))
      {
        return fail(jobId, "MESH_TOPOLOGY_PREPARATION_FAILED", "preparing-topology",
          "Snapshot BREP face index exceeds the Gmsh entity tag range");
      }
      const int faceTag = static_cast<int>(face.brepFaceIndex);
      for (const std::uint64_t rId : face.regionIds)
      {
        expectedSurfaceTagsByRegion[rId].push_back(faceTag);
      }
    }
    for (auto& [rId, tags] : expectedSurfaceTagsByRegion)
    {
      std::sort(tags.begin(), tags.end());
    }

    bool surfaceTopologyExact =
      importedSurfaceTags.size() == parsedGeometryMap.brepFaces.size();
    for (std::size_t idx = 0; surfaceTopologyExact && idx < importedSurfaceTags.size(); ++idx)
    {
      if (importedSurfaceTags[idx] != static_cast<int>(idx + 1))
      {
        surfaceTopologyExact = false;
      }
    }
    for (const MappedRegion& mapped : mappedRegions)
    {
      if (!surfaceTopologyExact)
      {
        break;
      }
      const auto found = expectedSurfaceTagsByRegion.find(mapped.region->regionId);
      if (found == expectedSurfaceTagsByRegion.end()
        || found->second != mapped.surfaceTags)
      {
        surfaceTopologyExact = false;
      }
    }
    if (!surfaceTopologyExact)
    {
      return fail(jobId, "MESH_TOPOLOGY_PREPARATION_FAILED", "preparing-topology",
        QString("Gmsh SDK imported %1 surface(s) from input.brep that do not match the %2 sealed BREP face(s)")
          .arg(static_cast<qulonglong>(importedSurfaceTags.size()))
          .arg(static_cast<qulonglong>(parsedGeometryMap.brepFaces.size())));
    }

    surfaceTagToFaceId.reserve(parsedGeometryMap.brepFaces.size());
    for (const auto& face : parsedGeometryMap.brepFaces)
    {
      const int sTag = static_cast<int>(face.brepFaceIndex);
      surfaceTagToFaceId.emplace(sTag, face.sourceFaceGeometryId.toStdString());
      QJsonArray regionIdArray;
      for (const std::uint64_t rId : face.regionIds)
      {
        regionIdArray.append(static_cast<qint64>(rId));
      }
      serializedFaces.append(QJsonObject{
        {"gmshSurfaceEntityTag", sTag},
        {"brepFaceIndex", static_cast<qint64>(face.brepFaceIndex)},
        {"sourceFaceGeometryId", face.sourceFaceGeometryId},
        {"regionIds", regionIdArray},
      });
    }
  }

  std::vector<ResolvedLocalSizeConstraint> resolvedLocalConstraints;
  if (!resolveLocalSizeConstraints(
      localConstraints, mappedRegions, surfaceTagToFaceId,
      resolvedLocalConstraints, error))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "preparing-topology", error);
  }
  const double modelDiagonalMm = computeModelDiagonalMm(parsedGeometryMap);

  applyMeshGenerationOptions(effectiveSettings);

  domain::MeshModel neutralMesh;
  neutralMesh.meshRevision = 0;
  neutralMesh.sourceGeometryRevision =
    static_cast<domain::GeometryRevision>(geometryRevision);
  neutralMesh.creationTimeUtc = utcTimestamp().toStdString();
  neutralMesh.backendId = "gmsh";
  neutralMesh.backendVersion = backendVersion.toStdString();
  neutralMesh.conformity = parsedGeometryMap.mode == "conformal-multi-region"
    ? domain::MeshConformity::Conformal
    : domain::MeshConformity::NonConformal;

  std::unordered_map<std::string, domain::MeshGeometryIdIndex> internCache;
  const auto internCached = [&](const std::string& id) -> domain::MeshGeometryIdIndex {
    const auto found = internCache.find(id);
    if (found != internCache.end())
    {
      return found->second;
    }
    const auto index = neutralMesh.internGeometryId(id);
    internCache.emplace(id, index);
    return index;
  };
  const auto surfaceGeomIndexForTag =
    [&](int sTag, domain::MeshGeometryIdIndex fallback) -> domain::MeshGeometryIdIndex {
      if (surfaceTagToFaceId.empty())
      {
        return fallback;
      }
      const auto found = surfaceTagToFaceId.find(sTag);
      return found != surfaceTagToFaceId.end()
        ? internCached(found->second)
        : domain::NoMeshGeometryId;
    };

  std::uint64_t totalTriangles = 0;
  std::uint64_t totalTetrahedra = 0;
  domain::MeshNodeId nextNodeId = 1;
  domain::MeshElementId nextElementId = 1;
  QJsonArray serializedRegions;

  if (parsedGeometryMap.mode == "independent-solids")
  {
    // True per-Solid fault isolation (04-meshing-protocol.md §10): mesh each
    // Solid independently with MeshOnlyVisible=1 and a clean mesh state between
    // Solids so one defective Solid reports its exact GeometryId without
    // aborting or corrupting meshing of remaining healthy Solids.
    gmsh::vectorpair allModelEntities;
    gmsh::model::getEntities(allModelEntities);
    gmsh::option::setNumber("Mesh.MeshOnlyVisible", 1.0);
    // Keep AbortOnError=0 during per-Solid generate(3) so Gmsh always clears its
    // internal CTX::lock on error instead of throwing past lock=0 and wedging
    // subsequent Solids with "I'm busy! Ask me that later...".
    gmsh::option::setNumber("General.AbortOnError", 0.0);

    const auto reinitializeGmshForRecovery = [&]() {
      try
      {
        if (gmsh::isInitialized() != 0)
        {
          gmsh::finalize();
        }
        gmsh::initialize(0, nullptr, /*readConfigFiles=*/false, /*run=*/false);
        gmsh::option::setNumber("General.Terminal", 0.0);
        gmsh::option::setNumber("General.Verbosity", 4.0);
        gmsh::option::setNumber("General.AbortOnError", 0.0);
        gmsh::model::add("mesh-job");
        gmsh::vectorpair recoveryDimTags;
        gmsh::model::occ::importShapes(
          nativeInputPath, recoveryDimTags, /*highestDimOnly=*/true, "brep");
        gmsh::model::occ::synchronize();
        allModelEntities.clear();
        gmsh::model::getEntities(allModelEntities);
        gmsh::option::setNumber("Mesh.MeshOnlyVisible", 1.0);
      }
      catch (...)
      {
      }
    };

    QStringList failedGeometryIds;
    QStringList succeededGeometryIds;
    QStringList failureDetails;

    const std::size_t totalSolids = mappedRegions.size();
    for (std::size_t solidIndex = 0; solidIndex < totalSolids; ++solidIndex)
    {
      const MappedRegion& mapped = mappedRegions[solidIndex];
      const int percent = 30
        + static_cast<int>((40 * (solidIndex + 1)) / (std::max<std::size_t>(1, totalSolids)));
      sendProgress(jobId, "generating-volume", percent, telemetry);
      if (const auto limited = guard.checkResourceLimits("generating-volume"))
      {
        return *limited;
      }
      if (const auto cancelled = guard.checkCancellation("generating-volume"))
      {
        return *cancelled;
      }

      const std::string solidIdStd = mapped.region->solidGeometryId.toStdString();
      const auto solidGeomIndex = internCached(solidIdStd);
      std::vector<std::pair<int, domain::MeshGeometryIdIndex>> surfaceGeomPairs;
      surfaceGeomPairs.reserve(mapped.surfaceTags.size());
      for (const int sTag : mapped.surfaceTags)
      {
        const auto faceIdx = surfaceGeomIndexForTag(sTag, solidGeomIndex);
        if (faceIdx == domain::NoMeshGeometryId)
        {
          return fail(jobId, "MESH_TOPOLOGY_PREPARATION_FAILED", "preparing-topology",
            QString("Gmsh surface tag %1 has no mapped source Face GeometryId").arg(sTag));
        }
        surfaceGeomPairs.emplace_back(sTag, faceIdx);
      }
      std::uint64_t solidTriangles = 0;
      std::uint64_t solidTetrahedra = 0;
      const std::size_t nodesBefore = neutralMesh.nodes.size();
      const std::size_t elementsBefore = neutralMesh.elements.size();
      const domain::MeshNodeId nextNodeBefore = nextNodeId;
      const domain::MeshElementId nextElementBefore = nextElementId;

      const auto& bounds = mapped.region->brepBoundsMm;
      const double sdx = bounds[3] - bounds[0];
      const double sdy = bounds[4] - bounds[1];
      const double sdz = bounds[5] - bounds[2];
      const double solidDiagMm = std::sqrt(sdx * sdx + sdy * sdy + sdz * sdz);
      domain::MeshGenerationSettings solidSettings = effectiveSettings;
      if (solidSettings.maximumSizeMm == 0.0
          && std::isfinite(solidDiagMm) && solidDiagMm > 0.0
          && modelDiagonalMm > 0.0 && solidDiagMm < modelDiagonalMm)
      {
        solidSettings.maximumSizeMm =
          std::max(solidSettings.minimumSizeMm, 0.1 * solidDiagMm);
      }

      bool returnedNormally = false;
      const auto solidRun = guard.runMonitored(
        "generating-volume", percent, [&](QString& workError) -> bool {
          GmshLoggerScope loggerScope(diagnosticLog);
          gmsh::model::mesh::clear();
          gmsh::model::setVisibility(allModelEntities, 0, /*recursive=*/true);

          gmsh::vectorpair solidVolumes;
          solidVolumes.reserve(mapped.volumeTags.size());
          std::unordered_set<int> visibleVolumes;
          visibleVolumes.reserve(mapped.volumeTags.size());
          for (const int vTag : mapped.volumeTags)
          {
            solidVolumes.emplace_back(3, vTag);
            visibleVolumes.insert(vTag);
          }
          std::unordered_set<int> visibleSurfaces(
            mapped.surfaceTags.begin(), mapped.surfaceTags.end());
          if (!applyLocalSizeFields(
              resolvedLocalConstraints, solidSettings, modelDiagonalMm,
              &visibleVolumes, &visibleSurfaces, workError))
          {
            loggerScope.finish();
            returnedNormally = true;
            return false;
          }
          gmsh::model::setVisibility(solidVolumes, 1, /*recursive=*/true);

          gmsh::model::mesh::generate(3);

          QString firstGmshError;
          loggerScope.finish(&firstGmshError);
          if (!firstGmshError.isEmpty())
          {
            workError = firstGmshError;
            returnedNormally = true;
            return false;
          }

          GmshNodeCoordinateLookup nodeLookup;
          if (!nodeLookup.populate(workError))
          {
            returnedNormally = true;
            return false;
          }

          std::unordered_map<std::size_t, domain::MeshNodeId> localNodeMap;
          for (const auto& [sTag, faceGeomIndex] : surfaceGeomPairs)
          {
            if (!appendEntityElements(
                  2, sTag, GmshElementTypeTriangle3, mapped.region->regionId,
                  faceGeomIndex, solidGeomIndex, nodeLookup, localNodeMap,
                  nextNodeId, nextElementId, neutralMesh, solidTriangles, workError))
            {
              returnedNormally = true;
              return false;
            }
          }
          for (const int vTag : mapped.volumeTags)
          {
            if (!appendEntityElements(
                  3, vTag, GmshElementTypeTetrahedron4, mapped.region->regionId,
                  solidGeomIndex, solidGeomIndex, nodeLookup, localNodeMap,
                  nextNodeId, nextElementId, neutralMesh, solidTetrahedra, workError))
            {
              returnedNormally = true;
              return false;
            }
          }

          returnedNormally = true;
          if (solidTriangles == 0 || solidTetrahedra == 0)
          {
            workError = QString(
              "Solid produced incomplete mesh (%1 triangles, %2 tetrahedra)")
              .arg(static_cast<qulonglong>(solidTriangles))
              .arg(static_cast<qulonglong>(solidTetrahedra));
            return false;
          }
          return true;
        });

      if (solidRun.terminalExitCode)
      {
        writeDiagnosticLog(*logPath, diagnosticLog);
        return *solidRun.terminalExitCode;
      }

      if (!solidRun.succeeded)
      {
        neutralMesh.nodes.resize(nodesBefore);
        neutralMesh.elements.resize(elementsBefore);
        nextNodeId = nextNodeBefore;
        nextElementId = nextElementBefore;
        if (!returnedNormally)
        {
          reinitializeGmshForRecovery();
        }
        else
        {
          try
          {
            gmsh::model::mesh::clear();
          }
          catch (...)
          {
          }
        }
        const QString reason = solidRun.error.isEmpty()
          ? QStringLiteral("Gmsh failed to generate volume mesh")
          : solidRun.error;
        diagnosticLog.push_back(
          "[CCEDA] [Solid " + solidIdStd + " (region "
          + std::to_string(mapped.region->regionId) + ")] FAILED: "
          + reason.toStdString());
        failedGeometryIds.append(mapped.region->solidGeometryId);
        failureDetails.append(
          QString("%1: %2").arg(mapped.region->solidGeometryId, reason));
        continue;
      }

      totalTriangles += solidTriangles;
      totalTetrahedra += solidTetrahedra;
      neutralMesh.regions.push_back({
        mapped.region->regionId,
        sourceGeometryIds(*mapped.region),
      });
      QJsonArray serializedVolumeTags;
      for (const int vTag : mapped.volumeTags)
      {
        serializedVolumeTags.append(vTag);
      }
      serializedRegions.append(QJsonObject{
        {"regionId", static_cast<qint64>(mapped.region->regionId)},
        {"sourceSolidGeometryId", mapped.region->solidGeometryId},
        {"sourceSolidGeometryIds", QJsonArray::fromStringList(
          mapped.region->sourceSolidGeometryIds.isEmpty()
            ? QStringList{mapped.region->solidGeometryId}
            : mapped.region->sourceSolidGeometryIds)},
        {"gmshVolumeEntityTags", serializedVolumeTags},
      });
      succeededGeometryIds.append(mapped.region->solidGeometryId);
      diagnosticLog.push_back(
        "[CCEDA] [Solid " + solidIdStd + " (region "
        + std::to_string(mapped.region->regionId) + ")] SUCCEEDED: "
        + std::to_string(neutralMesh.nodes.size() - nodesBefore) + " nodes, "
        + std::to_string(solidTriangles) + " triangles, "
        + std::to_string(solidTetrahedra) + " tetrahedra");
    }

    writeDiagnosticLog(*logPath, diagnosticLog);
    if (!failedGeometryIds.isEmpty())
    {
      removePublishedArtifacts();
      const QString summary = succeededGeometryIds.isEmpty()
        ? QString("Independent meshing failed for %1 of %2 Solid(s) [%3] (%4); see logs/gmsh.log")
            .arg(failedGeometryIds.size())
            .arg(static_cast<qulonglong>(totalSolids))
            .arg(failedGeometryIds.join(", "), failureDetails.join("; "))
        : QString("Independent meshing failed for %1 of %2 Solid(s) [%3]; %4 healthy Solid(s) succeeded [%5] (%6); see logs/gmsh.log")
            .arg(failedGeometryIds.size())
            .arg(static_cast<qulonglong>(totalSolids))
            .arg(failedGeometryIds.join(", "))
            .arg(succeededGeometryIds.size())
            .arg(succeededGeometryIds.join(", "), failureDetails.join("; "));
      return fail(
        jobId,
        "MESH_VOLUME_GENERATION_FAILED",
        "generating-volume",
        summary,
        failedGeometryIds,
        succeededGeometryIds);
    }
  }
  else
  {
    // Conformal multi-region mode: mesh all imprinted regions together so shared
    // interfaces have one consistent node and Triangle3 facet set, using exact
    // dimTag provenance for region assignment.
    gmsh::option::setNumber("Mesh.MeshOnlyVisible", 0.0);
    sendProgress(jobId, "generating-volume", 35, telemetry);
    if (const auto limited = guard.checkResourceLimits("generating-volume"))
    {
      return *limited;
    }
    if (const auto cancelled = guard.checkCancellation("generating-volume"))
    {
      return *cancelled;
    }

    const auto conformalRun = guard.runMonitored(
      "generating-volume", 35, [&](QString& workError) -> bool {
        GmshLoggerScope loggerScope(diagnosticLog);
        gmsh::option::setNumber("General.AbortOnError", 0.0);
        if (!applyLocalSizeFields(
            resolvedLocalConstraints, effectiveSettings, modelDiagonalMm,
            nullptr, nullptr, workError))
        {
          loggerScope.finish();
          return false;
        }
        gmsh::model::mesh::generate(3);

        QString firstGmshError;
        loggerScope.finish(&firstGmshError);
        if (!firstGmshError.isEmpty())
        {
          workError = firstGmshError;
          return false;
        }

        GmshNodeCoordinateLookup nodeLookup;
        if (!nodeLookup.populate(workError))
        {
          return false;
        }

        std::unordered_map<std::size_t, domain::MeshNodeId> sharedNodeMap;
        std::unordered_set<int> assignedSurfaceTags;
        for (const MappedRegion& mapped : mappedRegions)
        {
          const std::string solidIdStd = mapped.region->solidGeometryId.toStdString();
          const auto solidGeomIndex = internCached(solidIdStd);
          std::uint64_t regionTriangles = 0;
          std::uint64_t regionTetrahedra = 0;

          for (const int sTag : mapped.surfaceTags)
          {
            if (!assignedSurfaceTags.insert(sTag).second)
            {
              continue;
            }
            const auto faceGeomIndex = surfaceGeomIndexForTag(sTag, solidGeomIndex);
            if (faceGeomIndex == domain::NoMeshGeometryId)
            {
              workError = QString("Gmsh surface tag %1 has no mapped source Face GeometryId")
                .arg(sTag);
              return false;
            }
            if (!appendEntityElements(
                  2, sTag, GmshElementTypeTriangle3, mapped.region->regionId,
                  faceGeomIndex, domain::NoMeshGeometryId, nodeLookup,
                  sharedNodeMap, nextNodeId, nextElementId, neutralMesh,
                  regionTriangles, workError))
            {
              return false;
            }
          }
          for (const int vTag : mapped.volumeTags)
          {
            if (!appendEntityElements(
                  3, vTag, GmshElementTypeTetrahedron4, mapped.region->regionId,
                  solidGeomIndex, domain::NoMeshGeometryId, nodeLookup,
                  sharedNodeMap, nextNodeId, nextElementId, neutralMesh,
                  regionTetrahedra, workError))
            {
              return false;
            }
          }
          if (regionTetrahedra == 0)
          {
            workError = QString("Conformal region %1 (%2) produced no tetrahedra")
              .arg(static_cast<qulonglong>(mapped.region->regionId))
              .arg(mapped.region->solidGeometryId);
            return false;
          }

          totalTriangles += regionTriangles;
          totalTetrahedra += regionTetrahedra;
          neutralMesh.regions.push_back({
            mapped.region->regionId,
            sourceGeometryIds(*mapped.region),
          });
          QJsonArray serializedVolumeTags;
          for (const int vTag : mapped.volumeTags)
          {
            serializedVolumeTags.append(vTag);
          }
          serializedRegions.append(QJsonObject{
            {"regionId", static_cast<qint64>(mapped.region->regionId)},
            {"sourceSolidGeometryId", mapped.region->solidGeometryId},
            {"sourceSolidGeometryIds", QJsonArray::fromStringList(
              mapped.region->sourceSolidGeometryIds.isEmpty()
                ? QStringList{mapped.region->solidGeometryId}
                : mapped.region->sourceSolidGeometryIds)},
            {"gmshVolumeEntityTags", serializedVolumeTags},
          });
        }

        if (totalTriangles == 0 || totalTetrahedra == 0)
        {
          workError = "Conformal mesh produced no Triangle3 or Tetrahedron4 elements";
          return false;
        }
        return true;
      });

    writeDiagnosticLog(*logPath, diagnosticLog);
    if (conformalRun.terminalExitCode)
    {
      return *conformalRun.terminalExitCode;
    }
    if (!conformalRun.succeeded)
    {
      removePublishedArtifacts();
      return fail(jobId, "MESH_VOLUME_GENERATION_FAILED", "generating-volume",
        conformalRun.error.isEmpty()
          ? QStringLiteral("Gmsh SDK conformal meshing failed; see logs/gmsh.log")
          : QString("%1; see logs/gmsh.log").arg(conformalRun.error));
    }
  }

  const qint64 totalNodes = static_cast<qint64>(neutralMesh.nodes.size());
  const qint64 totalElements =
    static_cast<qint64>(totalTriangles + totalTetrahedra);

  sendProgress(jobId, "evaluating-quality", 80, telemetry);
  if (const auto limited = guard.checkResourceLimits("evaluating-quality"))
  {
    return *limited;
  }
  const mesh_quality::MeshQualityEvaluationResult evaluated =
    mesh_quality::evaluateMeshQuality(
      neutralMesh,
      domain::MeshValidationMode::WorkerArtifact);
  if (!evaluated.succeeded() || !evaluated.report->validForCommit())
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_QUALITY_INVALID", "evaluating-quality",
      evaluated.succeeded()
        ? "Neutral mesh contains commit-blocking quality issues"
        : "Neutral mesh quality evaluation rejected the mesh structure");
  }
  const MeshQualityJsonWriteResult qualityJson =
    writeMeshQualityJson(*evaluated.report, jobId);
  if (!qualityJson.succeeded()
    || !writeByteArrayAtomically(*qualityPath, qualityJson.bytes, error))
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "evaluating-quality",
      qualityJson.succeeded() ? error : qualityJson.detail);
  }
  const QString qualityHash = sha256(*qualityPath, error);
  if (qualityHash.isEmpty())
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "evaluating-quality", error);
  }
  if (const auto cancelled = guard.checkCancellation("evaluating-quality"))
  {
    return *cancelled;
  }

  sendProgress(jobId, "writing-result", 85, telemetry);
  if (const auto limited = guard.checkResourceLimits("writing-result"))
  {
    return *limited;
  }
  const MeshBinaryWriteResult encoded = writeMeshBinary(
    neutralMesh,
    domain::MeshValidationMode::WorkerArtifact);
  if (!encoded.succeeded()
    || !writeBinaryAtomically(*meshBinaryPath, encoded.bytes, error))
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result",
      encoded.succeeded()
        ? error
        : QString("Cannot encode neutral mesh: %1")
            .arg(QString::fromStdString(encoded.detail)));
  }
  const QString meshBinaryHash = sha256(*meshBinaryPath, error);
  if (meshBinaryHash.isEmpty())
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  if (const auto cancelled = guard.checkCancellation("writing-result"))
  {
    return *cancelled;
  }

  QJsonObject geometryMapResult{
    {"schema", QJsonObject{
      {"name", "cceda.geometry-map-result"},
      {"major", 0},
      {"minor", 1},
    }},
    {"jobId", jobId},
    {"sourceGeometryRevision", geometryRevision},
    {"mode", parsedGeometryMap.mode},
    {"regions", serializedRegions},
  };
  if (!serializedFaces.isEmpty())
  {
    geometryMapResult.insert("faces", serializedFaces);
  }
  if (!writeJsonAtomically(geometryMapResultPath, geometryMapResult, error))
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  const QString geometryMapResultHash = sha256(geometryMapResultPath, error);
  if (geometryMapResultHash.isEmpty())
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }

  const QJsonObject effectiveSettingsJson{
    {"minimumSizeMm", effectiveSettings.minimumSizeMm},
    {"maximumSizeMm", effectiveSettings.maximumSizeMm},
    {"curvatureElementsPerCircle",
      static_cast<qint64>(effectiveSettings.curvatureElementsPerCircle)},
    {"optimizeTetrahedra", effectiveSettings.optimizeTetrahedra},
    {"maximumThreads", static_cast<qint64>(effectiveSettings.maximumThreads)},
    {"algorithm", meshAlgorithmId(effectiveSettings.algorithm)},
  };
  const QJsonObject effectiveResourceLimitsJson{
    {"maximumElapsedMilliseconds",
      static_cast<qint64>(effectiveResourceLimits.maximumElapsedMilliseconds)},
    {"maximumWorkingSetBytes",
      static_cast<qint64>(effectiveResourceLimits.maximumWorkingSetBytes)},
  };
  sendProgress(jobId, "completed", 100, telemetry);
  if (const auto limited = guard.checkResourceLimits("completed"))
  {
    return *limited;
  }
  const QJsonObject statistics = telemetry.statistics();
  QJsonObject result{
    {"experimental", true},
    {"format", "gmsh-sdk-neutral-meshbin"},
    {"jobId", jobId},
    {"sourceGeometryRevision", geometryRevision},
    {"backendId", "gmsh"},
    {"backendVersion", backendVersion},
    {"meshBinaryPath", output.value("meshBinaryPath").toString()},
    {"meshBinarySha256", meshBinaryHash},
    {"qualityPath", output.value("qualityPath").toString()},
    {"qualitySha256", qualityHash},
    {"effectiveSettings", effectiveSettingsJson},
    {"effectiveResourceLimits", effectiveResourceLimitsJson},
    {"statistics", statistics},
    {"counts", QJsonObject{
      {"nodes", totalNodes},
      {"elements", totalElements},
      {"triangles", static_cast<qint64>(totalTriangles)},
      {"tetrahedra", static_cast<qint64>(totalTetrahedra)},
    }},
    {"geometryMapResultPath", output.value("geometryMapResultPath").toString()},
    {"geometryMapResultSha256", geometryMapResultHash},
  };
  if (!localConstraints.empty())
  {
    result.insert(
      "effectiveLocalConstraints",
      serializeMeshConstraintsArray(localConstraints));
  }
  if (!writeJsonAtomically(*resultPath, result, error))
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  if (const auto cancelled = guard.checkCancellation("writing-result"))
  {
    return *cancelled;
  }

  QJsonObject successPayload{
    {"status", "experimental-success"},
    {"sourceGeometryRevision", geometryRevision},
    {"resultPath", output.value("resultPath").toString()},
    {"nodeCount", totalNodes},
    {"triangleCount", static_cast<qint64>(totalTriangles)},
    {"tetrahedronCount", static_cast<qint64>(totalTetrahedra)},
    {"meshBinarySha256", meshBinaryHash},
    {"qualitySha256", qualityHash},
    {"geometryMapResultSha256", geometryMapResultHash},
    {"effectiveSettings", effectiveSettingsJson},
    {"effectiveResourceLimits", effectiveResourceLimitsJson},
    {"statistics", statistics},
  };
  if (!localConstraints.empty())
  {
    successPayload.insert(
      "localConstraintCount",
      static_cast<qint64>(localConstraints.size()));
    successPayload.insert(
      "localConstraintsSha256",
      meshConstraintsProtocolSha256(localConstraints));
  }
  sendMessage("result", jobId, successPayload);
  return 0;
}
}
