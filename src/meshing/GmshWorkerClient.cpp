#include "meshing/GmshWorkerClient.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <utility>

namespace cceda::meshing
{
namespace
{
constexpr int ProtocolMajor = 0;
constexpr int ProtocolMinor = 1;
constexpr qsizetype MaximumMessageBytes = 64 * 1024;

GmshWorkerFailure makeFailure(
  GmshWorkerFailureKind kind,
  QString code,
  QString stage,
  QString detail,
  int exitCode = 0)
{
  return {
    kind,
    std::move(code),
    std::move(stage),
    std::move(detail),
    false,
    exitCode,
  };
}

bool isRelativeWorkspacePath(const QString& path)
{
  if (path.isEmpty() || QDir::isAbsolutePath(path))
  {
    return false;
  }
  const QString clean = QDir::cleanPath(path);
  return clean.startsWith("output/")
    && clean != "output/.."
    && !clean.startsWith("../")
    && !clean.startsWith("..\\");
}

bool isSha256(const QString& value)
{
  static const QRegularExpression pattern(QStringLiteral("^[0-9a-fA-F]{64}$"));
  return pattern.match(value).hasMatch();
}

bool contains(const QJsonArray& values, const QJsonValue& expected)
{
  return std::any_of(values.cbegin(), values.cend(),
    [&](const QJsonValue& value) { return value == expected; });
}

std::optional<std::uint64_t> nonNegativeInteger(const QJsonValue& value)
{
  if (!value.isDouble())
  {
    return std::nullopt;
  }
  const qint64 integer = value.toInteger(-1);
  if (integer < 0 || value.toDouble() != static_cast<double>(integer))
  {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(integer);
}

std::optional<domain::MeshGenerationSettings> parseMeshingSettings(
  const QJsonObject& object)
{
  if (object.size() != 6
    || !object.value("minimumSizeMm").isDouble()
    || !object.value("maximumSizeMm").isDouble()
    || !object.value("curvatureElementsPerCircle").isDouble()
    || !object.value("optimizeTetrahedra").isBool()
    || !object.value("maximumThreads").isDouble()
    || !object.value("algorithm").isString())
  {
    return std::nullopt;
  }
  const qint64 curvature =
    object.value("curvatureElementsPerCircle").toInteger(-1);
  const qint64 threads = object.value("maximumThreads").toInteger(-1);
  const QString algorithmId = object.value("algorithm").toString();
  const std::optional<domain::MeshGenerationAlgorithm> algorithm =
    algorithmId == "delaunay"
      ? std::optional(domain::MeshGenerationAlgorithm::Delaunay)
      : algorithmId == "hxt"
        ? std::optional(domain::MeshGenerationAlgorithm::Hxt)
        : std::nullopt;
  if (curvature < 0
    || curvature > static_cast<qint64>(
      domain::MaximumCurvatureElementsPerCircle)
    || threads < 0
    || threads > static_cast<qint64>(domain::MaximumMeshingThreads)
    || object.value("curvatureElementsPerCircle").toDouble()
      != static_cast<double>(curvature)
    || !algorithm
    || object.value("maximumThreads").toDouble()
      != static_cast<double>(threads))
  {
    return std::nullopt;
  }
  domain::MeshGenerationSettings settings{
    object.value("minimumSizeMm").toDouble(),
    object.value("maximumSizeMm").toDouble(),
    static_cast<std::uint32_t>(curvature),
    object.value("optimizeTetrahedra").toBool(),
    static_cast<std::uint32_t>(threads),
    *algorithm,
  };
  return domain::isValidMeshGenerationSettings(settings)
    ? std::optional<domain::MeshGenerationSettings>(settings)
    : std::nullopt;
}

std::optional<domain::MeshOptimizationRequest> parseOptimizationSettings(
  const QJsonObject& object,
  domain::MeshRevision targetMeshRevision,
  domain::GeometryRevision sourceGeometryRevision)
{
  const bool hasBackend = object.contains("backend");
  const qsizetype expectedSize = hasBackend ? 3 : 2;
  if (object.size() != expectedSize
    || !object.value("mode").isString()
    || !object.value("maximumThreads").isDouble()
    || (hasBackend && !object.value("backend").isString()))
  {
    return std::nullopt;
  }
  const qint64 threads = object.value("maximumThreads").toInteger(-1);
  const QString modeId = object.value("mode").toString();
  const std::optional<domain::MeshOptimizationMode> mode =
    modeId == "standard"
      ? std::optional(domain::MeshOptimizationMode::Standard)
      : modeId == "multi-pass"
        ? std::optional(domain::MeshOptimizationMode::MultiPass)
        : std::nullopt;
  std::optional<domain::MeshOptimizationBackend> backend =
    domain::MeshOptimizationBackend::Gmsh;
  if (hasBackend)
  {
    const QString backendId = object.value("backend").toString();
    backend = backendId == "gmsh"
      ? std::optional(domain::MeshOptimizationBackend::Gmsh)
      : backendId == "native"
        ? std::optional(domain::MeshOptimizationBackend::Native)
        : std::nullopt;
  }
  if (!mode || !backend || threads < 0
    || threads > static_cast<qint64>(domain::MaximumMeshingThreads)
    || object.value("maximumThreads").toDouble() != static_cast<double>(threads))
  {
    return std::nullopt;
  }
  domain::MeshOptimizationRequest request{
    targetMeshRevision,
    sourceGeometryRevision,
    *mode,
    static_cast<std::uint32_t>(threads),
    *backend,
  };
  return domain::isValidMeshOptimizationRequest(request)
    ? std::optional<domain::MeshOptimizationRequest>(request)
    : std::nullopt;
}

std::optional<domain::MeshingResourceLimits> parseResourceLimits(
  const QJsonObject& object)
{
  if (object.size() != 2)
  {
    return std::nullopt;
  }
  const auto elapsed = nonNegativeInteger(
    object.value("maximumElapsedMilliseconds"));
  const auto workingSet = nonNegativeInteger(
    object.value("maximumWorkingSetBytes"));
  if (!elapsed || !workingSet)
  {
    return std::nullopt;
  }
  const domain::MeshingResourceLimits limits{*elapsed, *workingSet};
  return domain::isValidMeshingResourceLimits(limits)
    ? std::optional<domain::MeshingResourceLimits>(limits)
    : std::nullopt;
}

bool sameResourceLimits(
  const domain::MeshingResourceLimits& left,
  const domain::MeshingResourceLimits& right) noexcept
{
  return left.maximumElapsedMilliseconds == right.maximumElapsedMilliseconds
    && left.maximumWorkingSetBytes == right.maximumWorkingSetBytes;
}
}

class GmshWorkerClient::Implementation
{
public:
  explicit Implementation(GmshWorkerClient* owner)
    : owner_(owner)
  {
    cancellationDeadline_.setSingleShot(true);
    resourceDeadline_.setSingleShot(true);
    resourceDeadline_.setTimerType(Qt::PreciseTimer);
    // Qt documents QProcess as a sequential I/O device and provides these
    // signals for asynchronous output, errors, and completion.
    // https://doc.qt.io/qt-6.8/qprocess.html#communicating-via-channels
    QObject::connect(&process_, &QProcess::readyReadStandardOutput,
      owner_, [this] { consumeOutput(); });
    QObject::connect(&process_, &QProcess::readyReadStandardError,
      owner_, [this] { consumeErrorOutput(); });
#ifdef _WIN32
    QObject::connect(&process_, &QProcess::started,
      owner_, [this] {
        if (!assignWorkerToJobObject())
        {
          fail(makeFailure(
            GmshWorkerFailureKind::WorkerLost,
            "MESH_WORKER_LOST",
            "initializing",
            "Cannot place the Worker process tree in its Windows Job Object"));
        }
      });
#endif
    QObject::connect(&process_, &QProcess::errorOccurred,
      owner_, [this](QProcess::ProcessError error) {
        if (error != QProcess::UnknownError && !forcedCancellation_)
        {
          fail(makeFailure(
            GmshWorkerFailureKind::WorkerLost,
            "MESH_WORKER_LOST",
            lastStage_,
            process_.errorString(),
            process_.exitCode()));
        }
      });
    QObject::connect(&process_,
      qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
      owner_,
      [this](int exitCode, QProcess::ExitStatus exitStatus) {
        cancellationDeadline_.stop();
        resourceDeadline_.stop();
#ifdef _WIN32
        closeJobObject();
#endif
        consumeOutput();
        consumeErrorOutput();
        if (terminalEmitted_)
        {
          return;
        }
        if (!outputBuffer_.isEmpty())
        {
          fail(protocolFailure("Worker output ended without a message delimiter"));
          return;
        }
        if (forcedCancellation_ && cancellationRequested_)
        {
          terminalEmitted_ = true;
          emit owner_->cancelled({
            request_.jobId,
            cancellationReason_,
            lastStage_,
            true,
          });
          return;
        }
        if (exitStatus != QProcess::NormalExit || exitCode != 0)
        {
          QString detail = QString("Worker exited with code %1").arg(exitCode);
          if (!errorOutput_.isEmpty())
          {
            detail += QString(": %1").arg(QString::fromLocal8Bit(errorOutput_));
          }
          fail(makeFailure(
            GmshWorkerFailureKind::WorkerLost,
            "MESH_WORKER_LOST",
            lastStage_,
            detail,
            exitCode));
          return;
        }
        if (pendingCancellation_)
        {
          terminalEmitted_ = true;
          emit owner_->cancelled(*pendingCancellation_);
          return;
        }
        if (cancellationRequested_)
        {
          fail(protocolFailure(
            "Worker exited successfully without a cancelled message"));
          return;
        }
        if (!pendingResult_)
        {
          fail(protocolFailure("Worker exited successfully without a result message"));
          return;
        }
        terminalEmitted_ = true;
        emit owner_->succeeded(*pendingResult_);
      });
    QObject::connect(&resourceDeadline_, &QTimer::timeout,
      owner_, [this] {
        if (!terminalEmitted_ && process_.state() != QProcess::NotRunning)
        {
          fail(makeFailure(
            GmshWorkerFailureKind::ResourceLimitExceeded,
            "MESH_RESOURCE_LIMIT",
            lastStage_,
            QString("Meshing exceeded the configured %1 ms wall-clock limit")
              .arg(request_.resourceLimits.maximumElapsedMilliseconds)));
        }
      });
    QObject::connect(&cancellationDeadline_, &QTimer::timeout,
      owner_, [this] {
        if (!terminalEmitted_ && cancellationRequested_
          && process_.state() != QProcess::NotRunning)
        {
          // Qt documents kill() as the reliable immediate termination path
          // for Windows console processes.
          // https://doc.qt.io/qt-6.8/qprocess.html#kill
          forcedCancellation_ = true;
          process_.kill();
        }
      });
  }

  ~Implementation()
  {
#ifdef _WIN32
    closeJobObject();
#endif
    if (process_.state() != QProcess::NotRunning)
    {
      process_.kill();
    }
  }

  std::optional<GmshWorkerFailure> start(const GmshWorkerLaunchRequest& request)
  {
    if (process_.state() != QProcess::NotRunning)
    {
      return makeFailure(
        GmshWorkerFailureKind::InvalidRequest,
        "MESH_INPUT_INVALID",
        "initializing",
        "A Worker job is already running");
    }
    if (request.jobId.isEmpty() || request.mainBuildId.isEmpty()
      || request.sourceGeometryRevision == 0
      || (request.jobKind == GmshWorkerJobKind::Optimize
        && request.targetMeshRevision == 0)
      || !domain::isValidMeshingResourceLimits(request.resourceLimits)
      || !QDir::isAbsolutePath(request.workspace)
      || !QFileInfo(request.workspace).isDir()
      || !QFileInfo(QDir(request.workspace).filePath("request.json")).isFile()
      || !QDir::isAbsolutePath(request.workerExecutable)
      || !QFileInfo(request.workerExecutable).isFile()
      || (!request.gmshExecutable.isEmpty()
        && (!QDir::isAbsolutePath(request.gmshExecutable)
          || !QFileInfo(request.gmshExecutable).isFile())))
    {
      return makeFailure(
        GmshWorkerFailureKind::InvalidRequest,
        "MESH_INPUT_INVALID",
        "initializing",
        "Worker launch paths, identity, revision, or request file are invalid");
    }

#ifdef _WIN32
    if (!createJobObject())
    {
      return makeFailure(
        GmshWorkerFailureKind::WorkerLost,
        "MESH_WORKER_LOST",
        "initializing",
        "Cannot create the Windows Job Object for the Worker process tree");
    }
#endif

    request_ = request;
    outputBuffer_.clear();
    errorOutput_.clear();
    pendingResult_.reset();
    pendingCancellation_.reset();
    lastStage_ = "initializing";
    lastElapsedMilliseconds_.reset();
    maximumWorkingSetBytes_ = 0;
    helloReceived_ = false;
    terminalEmitted_ = false;
    cancellationRequested_ = false;
    cancellationAcknowledged_ = false;
    forcedCancellation_ = false;
    cancellationReason_.clear();
    cancellationDeadlineUtc_.clear();
    cancellationDeadline_.stop();
    resourceDeadline_.stop();

    process_.setWorkingDirectory(request.workspace);
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    if (request.resourceLimits.maximumElapsedMilliseconds > 0)
    {
      resourceDeadline_.start(static_cast<int>(
        request.resourceLimits.maximumElapsedMilliseconds));
    }
    QStringList workerArguments{"--workspace", request.workspace};
    if (!request.gmshExecutable.isEmpty())
    {
      workerArguments << "--gmsh" << request.gmshExecutable;
    }
    process_.start(request.workerExecutable, workerArguments, QIODevice::ReadWrite);
    return std::nullopt;
  }

  std::optional<GmshWorkerFailure> cancel(
    const QString& reason,
    int deadlineMilliseconds)
  {
    const QString cleanReason = reason.trimmed();
    if (process_.state() == QProcess::NotRunning
      || terminalEmitted_ || pendingResult_ || cancellationRequested_
      || lastStage_ == "completed"
      || cleanReason.isEmpty() || cleanReason.size() > 256
      || deadlineMilliseconds <= 0 || deadlineMilliseconds > 60'000)
    {
      return makeFailure(
        GmshWorkerFailureKind::InvalidRequest,
        "MESH_INPUT_INVALID",
        lastStage_,
        "Cancellation requires one active job, a bounded reason, and a valid deadline");
    }

    cancellationRequested_ = true;
    cancellationReason_ = cleanReason;
    cancellationDeadlineUtc_ = QDateTime::currentDateTimeUtc()
      .addMSecs(deadlineMilliseconds)
      .toString(Qt::ISODateWithMs);
    cancellationDeadline_.start(deadlineMilliseconds);
    if (helloReceived_)
    {
      sendCancel();
    }
    return std::nullopt;
  }

  [[nodiscard]] bool isRunning() const noexcept
  {
    return process_.state() != QProcess::NotRunning;
  }

  [[nodiscard]] bool isCancelling() const noexcept
  {
    return cancellationRequested_ && !terminalEmitted_;
  }

private:
#ifdef _WIN32
  bool createJobObject()
  {
    closeJobObject();
    workerJob_ = CreateJobObjectW(nullptr, nullptr);
    if (workerJob_ == nullptr)
    {
      return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(
        workerJob_, JobObjectExtendedLimitInformation,
        &limits, sizeof(limits)))
    {
      closeJobObject();
      return false;
    }
    return true;
  }

  bool assignWorkerToJobObject()
  {
    if (workerJob_ == nullptr || process_.processId() == 0)
    {
      return false;
    }
    HANDLE processHandle = OpenProcess(
      PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
      FALSE,
      static_cast<DWORD>(process_.processId()));
    if (processHandle == nullptr)
    {
      return false;
    }
    const bool assigned = AssignProcessToJobObject(
      workerJob_, processHandle) != FALSE;
    CloseHandle(processHandle);
    return assigned;
  }

  void closeJobObject() noexcept
  {
    if (workerJob_ != nullptr)
    {
      CloseHandle(workerJob_);
      workerJob_ = nullptr;
    }
  }
#endif

  GmshWorkerFailure protocolFailure(QString detail) const
  {
    return makeFailure(
      GmshWorkerFailureKind::ProtocolError,
      "MESH_PROTOCOL_INCOMPATIBLE",
      lastStage_,
      std::move(detail),
      process_.exitCode());
  }

  void consumeOutput()
  {
    if (terminalEmitted_)
    {
      process_.readAllStandardOutput();
      return;
    }

    outputBuffer_ += process_.readAllStandardOutput();
    while (true)
    {
      const qsizetype delimiter = outputBuffer_.indexOf('\n');
      if (delimiter < 0)
      {
        if (outputBuffer_.size() > MaximumMessageBytes)
        {
          fail(protocolFailure("Worker control message exceeds the byte limit"));
        }
        return;
      }

      const QByteArray line = outputBuffer_.left(delimiter);
      outputBuffer_.remove(0, delimiter + 1);
      if (line.size() > MaximumMessageBytes)
      {
        fail(protocolFailure("Worker control message exceeds the byte limit"));
        return;
      }
      if (!consumeMessage(line))
      {
        return;
      }
    }
  }

  void consumeErrorOutput()
  {
    constexpr qsizetype MaximumDiagnosticBytes = 4096;
    errorOutput_ += process_.readAllStandardError();
    if (errorOutput_.size() > MaximumDiagnosticBytes)
    {
      errorOutput_ = errorOutput_.right(MaximumDiagnosticBytes);
    }
  }

  bool consumeMessage(const QByteArray& line)
  {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
      fail(protocolFailure("Worker emitted invalid JSON"));
      return false;
    }

    const QJsonObject message = document.object();
    const QJsonObject protocol = message.value("protocol").toObject();
    const QString type = message.value("type").toString();
    if (type.isEmpty()
      || protocol.value("major").toInt(-1) != ProtocolMajor
      || protocol.value("minor").toInt(-1) < ProtocolMinor
      || message.value("messageId").toString().isEmpty()
      || message.value("timestampUtc").toString().isEmpty()
      || !message.value("payload").isObject())
    {
      fail(protocolFailure("Worker message envelope is invalid"));
      return false;
    }

    if (!helloReceived_)
    {
      const QJsonObject payload = message.value("payload").toObject();
      const QJsonObject capabilities = payload.value("capabilities").toObject();
      const QString expectedBackend = request_.expectedBackendId.isEmpty()
        ? QStringLiteral("gmsh")
        : request_.expectedBackendId;
      if (type != "hello" || !message.value("jobId").toString().isEmpty()
        || payload.value("workerVersion").toString().isEmpty()
        || payload.value("buildId").toString().isEmpty()
        || payload.value("backendId").toString() != expectedBackend
        || payload.value("backendVersion").toString().isEmpty()
        || !contains(capabilities.value("dimensions").toArray(), 3)
        || !contains(capabilities.value("elementTypes").toArray(), "Triangle3")
        || !contains(capabilities.value("elementTypes").toArray(), "Tetrahedron4")
        || !contains(capabilities.value("modes").toArray(), "independent-solids")
        || !capabilities.value("quality").toBool(false)
        || (request_.jobKind == GmshWorkerJobKind::Optimize
          && !capabilities.value("optimization").toBool(false)))
      {
        fail(protocolFailure("The first Worker message must be a compatible hello"));
        return false;
      }
      helloReceived_ = true;
      sendHelloAck();
      if (!terminalEmitted_ && cancellationRequested_)
      {
        sendCancel();
      }
      return !terminalEmitted_;
    }

    if (message.value("jobId").toString() != request_.jobId)
    {
      fail(protocolFailure("Worker message job ID does not match the active job"));
      return false;
    }
    if (pendingResult_ || pendingCancellation_)
    {
      fail(protocolFailure("Worker emitted a message after its terminal result"));
      return false;
    }

    const QJsonObject payload = message.value("payload").toObject();
    if (type == "cancelAck")
    {
      if (!cancellationRequested_ || cancellationAcknowledged_
        || payload.value("reason").toString() != cancellationReason_
        || payload.value("deadlineUtc").toString() != cancellationDeadlineUtc_)
      {
        fail(protocolFailure("Worker cancellation acknowledgement is invalid"));
        return false;
      }
      cancellationAcknowledged_ = true;
      return true;
    }

    if (type == "cancelled")
    {
      const QString stage = payload.value("stage").toString();
      if (!cancellationRequested_ || !cancellationAcknowledged_
        || payload.value("reason").toString() != cancellationReason_
        || stage.isEmpty() || payload.value("forced").toBool(true))
      {
        fail(protocolFailure("Worker cancelled payload is invalid"));
        return false;
      }
      lastStage_ = stage;
      pendingCancellation_ = GmshWorkerCancellation{
        request_.jobId,
        cancellationReason_,
        stage,
        false,
      };
      return true;
    }

    if (type == "progress")
    {
      const QString stage = payload.value("stage").toString();
      const QJsonValue percentValue = payload.value("percent");
      const auto elapsedMilliseconds =
        nonNegativeInteger(payload.value("elapsedMilliseconds"));
      const auto workingSetBytes =
        nonNegativeInteger(payload.value("workingSetBytes"));
      if (stage.isEmpty()
        || !elapsedMilliseconds || !workingSetBytes
        || (lastElapsedMilliseconds_
          && *elapsedMilliseconds < *lastElapsedMilliseconds_)
        || (percentValue.isDouble()
          && (percentValue.toInt(-1) < 0 || percentValue.toInt(-1) > 100)))
      {
        fail(protocolFailure("Worker progress payload is invalid"));
        return false;
      }
      lastStage_ = stage;
      lastElapsedMilliseconds_ = elapsedMilliseconds;
      maximumWorkingSetBytes_ =
        std::max(maximumWorkingSetBytes_, *workingSetBytes);
      GmshWorkerProgress progress;
      progress.stage = stage;
      if (percentValue.isDouble())
      {
        progress.percent = percentValue.toInt();
      }
      progress.elapsedMilliseconds = *elapsedMilliseconds;
      progress.workingSetBytes = *workingSetBytes;
      emit owner_->progressChanged(progress);
      return true;
    }

    if (type == "error")
    {
      GmshWorkerFailure failure;
      failure.code = payload.value("code").toString();
      failure.kind = failure.code == "MESH_RESOURCE_LIMIT"
        ? GmshWorkerFailureKind::ResourceLimitExceeded
        : GmshWorkerFailureKind::WorkerReportedError;
      failure.stage = payload.value("stage").toString();
      failure.detail = payload.value("detail").toString();
      failure.retryable = payload.value("retryable").toBool(false);
      if (payload.value("sourceGeometryIds").isArray())
      {
        const QJsonArray ids = payload.value("sourceGeometryIds").toArray();
        for (const QJsonValue& item : ids)
        {
          if (item.isString() && !item.toString().isEmpty())
          {
            failure.sourceGeometryIds.append(item.toString());
          }
        }
      }
      if (payload.value("succeededGeometryIds").isArray())
      {
        const QJsonArray ids = payload.value("succeededGeometryIds").toArray();
        for (const QJsonValue& item : ids)
        {
          if (item.isString() && !item.toString().isEmpty())
          {
            failure.succeededGeometryIds.append(item.toString());
          }
        }
      }
      if (failure.code.isEmpty() || failure.stage.isEmpty())
      {
        fail(protocolFailure("Worker error payload is invalid"));
      }
      else
      {
        fail(std::move(failure));
      }
      return false;
    }

    if (type == "result")
    {
      if (cancellationRequested_)
      {
        fail(protocolFailure("Worker published a result after cancellation"));
        return false;
      }
      const qint64 revision = payload.value("sourceGeometryRevision").toInteger(-1);
      const qint64 nodes = payload.value("nodeCount").toInteger(-1);
      const qint64 triangles = payload.value("triangleCount").toInteger(-1);
      const qint64 tetrahedra = payload.value("tetrahedronCount").toInteger(-1);
      const QString resultPath = payload.value("resultPath").toString();
      const QString meshSha256 = payload.value("meshSha256").toString();
      const QString meshBinarySha256 =
        payload.value("meshBinarySha256").toString();
      const QString geometryMapResultSha256 =
        payload.value("geometryMapResultSha256").toString();
      const QString qualitySha256 =
        payload.value("qualitySha256").toString();
      const auto effectiveResourceLimits = parseResourceLimits(
        payload.value("effectiveResourceLimits").toObject());
      const QJsonObject statistics = payload.value("statistics").toObject();
      const auto elapsedMilliseconds =
        nonNegativeInteger(statistics.value("elapsedMilliseconds"));
      const auto peakWorkingSetBytes =
        nonNegativeInteger(statistics.value("peakWorkingSetBytes"));
      const bool hasConstraintSummary =
        payload.contains("localConstraintCount")
        || payload.contains("localConstraintsSha256");
      std::uint64_t localConstraintCount = 0;
      QString localConstraintsSha256;
      bool constraintsSummaryValid = true;
      if (request_.jobKind == GmshWorkerJobKind::Generate)
      {
        if (request_.expectedLocalConstraintCount > 0 || hasConstraintSummary)
        {
          const auto count = nonNegativeInteger(payload.value("localConstraintCount"));
          localConstraintsSha256 = payload.value("localConstraintsSha256").toString();
          if (!count || *count != request_.expectedLocalConstraintCount
            || !isSha256(localConstraintsSha256)
            || localConstraintsSha256.compare(
              request_.expectedLocalConstraintsSha256, Qt::CaseInsensitive) != 0)
          {
            constraintsSummaryValid = false;
          }
          else
          {
            localConstraintCount = *count;
          }
        }
      }
      else if (hasConstraintSummary)
      {
        constraintsSummaryValid = false;
      }
      std::optional<domain::MeshGenerationSettings> effectiveSettings;
      std::optional<domain::MeshOptimizationRequest> effectiveOptimization;
      if (request_.jobKind == GmshWorkerJobKind::Generate)
      {
        effectiveSettings = parseMeshingSettings(
          payload.value("effectiveSettings").toObject());
      }
      else
      {
        const qint64 targetMeshRev = payload.value("targetMeshRevision").toInteger(-1);
        if (targetMeshRev > 0
          && static_cast<domain::MeshRevision>(targetMeshRev)
            == request_.targetMeshRevision)
        {
          effectiveOptimization = parseOptimizationSettings(
            payload.value("effectiveOptimization").toObject(),
            request_.targetMeshRevision,
            request_.sourceGeometryRevision);
        }
      }
      if (revision <= 0
        || static_cast<domain::GeometryRevision>(revision)
          != request_.sourceGeometryRevision
        || nodes <= 0 || triangles <= 0 || tetrahedra <= 0
        || !isRelativeWorkspacePath(resultPath)
        || (payload.contains("meshSha256") && !isSha256(meshSha256))
        || !isSha256(meshBinarySha256)
        || !isSha256(qualitySha256)
        || (request_.jobKind == GmshWorkerJobKind::Generate && !effectiveSettings)
        || (request_.jobKind == GmshWorkerJobKind::Optimize && !effectiveOptimization)
        || !constraintsSummaryValid
        || !effectiveResourceLimits
        || !sameResourceLimits(*effectiveResourceLimits, request_.resourceLimits)
        || statistics.size() != 2
        || !elapsedMilliseconds || !peakWorkingSetBytes
        || (lastElapsedMilliseconds_
          && *elapsedMilliseconds < *lastElapsedMilliseconds_)
        || *peakWorkingSetBytes < maximumWorkingSetBytes_
        || (payload.contains("geometryMapResultSha256")
          && !isSha256(geometryMapResultSha256)))
      {
        fail(protocolFailure("Worker result payload or geometry revision is invalid"));
        return false;
      }
      pendingResult_ = GmshWorkerResult{
        static_cast<domain::GeometryRevision>(revision),
        resultPath,
        meshSha256,
        meshBinarySha256,
        geometryMapResultSha256,
        qualitySha256,
        static_cast<std::uint64_t>(nodes),
        static_cast<std::uint64_t>(triangles),
        static_cast<std::uint64_t>(tetrahedra),
        *elapsedMilliseconds,
        *peakWorkingSetBytes,
        effectiveSettings.value_or(domain::MeshGenerationSettings{}),
        *effectiveResourceLimits,
        effectiveOptimization,
        localConstraintCount,
        localConstraintsSha256,
      };
      return true;
    }

    fail(protocolFailure(QString("Unknown Worker message type: %1").arg(type)));
    return false;
  }

  void sendHelloAck()
  {
    const QJsonObject message{
      {"type", "helloAck"},
      {"protocol", QJsonObject{{"major", ProtocolMajor}, {"minor", ProtocolMinor}}},
      {"messageId", "main-1"},
      {"jobId", request_.jobId},
      {"timestampUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
      {"payload", QJsonObject{
        {"workspace", QDir::cleanPath(request_.workspace)},
        {"mainBuildId", request_.mainBuildId},
      }},
    };
    const QByteArray line = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    if (process_.write(line) != line.size())
    {
      fail(makeFailure(
        GmshWorkerFailureKind::WorkerLost,
        "MESH_WORKER_LOST",
        "initializing",
        "Cannot write helloAck to the Worker"));
    }
  }

  void sendCancel()
  {
    const QJsonObject message{
      {"type", "cancel"},
      {"protocol", QJsonObject{{"major", ProtocolMajor}, {"minor", ProtocolMinor}}},
      {"messageId", "main-cancel-1"},
      {"jobId", request_.jobId},
      {"timestampUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
      {"payload", QJsonObject{
        {"reason", cancellationReason_},
        {"deadlineUtc", cancellationDeadlineUtc_},
      }},
    };
    const QByteArray line = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    if (process_.write(line) != line.size())
    {
      fail(makeFailure(
        GmshWorkerFailureKind::WorkerLost,
        "MESH_WORKER_LOST",
        lastStage_,
        "Cannot write cancel to the Worker"));
    }
  }

  void fail(GmshWorkerFailure failure)
  {
    if (terminalEmitted_)
    {
      return;
    }
    terminalEmitted_ = true;
    cancellationDeadline_.stop();
    resourceDeadline_.stop();
#ifdef _WIN32
    closeJobObject();
#endif
    if (process_.state() != QProcess::NotRunning)
    {
      process_.kill();
      process_.waitForFinished(5000);
    }
    emit owner_->failed(failure);
  }

  GmshWorkerClient* owner_ = nullptr;
  QProcess process_;
  QTimer cancellationDeadline_;
  QTimer resourceDeadline_;
#ifdef _WIN32
  HANDLE workerJob_ = nullptr;
#endif
  GmshWorkerLaunchRequest request_;
  QByteArray outputBuffer_;
  QByteArray errorOutput_;
  std::optional<GmshWorkerResult> pendingResult_;
  std::optional<GmshWorkerCancellation> pendingCancellation_;
  QString lastStage_;
  std::optional<std::uint64_t> lastElapsedMilliseconds_;
  std::uint64_t maximumWorkingSetBytes_ = 0;
  bool helloReceived_ = false;
  bool terminalEmitted_ = false;
  bool cancellationRequested_ = false;
  bool cancellationAcknowledged_ = false;
  bool forcedCancellation_ = false;
  QString cancellationReason_;
  QString cancellationDeadlineUtc_;
};

GmshWorkerClient::GmshWorkerClient(QObject* parent)
  : QObject(parent)
  , implementation_(std::make_unique<Implementation>(this))
{
}

GmshWorkerClient::~GmshWorkerClient() = default;

std::optional<GmshWorkerFailure> GmshWorkerClient::start(
  const GmshWorkerLaunchRequest& request)
{
  return implementation_->start(request);
}

std::optional<GmshWorkerFailure> GmshWorkerClient::cancel(
  const QString& reason,
  int deadlineMilliseconds)
{
  return implementation_->cancel(reason, deadlineMilliseconds);
}

bool GmshWorkerClient::isRunning() const noexcept
{
  return implementation_->isRunning();
}

bool GmshWorkerClient::isCancelling() const noexcept
{
  return implementation_->isCancelling();
}
}
