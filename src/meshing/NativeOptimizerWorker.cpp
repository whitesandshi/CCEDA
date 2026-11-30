#include "meshing/GmshWorkerInternal.h"
#include "meshing/MeshBinaryCodec.h"
#include "meshing/MeshQualityJson.h"
#include "mesh_optimizer/NativeTetrahedralOptimizer.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <atomic>
#include <string>
#include <vector>

namespace
{
constexpr const char* NativeBackendId = "native";
constexpr const char* NativeBackendVersion = "0.1.0";

int runNativeOptimizationJob(
  const QString& jobId,
  const QString& workspace,
  const QJsonObject& requestObject,
  cceda::meshing::worker::ControlChannel& controlChannel,
  cceda::meshing::worker::JobTelemetry& telemetry)
{
  namespace worker = cceda::meshing::worker;
  namespace domain = cceda::domain;
  namespace meshing = cceda::meshing;
  namespace mesh_quality = cceda::mesh_quality;
  namespace mesh_optimizer = cceda::mesh_optimizer;

  QString error;
  if (!worker::hasOnlyKeys(requestObject,
      {"protocol", "jobKind", "jobId", "sourceGeometryRevision",
        "targetMeshRevision", "input", "output", "optimization",
        "resourceLimits"})
    || requestObject.value("jobKind").toString() != "optimize"
    || requestObject.value("jobId").toString() != jobId
    || requestObject.value("protocol").toObject().value("major").toInt(-1)
      != worker::ProtocolMajor)
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Native optimization request contains unknown fields or mismatched identity");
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
  const QString optBackendId = optimizationJson.value("backend").toString();
  const std::optional<domain::MeshOptimizationMode> optMode =
    optModeId == "standard"
      ? std::optional(domain::MeshOptimizationMode::Standard)
      : optModeId == "multi-pass"
        ? std::optional(domain::MeshOptimizationMode::MultiPass)
        : std::nullopt;
  const auto optThreads = worker::boundedUnsignedInteger(
    optimizationJson.value("maximumThreads"),
    domain::MaximumMeshingThreads);
  const auto maximumElapsedMilliseconds = worker::boundedUnsignedInteger64(
    resourceLimits.value("maximumElapsedMilliseconds"),
    domain::MaximumMeshingElapsedMilliseconds);
  const auto maximumWorkingSetBytes = worker::boundedUnsignedInteger64(
    resourceLimits.value("maximumWorkingSetBytes"),
    domain::MaximumMeshingWorkingSetBytes);

  if (geometryRevision <= 0 || targetMeshRevision <= 0
    || !worker::hasOnlyKeys(input, {"meshBinaryPath", "sha256"})
    || !worker::hasOnlyKeys(output,
      {"meshPath", "meshBinaryPath", "qualityPath", "resultPath"})
    || !worker::hasOnlyKeys(optimizationJson, {"mode", "maximumThreads", "backend"})
    || !optMode || !optThreads || optBackendId != NativeBackendId
    || !worker::hasOnlyKeys(resourceLimits,
      {"maximumElapsedMilliseconds", "maximumWorkingSetBytes"})
    || !maximumElapsedMilliseconds || !maximumWorkingSetBytes)
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Native optimization request fields are missing or unsupported");
  }

  const domain::MeshOptimizationRequest effectiveOptimization{
    static_cast<domain::MeshRevision>(targetMeshRevision),
    static_cast<domain::GeometryRevision>(geometryRevision),
    *optMode,
    *optThreads,
    domain::MeshOptimizationBackend::Native,
  };
  const domain::MeshingResourceLimits effectiveResourceLimits{
    *maximumElapsedMilliseconds,
    *maximumWorkingSetBytes,
  };
  if (!domain::isValidMeshOptimizationRequest(effectiveOptimization)
    || !domain::isValidMeshingResourceLimits(effectiveResourceLimits))
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Native optimization settings or resource limits are outside protocol-0.1 limits");
  }

  if (input.value("meshBinaryPath").toString() != "mesh/input.meshbin"
    || output.value("meshBinaryPath").toString() != "output/result.meshbin"
    || output.value("qualityPath").toString() != "output/quality.json"
    || output.value("resultPath").toString() != "output/result.json")
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Native optimization request paths do not match the protocol workspace layout");
  }

  const auto inputMeshBinaryPath =
    worker::workspacePath(workspace, input.value("meshBinaryPath").toString(), error);
  const auto meshBinaryPath =
    worker::workspacePath(workspace, output.value("meshBinaryPath").toString(), error);
  const auto qualityPath =
    worker::workspacePath(workspace, output.value("qualityPath").toString(), error);
  const auto resultPath =
    worker::workspacePath(workspace, output.value("resultPath").toString(), error);
  const auto logPath = worker::workspacePath(workspace, "logs/native-optimizer.log", error);
  if (!inputMeshBinaryPath || !meshBinaryPath || !qualityPath
    || !resultPath || !logPath || !QFileInfo(*inputMeshBinaryPath).isFile())
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      inputMeshBinaryPath ? "Input neutral mesh does not exist" : error);
  }

  const QString actualInputHash = worker::sha256(*inputMeshBinaryPath, error);
  if (actualInputHash.isEmpty()
    || actualInputHash.compare(
      input.value("sha256").toString(), Qt::CaseInsensitive) != 0)
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      error.isEmpty() ? "Input neutral mesh SHA-256 mismatch" : error);
  }

  if (!QDir().mkpath(QFileInfo(*meshBinaryPath).absolutePath())
    || !QDir().mkpath(QFileInfo(*logPath).absolutePath()))
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Cannot create controlled native optimization output directories");
  }

  const auto removeOptArtifacts = [&] {
    QFile::remove(*meshBinaryPath);
    QFile::remove(*qualityPath);
    QFile::remove(*resultPath);
  };
  worker::WorkerRuntimeGuard guard(
    jobId, controlChannel, telemetry, effectiveResourceLimits, removeOptArtifacts);

  worker::sendProgress(jobId, "loading-mesh", 15, telemetry);
  if (const auto limited = guard.checkResourceLimits("loading-mesh"))
  {
    return *limited;
  }

  QFile inputMeshFile(*inputMeshBinaryPath);
  constexpr qint64 MaxNeutralBytes = 512LL * 1024LL * 1024LL;
  if (inputMeshFile.size() <= 0 || inputMeshFile.size() > MaxNeutralBytes
    || !inputMeshFile.open(QIODevice::ReadOnly))
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      "Cannot read input neutral mesh binary");
  }
  const QByteArray inputRawBytes = inputMeshFile.readAll();
  const std::vector<std::uint8_t> inputBinaryBytes(
    reinterpret_cast<const std::uint8_t*>(inputRawBytes.constData()),
    reinterpret_cast<const std::uint8_t*>(inputRawBytes.constData())
      + inputRawBytes.size());
  const meshing::MeshBinaryReadResult decodedInput = meshing::readMeshBinary(
    inputBinaryBytes, domain::MeshValidationMode::CommittedMesh);
  if (!decodedInput.succeeded()
    || decodedInput.mesh->meshRevision != effectiveOptimization.targetMeshRevision
    || decodedInput.mesh->sourceGeometryRevision
      != effectiveOptimization.sourceGeometryRevision)
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "loading-mesh",
      decodedInput.succeeded()
        ? "Input mesh revision does not match optimization request"
        : QString("Input neutral mesh is invalid: %1")
            .arg(QString::fromStdString(decodedInput.detail)));
  }

  domain::MeshModel optimizedMesh;
  mesh_optimizer::NativeOptimizationStats optStats;
  std::vector<std::string> diagnosticLog;
  diagnosticLog.push_back("CCEDA Native 3D Tetrahedral Optimizer v0.1.0");

  worker::sendProgress(jobId, "optimizing", 35, telemetry);
  mesh_optimizer::NativeOptimizationOptions nativeOptions;
  nativeOptions.passCount =
    effectiveOptimization.mode == domain::MeshOptimizationMode::MultiPass ? 6U : 2U;
  nativeOptions.enableSmoothing = true;
  nativeOptions.enableTopologicalFlips = true;
  nativeOptions.minImprovementTolerance = 1e-4;

  const auto optRun = guard.runMonitored(
    "optimizing", 35, [&](QString& workError) -> bool {
      const mesh_optimizer::NativeOptimizationResult optResult =
        mesh_optimizer::optimizeTetrahedralMesh(*decodedInput.mesh, nativeOptions);
      optStats = optResult.stats;
      if (!optResult.succeeded)
      {
        workError = QString::fromStdString(optResult.errorDetail);
        return false;
      }
      optimizedMesh = optResult.mesh;
      return true;
    });
  diagnosticLog.push_back(
    "Mode: " + optModeId.toStdString()
    + ", passes: " + std::to_string(optStats.passesExecuted)
    + ", smoothedNodes: " + std::to_string(optStats.nodesSmoothed)
    + ", flips23: " + std::to_string(optStats.flips23Applied)
    + ", flips32: " + std::to_string(optStats.flips32Applied));
  if (!optRun.error.isEmpty())
  {
    diagnosticLog.push_back("Error: " + optRun.error.toStdString());
  }
  worker::writeDiagnosticLog(*logPath, diagnosticLog);

  if (optRun.terminalExitCode)
  {
    return *optRun.terminalExitCode;
  }
  if (!optRun.succeeded)
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_OPTIMIZATION_FAILED", "optimizing",
      optRun.error.isEmpty()
        ? QStringLiteral("Native mesh optimization failed; see logs/native-optimizer.log")
        : QString("%1; see logs/native-optimizer.log").arg(optRun.error));
  }

  optimizedMesh.meshRevision = 0;
  optimizedMesh.sourceGeometryRevision = effectiveOptimization.sourceGeometryRevision;
  optimizedMesh.creationTimeUtc = worker::utcTimestamp().toStdString();
  optimizedMesh.backendId = NativeBackendId;
  optimizedMesh.backendVersion = NativeBackendVersion;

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

  worker::sendProgress(jobId, "evaluating-quality", 80, telemetry);
  if (const auto limited = guard.checkResourceLimits("evaluating-quality"))
  {
    return *limited;
  }
  const mesh_quality::MeshQualityEvaluationResult evaluated =
    mesh_quality::evaluateMeshQuality(
      optimizedMesh, domain::MeshValidationMode::WorkerArtifact);
  if (!evaluated.succeeded())
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_QUALITY_INVALID", "evaluating-quality",
      "Native optimized mesh quality evaluation rejected the mesh structure");
  }
  const meshing::MeshQualityJsonWriteResult qualityJson =
    meshing::writeMeshQualityJson(*evaluated.report, jobId);
  if (!qualityJson.succeeded()
    || !worker::writeByteArrayAtomically(*qualityPath, qualityJson.bytes, error))
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_OUTPUT_CORRUPT", "evaluating-quality",
      qualityJson.succeeded() ? error : qualityJson.detail);
  }
  const QString qualityHash = worker::sha256(*qualityPath, error);
  if (qualityHash.isEmpty())
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_OUTPUT_CORRUPT", "evaluating-quality", error);
  }
  if (const auto cancelled = guard.checkCancellation("evaluating-quality"))
  {
    return *cancelled;
  }

  worker::sendProgress(jobId, "writing-result", 85, telemetry);
  if (const auto limited = guard.checkResourceLimits("writing-result"))
  {
    return *limited;
  }
  const meshing::MeshBinaryWriteResult encoded = meshing::writeMeshBinary(
    optimizedMesh, domain::MeshValidationMode::WorkerArtifact);
  if (!encoded.succeeded()
    || !worker::writeBinaryAtomically(*meshBinaryPath, encoded.bytes, error))
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result",
      encoded.succeeded()
        ? error
        : QString("Cannot encode native optimized mesh: %1")
            .arg(QString::fromStdString(encoded.detail)));
  }
  const QString meshBinaryHash = worker::sha256(*meshBinaryPath, error);
  if (meshBinaryHash.isEmpty())
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  if (const auto cancelled = guard.checkCancellation("writing-result"))
  {
    return *cancelled;
  }

  const QJsonObject effectiveOptimizationJson{
    {"mode", optModeId},
    {"maximumThreads", static_cast<qint64>(effectiveOptimization.maximumThreads)},
    {"backend", NativeBackendId},
  };
  const QJsonObject effectiveResourceLimitsJson{
    {"maximumElapsedMilliseconds",
      static_cast<qint64>(effectiveResourceLimits.maximumElapsedMilliseconds)},
    {"maximumWorkingSetBytes",
      static_cast<qint64>(effectiveResourceLimits.maximumWorkingSetBytes)},
  };
  worker::sendProgress(jobId, "completed", 100, telemetry);
  if (const auto limited = guard.checkResourceLimits("completed"))
  {
    return *limited;
  }
  const QJsonObject statistics = telemetry.statistics();
  const QJsonObject result{
    {"experimental", true},
    {"jobKind", "optimize"},
    {"format", "native-neutral-meshbin"},
    {"jobId", jobId},
    {"sourceGeometryRevision", geometryRevision},
    {"targetMeshRevision", targetMeshRevision},
    {"backendId", NativeBackendId},
    {"backendVersion", NativeBackendVersion},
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
  if (!worker::writeJsonAtomically(*resultPath, result, error))
  {
    removeOptArtifacts();
    return worker::fail(jobId, "MESH_OUTPUT_CORRUPT", "writing-result", error);
  }
  if (const auto cancelled = guard.checkCancellation("writing-result"))
  {
    return *cancelled;
  }
  worker::sendMessage("result", jobId, QJsonObject{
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
} // namespace

int main(int argc, char* argv[])
{
  namespace worker = cceda::meshing::worker;

  QCoreApplication application(argc, argv);
  QCoreApplication::setApplicationName("cceda_native_worker");
  QCoreApplication::setApplicationVersion("0.1-native");

  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addVersionOption();
  const QCommandLineOption workspaceOption("workspace", "Absolute job workspace.", "path");
  const QCommandLineOption gmshOption("gmsh", "Unused legacy option.", "path");
  parser.addOption(workspaceOption);
  parser.addOption(gmshOption);
  parser.process(application);

  const QString workspace = QDir::cleanPath(parser.value(workspaceOption));
  if (!QDir::isAbsolutePath(workspace) || !QFileInfo(workspace).isDir())
  {
    return worker::fail({}, "MESH_INPUT_INVALID", "initializing",
      "--workspace must name an existing absolute directory");
  }

  worker::sendMessage("hello", {}, QJsonObject{
    {"workerVersion", QCoreApplication::applicationVersion()},
    {"buildId", "native-optimizer-adapter"},
    {"backendId", NativeBackendId},
    {"backendVersion", NativeBackendVersion},
    {"capabilities", QJsonObject{
      {"dimensions", QJsonArray{3}},
      {"elementTypes", QJsonArray{"Triangle3", "Tetrahedron4"}},
      {"modes", QJsonArray{"independent-solids", "conformal-multi-region"}},
      {"optimization", true},
      {"quality", true},
    }},
  });

  worker::ControlChannel controlChannel;
  const worker::ControlReadResult helloAckRead = controlChannel.readBlocking();
  if (helloAckRead.status != worker::ControlReadStatus::Message)
  {
    return worker::fail({}, "MESH_PROTOCOL_INCOMPATIBLE", "initializing",
      helloAckRead.error.isEmpty() ? "Missing helloAck" : helloAckRead.error);
  }
  const QJsonObject helloAck = helloAckRead.message;
  const QString jobId = helloAck.value("jobId").toString();
  const QJsonObject ackProtocol = helloAck.value("protocol").toObject();
  const QString acknowledgedWorkspace =
    QDir::cleanPath(helloAck.value("payload").toObject().value("workspace").toString());
  if (helloAck.value("type").toString() != "helloAck"
    || ackProtocol.value("major").toInt(-1) != worker::ProtocolMajor
    || jobId.isEmpty()
    || acknowledgedWorkspace.compare(workspace, Qt::CaseInsensitive) != 0)
  {
    return worker::fail(jobId, "MESH_PROTOCOL_INCOMPATIBLE", "initializing",
      "helloAck does not match Worker protocol or workspace");
  }

  worker::JobTelemetry telemetry;
  worker::sendProgress(jobId, "initializing", 5, telemetry);
  QString error;
  const auto request = worker::readJsonFile(QDir(workspace).filePath("request.json"), error);
  if (!request)
  {
    return worker::fail(jobId, "MESH_INPUT_INVALID", "initializing", error);
  }
  return runNativeOptimizationJob(jobId, workspace, *request, controlChannel, telemetry);
}
