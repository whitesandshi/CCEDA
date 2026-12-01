#include "meshing/GmshWorkerInternal.h"

#include "meshing/MeshBinaryCodec.h"
#include "meshing/MeshQualityJson.h"

#include <gmsh.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::meshing::worker
{
GmshSdkSession::GmshSdkSession()
{
  gmsh::initialize(0, nullptr, /*readConfigFiles=*/false, /*run=*/false);
  gmsh::option::setNumber("General.Terminal", 0.0);
  gmsh::option::setNumber("General.Verbosity", 4.0);
  gmsh::option::setNumber("General.AbortOnError", 2.0);
  initialized_ = true;
}

GmshSdkSession::~GmshSdkSession()
{
  if (initialized_ && gmsh::isInitialized() != 0)
  {
    try
    {
      gmsh::finalize();
    }
    catch (...)
    {
    }
  }
}

void drainGmshLogger(std::vector<std::string>& sink)
{
  try
  {
    std::vector<std::string> batch;
    gmsh::logger::get(batch);
    sink.insert(sink.end(),
      std::make_move_iterator(batch.begin()),
      std::make_move_iterator(batch.end()));
  }
  catch (...)
  {
  }
}

GmshLoggerScope::GmshLoggerScope(std::vector<std::string>& sink)
  : sink_(sink)
{
  try
  {
    gmsh::logger::start();
    active_ = true;
  }
  catch (...)
  {
  }
}

GmshLoggerScope::~GmshLoggerScope()
{
  finish(nullptr);
}

void GmshLoggerScope::finish(QString* outFirstError)
{
  if (!active_)
  {
    return;
  }
  active_ = false;
  const std::size_t beforeCount = sink_.size();
  drainGmshLogger(sink_);
  if (outFirstError != nullptr && outFirstError->isEmpty())
  {
    for (std::size_t i = beforeCount; i < sink_.size(); ++i)
    {
      const std::string& line = sink_[i];
      if (line.rfind("Error: ", 0) == 0 && line.rfind("Error: ---", 0) != 0)
      {
        *outFirstError = QString::fromStdString(line.substr(7));
        break;
      }
    }
  }
  try
  {
    gmsh::logger::stop();
  }
  catch (...)
  {
  }
}

bool GmshNodeCoordinateLookup::populate(QString& error)
{
  std::vector<std::size_t> nodeTags;
  std::vector<double> parametricCoords;
  gmsh::model::mesh::getNodes(
    nodeTags, coords, parametricCoords, -1, -1, false, false);
  if (nodeTags.empty() || coords.size() != nodeTags.size() * 3)
  {
    error = "Gmsh produced no mesh nodes or malformed node coordinate arrays";
    return false;
  }

  std::size_t maxTag = 0;
  for (const std::size_t tag : nodeTags)
  {
    if (tag == 0)
    {
      error = "Gmsh returned a zero node tag";
      return false;
    }
    maxTag = (std::max)(maxTag, tag);
  }

  constexpr std::size_t InvalidIndex = (std::numeric_limits<std::size_t>::max)();
  useDense = maxTag <= nodeTags.size() * 4 + 1024;
  if (useDense)
  {
    denseIndex.assign(maxTag + 1, InvalidIndex);
    for (std::size_t i = 0; i < nodeTags.size(); ++i)
    {
      if (denseIndex[nodeTags[i]] != InvalidIndex)
      {
        error = "Gmsh returned duplicate node tags";
        return false;
      }
      denseIndex[nodeTags[i]] = i;
    }
  }
  else
  {
    sparseIndex.reserve(nodeTags.size());
    for (std::size_t i = 0; i < nodeTags.size(); ++i)
    {
      if (!sparseIndex.emplace(nodeTags[i], i).second)
      {
        error = "Gmsh returned duplicate node tags";
        return false;
      }
    }
  }
  return true;
}

std::optional<std::array<double, 3>> GmshNodeCoordinateLookup::find(
  std::size_t gmshNodeTag) const noexcept
{
  constexpr std::size_t InvalidIndex = (std::numeric_limits<std::size_t>::max)();
  std::size_t idx = InvalidIndex;
  if (useDense)
  {
    if (gmshNodeTag < denseIndex.size())
    {
      idx = denseIndex[gmshNodeTag];
    }
  }
  else
  {
    const auto found = sparseIndex.find(gmshNodeTag);
    if (found != sparseIndex.end())
    {
      idx = found->second;
    }
  }
  if (idx == InvalidIndex)
  {
    return std::nullopt;
  }
  const std::size_t base = idx * 3;
  return std::array<double, 3>{coords[base], coords[base + 1], coords[base + 2]};
}

bool collectBoundarySurfaces(
  const std::vector<int>& volumeTags,
  std::vector<int>& outSurfaceTags,
  QString& error)
{
  gmsh::vectorpair volumeDimTags;
  volumeDimTags.reserve(volumeTags.size());
  for (const int tag : volumeTags)
  {
    volumeDimTags.emplace_back(3, tag);
  }
  gmsh::vectorpair boundary;
  gmsh::model::getBoundary(
    volumeDimTags, boundary, /*combined=*/false, /*oriented=*/false, /*recursive=*/false);
  std::unordered_set<int> uniqueSurfaces;
  outSurfaceTags.clear();
  for (const auto& [dim, tag] : boundary)
  {
    if (dim != 2)
    {
      continue;
    }
    const int absTag = std::abs(tag);
    if (absTag <= 0)
    {
      continue;
    }
    if (uniqueSurfaces.insert(absTag).second)
    {
      outSurfaceTags.push_back(absTag);
    }
  }
  std::sort(outSurfaceTags.begin(), outSurfaceTags.end());
  if (outSurfaceTags.empty())
  {
    error = "Imported Gmsh volume has no boundary Surfaces";
    return false;
  }
  return true;
}

bool appendEntityElements(
  int entityDim,
  int entityTag,
  int expectedElementType,
  domain::MeshRegionId regionId,
  domain::MeshGeometryIdIndex elementGeometryIndex,
  domain::MeshGeometryIdIndex nodeGeometryIndex,
  const GmshNodeCoordinateLookup& nodeLookup,
  std::unordered_map<std::size_t, domain::MeshNodeId>& gmshToNeutralNodeId,
  domain::MeshNodeId& nextNodeId,
  domain::MeshElementId& nextElementId,
  domain::MeshModel& mesh,
  std::uint64_t& addedCount,
  QString& error)
{
  std::vector<int> elementTypes;
  std::vector<std::vector<std::size_t>> elementTags;
  std::vector<std::vector<std::size_t>> elementNodeTags;
  gmsh::model::mesh::getElements(
    elementTypes, elementTags, elementNodeTags, entityDim, entityTag);

  const std::size_t nodesPerElement =
    expectedElementType == GmshElementTypeTriangle3 ? 3 : 4;
  const domain::MeshElementType neutralType =
    expectedElementType == GmshElementTypeTriangle3
      ? domain::MeshElementType::Triangle3
      : domain::MeshElementType::Tetrahedron4;

  for (std::size_t t = 0; t < elementTypes.size(); ++t)
  {
    if (elementTypes[t] != expectedElementType)
    {
      continue;
    }
    const auto& tags = elementTags[t];
    const auto& nodes = elementNodeTags[t];
    if (nodes.size() != tags.size() * nodesPerElement)
    {
      error = "Gmsh element connectivity length mismatch";
      return false;
    }
    if (mesh.elements.size() + tags.size() > MaximumNeutralElements)
    {
      error = "Generated mesh exceeds neutral element budget";
      return false;
    }

    for (std::size_t e = 0; e < tags.size(); ++e)
    {
      domain::MeshElement element;
      element.id = nextElementId++;
      element.type = neutralType;
      element.geometryIdIndex = elementGeometryIndex;
      element.regionId = regionId;
      element.nodeIds = {0, 0, 0, 0};

      for (std::size_t local = 0; local < nodesPerElement; ++local)
      {
        const std::size_t gmshTag = nodes[e * nodesPerElement + local];
        auto mapped = gmshToNeutralNodeId.find(gmshTag);
        if (mapped == gmshToNeutralNodeId.end())
        {
          if (mesh.nodes.size() >= MaximumNeutralNodes)
          {
            error = "Generated mesh exceeds neutral node budget";
            return false;
          }
          const auto coords = nodeLookup.find(gmshTag);
          if (!coords
            || !std::isfinite((*coords)[0])
            || !std::isfinite((*coords)[1])
            || !std::isfinite((*coords)[2]))
          {
            error = "Gmsh element references a missing or non-finite node";
            return false;
          }
          const domain::MeshNodeId assignedId = nextNodeId++;
          mesh.nodes.push_back({
            assignedId,
            (*coords)[0],
            (*coords)[1],
            (*coords)[2],
            nodeGeometryIndex,
          });
          mapped = gmshToNeutralNodeId.emplace(gmshTag, assignedId).first;
        }
        element.nodeIds[local] = mapped->second;
      }

      mesh.elements.push_back(element);
      ++addedCount;
    }
  }
  return true;
}

void applyMeshGenerationOptions(const domain::MeshGenerationSettings& settings)
{
  gmsh::option::setNumber(
    "Mesh.Algorithm3D",
    settings.algorithm == domain::MeshGenerationAlgorithm::Hxt
      ? static_cast<double>(GmshAlgo3DHxt)
      : static_cast<double>(GmshAlgo3DDelaunay));
  gmsh::option::setNumber(
    "Mesh.MeshSizeMin",
    settings.minimumSizeMm > 0.0 ? settings.minimumSizeMm : 0.0);
  gmsh::option::setNumber(
    "Mesh.MeshSizeMax",
    settings.maximumSizeMm > 0.0 ? settings.maximumSizeMm : 1.0e22);
  gmsh::option::setNumber(
    "Mesh.MeshSizeFromCurvature",
    static_cast<double>(settings.curvatureElementsPerCircle));
  gmsh::option::setNumber("Mesh.Optimize", 1.0);
  if (settings.optimizeTetrahedra)
  {
    gmsh::option::setNumber("Mesh.OptimizeThreshold", 0.3);
  }
  gmsh::option::setNumber(
    "General.NumThreads",
    static_cast<double>(settings.maximumThreads));
}

int runOptimizationJob(
  const QString& jobId,
  const QString& workspace,
  const QJsonObject& requestObject,
  const QString& backendVersion,
  ControlChannel& controlChannel,
  JobTelemetry& telemetry)
{
  QString error;
  if (!hasOnlyKeys(requestObject,
      {"protocol", "jobKind", "jobId", "sourceGeometryRevision",
        "targetMeshRevision", "input", "output", "optimization",
        "resourceLimits"})
    || requestObject.value("jobId").toString() != jobId
    || requestObject.value("protocol").toObject().value("major").toInt(-1)
      != ProtocolMajor)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Optimization request contains unknown fields or mismatched identity");
  }

  const qint64 geometryRevision =
    requestObject.value("sourceGeometryRevision").toInteger(-1);
  const qint64 targetMeshRevision =
    requestObject.value("targetMeshRevision").toInteger(-1);
  const QJsonObject input = requestObject.value("input").toObject();
  const QJsonObject output = requestObject.value("output").toObject();
  const QJsonObject optimizationJson =
    requestObject.value("optimization").toObject();
  const QJsonObject resourceLimits =
    requestObject.value("resourceLimits").toObject();
  const QString optModeId = optimizationJson.value("mode").toString();
  const std::optional<domain::MeshOptimizationMode> optMode =
    optModeId == "standard"
      ? std::optional(domain::MeshOptimizationMode::Standard)
      : optModeId == "multi-pass"
        ? std::optional(domain::MeshOptimizationMode::MultiPass)
        : std::nullopt;
  const auto optThreads = boundedUnsignedInteger(
    optimizationJson.value("maximumThreads"),
    domain::MaximumMeshingThreads);
  const auto maximumElapsedMilliseconds = boundedUnsignedInteger64(
    resourceLimits.value("maximumElapsedMilliseconds"),
    domain::MaximumMeshingElapsedMilliseconds);
  const auto maximumWorkingSetBytes = boundedUnsignedInteger64(
    resourceLimits.value("maximumWorkingSetBytes"),
    domain::MaximumMeshingWorkingSetBytes);

  if (geometryRevision <= 0 || targetMeshRevision <= 0
    || !hasOnlyKeys(input, {"meshBinaryPath", "sha256"})
    || !hasOnlyKeys(output,
      {"meshPath", "meshBinaryPath", "qualityPath", "resultPath"})
    || !hasOnlyKeys(optimizationJson, {"mode", "maximumThreads", "backend"})
    || (optimizationJson.contains("backend")
      && optimizationJson.value("backend").toString() != "gmsh")
    || !optMode || !optThreads
    || !hasOnlyKeys(resourceLimits,
      {"maximumElapsedMilliseconds", "maximumWorkingSetBytes"})
    || !maximumElapsedMilliseconds || !maximumWorkingSetBytes)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Optimization request fields are missing or unsupported");
  }

  const domain::MeshOptimizationRequest effectiveOptimization{
    static_cast<domain::MeshRevision>(targetMeshRevision),
    static_cast<domain::GeometryRevision>(geometryRevision),
    *optMode,
    *optThreads,
  };
  const domain::MeshingResourceLimits effectiveResourceLimits{
    *maximumElapsedMilliseconds,
    *maximumWorkingSetBytes,
  };
  if (!domain::isValidMeshOptimizationRequest(effectiveOptimization)
    || !domain::isValidMeshingResourceLimits(effectiveResourceLimits))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Optimization settings or resource limits are outside protocol-0.1 limits");
  }

  if (input.value("meshBinaryPath").toString() != "mesh/input.meshbin"
    || output.value("meshBinaryPath").toString() != "output/result.meshbin"
    || output.value("qualityPath").toString() != "output/quality.json"
    || output.value("resultPath").toString() != "output/result.json")
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Optimization request paths do not match the protocol workspace layout");
  }

  const auto inputMeshBinaryPath =
    workspacePath(workspace, input.value("meshBinaryPath").toString(), error);
  const auto meshBinaryPath =
    workspacePath(workspace, output.value("meshBinaryPath").toString(), error);
  const auto qualityPath =
    workspacePath(workspace, output.value("qualityPath").toString(), error);
  const auto resultPath =
    workspacePath(workspace, output.value("resultPath").toString(), error);
  const auto logPath = workspacePath(workspace, "logs/gmsh.log", error);
  if (!inputMeshBinaryPath || !meshBinaryPath || !qualityPath
    || !resultPath || !logPath || !QFileInfo(*inputMeshBinaryPath).isFile())
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      inputMeshBinaryPath ? "Input neutral mesh does not exist" : error);
  }

  const QString actualInputHash = sha256(*inputMeshBinaryPath, error);
  if (actualInputHash.isEmpty()
    || actualInputHash.compare(
      input.value("sha256").toString(), Qt::CaseInsensitive) != 0)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      error.isEmpty() ? "Input neutral mesh SHA-256 mismatch" : error);
  }

  if (!QDir().mkpath(QFileInfo(*meshBinaryPath).absolutePath())
    || !QDir().mkpath(QFileInfo(*logPath).absolutePath()))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Cannot create controlled optimization output directories");
  }

  const auto removeOptArtifacts = [&] {
    QFile::remove(*meshBinaryPath);
    QFile::remove(*qualityPath);
    QFile::remove(*resultPath);
  };
  WorkerRuntimeGuard guard(
    jobId, controlChannel, telemetry, effectiveResourceLimits, removeOptArtifacts);

  sendProgress(jobId, "loading-mesh", 15, telemetry);
  if (const auto limited = guard.checkResourceLimits("loading-mesh"))
  {
    return *limited;
  }

  QFile inputMeshFile(*inputMeshBinaryPath);
  constexpr qint64 MaxNeutralBytes = 512LL * 1024LL * 1024LL;
  if (inputMeshFile.size() <= 0 || inputMeshFile.size() > MaxNeutralBytes
    || !inputMeshFile.open(QIODevice::ReadOnly))
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      "Cannot read input neutral mesh binary");
  }
  const QByteArray inputRawBytes = inputMeshFile.readAll();
  const std::vector<std::uint8_t> inputBinaryBytes(
    reinterpret_cast<const std::uint8_t*>(inputRawBytes.constData()),
    reinterpret_cast<const std::uint8_t*>(inputRawBytes.constData())
      + inputRawBytes.size());
  const MeshBinaryReadResult decodedInput = readMeshBinary(
    inputBinaryBytes,
    domain::MeshValidationMode::CommittedMesh);
  if (!decodedInput.succeeded()
    || decodedInput.mesh->meshRevision
      != effectiveOptimization.targetMeshRevision
    || decodedInput.mesh->sourceGeometryRevision
      != effectiveOptimization.sourceGeometryRevision)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      decodedInput.succeeded()
        ? "Input mesh revision does not match optimization request"
        : QString("Input neutral mesh is invalid: %1")
            .arg(QString::fromStdString(decodedInput.detail)));
  }

  domain::MeshModel optimizedMesh = *decodedInput.mesh;
  std::vector<std::string> diagnosticLog;

  sendProgress(jobId, "optimizing", 35, telemetry);
  const int passCount =
    effectiveOptimization.mode == domain::MeshOptimizationMode::MultiPass
      ? 5 : 1;
  const auto optRun = guard.runMonitored(
    "optimizing", 35, [&](QString& workError) -> bool {
      gmsh::logger::start();
      gmsh::clear();
      gmsh::model::add("optimize-job");
      gmsh::option::setNumber(
        "General.NumThreads",
        static_cast<double>(effectiveOptimization.maximumThreads));

      using GroupKey = std::pair<domain::MeshRegionId, domain::MeshGeometryIdIndex>;
      std::map<GroupKey, std::vector<const domain::MeshElement*>> surfaceGroups;
      std::map<GroupKey, std::vector<const domain::MeshElement*>> volumeGroups;
      for (const auto& element : optimizedMesh.elements)
      {
        const GroupKey key{element.regionId, element.geometryIdIndex};
        if (element.type == domain::MeshElementType::Triangle3)
        {
          surfaceGroups[key].push_back(&element);
        }
        else
        {
          volumeGroups[key].push_back(&element);
        }
      }

      std::map<domain::MeshRegionId, std::vector<int>> regionSurfaceTags;
      std::map<GroupKey, int> surfaceTagByKey;
      std::map<GroupKey, int> volumeTagByKey;
      int nextSurfaceTag = 1;
      for (const auto& [key, elements] : surfaceGroups)
      {
        const int tag = nextSurfaceTag++;
        gmsh::model::addDiscreteEntity(2, tag);
        surfaceTagByKey.emplace(key, tag);
        regionSurfaceTags[key.first].push_back(tag);
      }
      int nextVolumeTag = 1;
      for (const auto& [key, elements] : volumeGroups)
      {
        const int tag = nextVolumeTag++;
        const auto boundIt = regionSurfaceTags.find(key.first);
        gmsh::model::addDiscreteEntity(
          3, tag, boundIt != regionSurfaceTags.end() ? boundIt->second : std::vector<int>{});
        volumeTagByKey.emplace(key, tag);
      }

      // Classify surface/interface nodes on dim=2 entities so Relocate3D keeps
      // boundaries fixed and only smooths interior dim=3 volume nodes.
      std::unordered_map<domain::MeshNodeId, std::pair<int, int>> nodeEntity;
      nodeEntity.reserve(optimizedMesh.nodes.size());
      for (const auto& [key, elements] : surfaceGroups)
      {
        const int sTag = surfaceTagByKey.at(key);
        for (const auto* element : elements)
        {
          for (std::size_t i = 0; i < 3; ++i)
          {
            nodeEntity.try_emplace(element->nodeIds[i], std::make_pair(2, sTag));
          }
        }
      }
      for (const auto& [key, elements] : volumeGroups)
      {
        const int vTag = volumeTagByKey.at(key);
        for (const auto* element : elements)
        {
          for (std::size_t i = 0; i < 4; ++i)
          {
            nodeEntity.try_emplace(element->nodeIds[i], std::make_pair(3, vTag));
          }
        }
      }

      const std::pair<int, int> fallbackEntity{3, 1};
      std::map<std::pair<int, int>, std::pair<std::vector<std::size_t>, std::vector<double>>>
        nodesByEntity;
      for (const auto& node : optimizedMesh.nodes)
      {
        const auto found = nodeEntity.find(node.id);
        auto& bucket = nodesByEntity[found != nodeEntity.end() ? found->second : fallbackEntity];
        bucket.first.push_back(static_cast<std::size_t>(node.id));
        bucket.second.push_back(node.x);
        bucket.second.push_back(node.y);
        bucket.second.push_back(node.z);
      }
      for (const auto& [dimTag, data] : nodesByEntity)
      {
        gmsh::model::mesh::addNodes(dimTag.first, dimTag.second, data.first, data.second);
      }

      for (const auto& [key, elements] : surfaceGroups)
      {
        std::vector<std::size_t> eTags;
        std::vector<std::size_t> nTags;
        eTags.reserve(elements.size());
        nTags.reserve(elements.size() * 3);
        for (const auto* element : elements)
        {
          eTags.push_back(static_cast<std::size_t>(element->id));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[0]));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[1]));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[2]));
        }
        gmsh::model::mesh::addElementsByType(
          surfaceTagByKey.at(key), GmshElementTypeTriangle3, eTags, nTags);
      }
      for (const auto& [key, elements] : volumeGroups)
      {
        std::vector<std::size_t> eTags;
        std::vector<std::size_t> nTags;
        eTags.reserve(elements.size());
        nTags.reserve(elements.size() * 4);
        for (const auto* element : elements)
        {
          eTags.push_back(static_cast<std::size_t>(element->id));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[0]));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[1]));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[2]));
          nTags.push_back(static_cast<std::size_t>(element->nodeIds[3]));
        }
        gmsh::model::mesh::addElementsByType(
          volumeTagByKey.at(key), GmshElementTypeTetrahedron4, eTags, nTags);
      }

      gmsh::model::mesh::optimize("Relocate3D", /*force=*/true, passCount);

      GmshNodeCoordinateLookup updatedNodes;
      if (!updatedNodes.populate(workError))
      {
        drainGmshLogger(diagnosticLog);
        gmsh::logger::stop();
        return false;
      }
      for (auto& node : optimizedMesh.nodes)
      {
        const auto coords = updatedNodes.find(static_cast<std::size_t>(node.id));
        if (!coords
          || !std::isfinite((*coords)[0])
          || !std::isfinite((*coords)[1])
          || !std::isfinite((*coords)[2]))
        {
          workError = "Optimized Gmsh mesh lost or corrupted a node coordinate";
          drainGmshLogger(diagnosticLog);
          gmsh::logger::stop();
          return false;
        }
        node.x = (*coords)[0];
        node.y = (*coords)[1];
        node.z = (*coords)[2];
      }
      drainGmshLogger(diagnosticLog);
      gmsh::logger::stop();
      return true;
    });
  writeDiagnosticLog(*logPath, diagnosticLog);
  if (optRun.terminalExitCode)
  {
    return *optRun.terminalExitCode;
  }
  if (!optRun.succeeded)
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_OPTIMIZATION_FAILED", "optimizing",
      optRun.error.isEmpty()
        ? QStringLiteral("Gmsh SDK optimization failed; see logs/gmsh.log")
        : QString("%1; see logs/gmsh.log").arg(optRun.error));
  }

  optimizedMesh.meshRevision = 0;
  optimizedMesh.sourceGeometryRevision =
    effectiveOptimization.sourceGeometryRevision;
  optimizedMesh.creationTimeUtc = utcTimestamp().toStdString();
  optimizedMesh.backendId = "gmsh";
  optimizedMesh.backendVersion = backendVersion.toStdString();

  const qint64 optNodes = static_cast<qint64>(optimizedMesh.nodes.size());
  qint64 optTriangles = 0;
  qint64 optTetrahedra = 0;
  for (const auto& element : optimizedMesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3)
    {
      ++optTriangles;
    }
    else if (element.type == domain::MeshElementType::Tetrahedron4)
    {
      ++optTetrahedra;
    }
  }
  const qint64 optElements = optTriangles + optTetrahedra;

  sendProgress(jobId, "evaluating-quality", 80, telemetry);
  if (const auto limited = guard.checkResourceLimits("evaluating-quality"))
  {
    return *limited;
  }
  const mesh_quality::MeshQualityEvaluationResult evaluated =
    mesh_quality::evaluateMeshQuality(
      optimizedMesh,
      domain::MeshValidationMode::WorkerArtifact);
  if (!evaluated.succeeded())
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_QUALITY_INVALID", "evaluating-quality",
      "Optimized neutral mesh quality evaluation rejected the mesh structure");
  }
  const MeshQualityJsonWriteResult qualityJson =
    writeMeshQualityJson(*evaluated.report, jobId);
  if (!qualityJson.succeeded()
    || !writeByteArrayAtomically(*qualityPath, qualityJson.bytes, error))
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "evaluating-quality",
      qualityJson.succeeded() ? error : qualityJson.detail);
  }
  const QString qualityHash = sha256(*qualityPath, error);
  if (qualityHash.isEmpty())
  {
    removeOptArtifacts();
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
    optimizedMesh,
    domain::MeshValidationMode::WorkerArtifact);
  if (!encoded.succeeded()
    || !writeBinaryAtomically(*meshBinaryPath, encoded.bytes, error))
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result",
      encoded.succeeded()
        ? error
        : QString("Cannot encode optimized neutral mesh: %1")
            .arg(QString::fromStdString(encoded.detail)));
  }
  const QString meshBinaryHash = sha256(*meshBinaryPath, error);
  if (meshBinaryHash.isEmpty())
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  if (const auto cancelled = guard.checkCancellation("writing-result"))
  {
    return *cancelled;
  }

  const QJsonObject effectiveOptimizationJson{
    {"mode", optModeId},
    {"maximumThreads",
      static_cast<qint64>(effectiveOptimization.maximumThreads)},
    {"backend", "gmsh"},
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
  const QJsonObject result{
    {"experimental", true},
    {"jobKind", "optimize"},
    {"format", "gmsh-sdk-neutral-meshbin"},
    {"jobId", jobId},
    {"sourceGeometryRevision", geometryRevision},
    {"targetMeshRevision", targetMeshRevision},
    {"backendId", "gmsh"},
    {"backendVersion", backendVersion},
    {"meshBinaryPath", output.value("meshBinaryPath").toString()},
    {"meshBinarySha256", meshBinaryHash},
    {"qualityPath", output.value("qualityPath").toString()},
    {"qualitySha256", qualityHash},
    {"effectiveOptimization", effectiveOptimizationJson},
    {"effectiveResourceLimits", effectiveResourceLimitsJson},
    {"statistics", statistics},
    {"counts", QJsonObject{
      {"nodes", optNodes},
      {"elements", optElements},
      {"triangles", optTriangles},
      {"tetrahedra", optTetrahedra},
    }},
  };
  if (!writeJsonAtomically(*resultPath, result, error))
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  if (const auto cancelled = guard.checkCancellation("writing-result"))
  {
    return *cancelled;
  }
  sendMessage("result", jobId, QJsonObject{
    {"status", "experimental-success"},
    {"sourceGeometryRevision", geometryRevision},
    {"targetMeshRevision", targetMeshRevision},
    {"resultPath", output.value("resultPath").toString()},
    {"nodeCount", optNodes},
    {"triangleCount", optTriangles},
    {"tetrahedronCount", optTetrahedra},
    {"meshBinarySha256", meshBinaryHash},
    {"qualitySha256", qualityHash},
    {"effectiveOptimization", effectiveOptimizationJson},
    {"effectiveResourceLimits", effectiveResourceLimitsJson},
    {"statistics", statistics},
  });
  return 0;
}
}
