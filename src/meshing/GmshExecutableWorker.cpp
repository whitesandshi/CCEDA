#include "meshing/GeometryMap.h"
#include "meshing/MeshBinaryCodec.h"
#include "meshing/MeshQualityJson.h"
#include "domain/MeshGenerationSettings.h"
#include "domain/MeshOptimizationSettings.h"
#include "domain/MeshingResourceLimits.h"

#include <gmsh.h>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

namespace
{
constexpr int ProtocolMajor = 0;
constexpr int ProtocolMinor = 1;
constexpr qint64 MaximumJsonBytes = 64 * 1024;
constexpr std::uint64_t MaximumNeutralNodes = 10'000'000;
constexpr std::uint64_t MaximumNeutralElements = 40'000'000;
constexpr std::size_t MaximumDiagnosticLogBytes = 2 * 1024 * 1024;
constexpr int GmshAlgo3DDelaunay = 1;
constexpr int GmshAlgo3DHxt = 10;
constexpr int GmshElementTypeTriangle3 = 2;
constexpr int GmshElementTypeTetrahedron4 = 4;

class GmshSdkSession
{
public:
  GmshSdkSession()
  {
    gmsh::initialize(0, nullptr, /*readConfigFiles=*/false, /*run=*/false);
    gmsh::option::setNumber("General.Terminal", 0.0);
    gmsh::option::setNumber("General.Verbosity", 4.0);
    gmsh::option::setNumber("General.AbortOnError", 2.0);
    initialized_ = true;
  }

  ~GmshSdkSession()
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

  GmshSdkSession(const GmshSdkSession&) = delete;
  GmshSdkSession& operator=(const GmshSdkSession&) = delete;

private:
  bool initialized_ = false;
};

std::optional<std::uint32_t> boundedUnsignedInteger(
  const QJsonValue& value,
  std::uint32_t maximum)
{
  if (!value.isDouble())
  {
    return std::nullopt;
  }
  const qint64 integer = value.toInteger(-1);
  if (integer < 0 || integer > static_cast<qint64>(maximum)
    || value.toDouble() != static_cast<double>(integer))
  {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(integer);
}

std::optional<std::uint64_t> boundedUnsignedInteger64(
  const QJsonValue& value,
  std::uint64_t maximum)
{
  if (!value.isDouble())
  {
    return std::nullopt;
  }
  const qint64 integer = value.toInteger(-1);
  if (integer < 0 || static_cast<std::uint64_t>(integer) > maximum
    || value.toDouble() != static_cast<double>(integer))
  {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>(integer);
}

std::optional<cceda::domain::MeshGenerationAlgorithm> meshAlgorithm(
  const QJsonValue& value)
{
  if (!value.isString())
  {
    return std::nullopt;
  }
  const QString id = value.toString();
  if (id == "delaunay")
  {
    return cceda::domain::MeshGenerationAlgorithm::Delaunay;
  }
  if (id == "hxt")
  {
    return cceda::domain::MeshGenerationAlgorithm::Hxt;
  }
  return std::nullopt;
}

QString meshAlgorithmId(cceda::domain::MeshGenerationAlgorithm algorithm)
{
  return algorithm == cceda::domain::MeshGenerationAlgorithm::Hxt
    ? QStringLiteral("hxt")
    : QStringLiteral("delaunay");
}

std::vector<std::string> sourceGeometryIds(
  const cceda::meshing::GeometryMapRegion& region)
{
  const QStringList ids = region.sourceSolidGeometryIds.isEmpty()
    ? QStringList{region.solidGeometryId}
    : region.sourceSolidGeometryIds;
  std::vector<std::string> result;
  result.reserve(static_cast<std::size_t>(ids.size()));
  for (const QString& id : ids)
  {
    result.push_back(id.toStdString());
  }
  return result;
}

QString utcTimestamp()
{
  return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

void sendMessage(const QString& type, const QString& jobId, const QJsonObject& payload)
{
  static quint64 messageId = 0;
  const QJsonObject message{
    {"type", type},
    {"protocol", QJsonObject{{"major", ProtocolMajor}, {"minor", ProtocolMinor}}},
    {"messageId", QString::number(++messageId)},
    {"jobId", jobId},
    {"timestampUtc", utcTimestamp()},
    {"payload", payload},
  };
  const QByteArray line = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
  std::fwrite(line.constData(), 1, static_cast<std::size_t>(line.size()), stdout);
  std::fflush(stdout);
}

int fail(
  const QString& jobId,
  const QString& code,
  const QString& stage,
  const QString& detail,
  const QStringList& failedGeometryIds = {},
  const QStringList& succeededGeometryIds = {})
{
  const bool retryable = code == "MESH_SURFACE_GENERATION_FAILED"
    || code == "MESH_VOLUME_GENERATION_FAILED";
  QJsonObject payload{
    {"code", code},
    {"stage", stage},
    {"summaryKey", "meshing.worker_failed"},
    {"retryable", retryable},
    {"detail", detail},
  };
  if (!failedGeometryIds.isEmpty())
  {
    payload.insert("sourceGeometryIds", QJsonArray::fromStringList(failedGeometryIds));
  }
  if (!succeededGeometryIds.isEmpty())
  {
    payload.insert("succeededGeometryIds",
      QJsonArray::fromStringList(succeededGeometryIds));
  }
  sendMessage("error", jobId, payload);
  return 1;
}

std::uint64_t currentWorkingSetBytes()
{
#ifdef Q_OS_WIN
  PROCESS_MEMORY_COUNTERS counters{};
  counters.cb = sizeof(counters);
  const bool succeeded = GetProcessMemoryInfo(
    GetCurrentProcess(), &counters, static_cast<DWORD>(sizeof(counters))) != FALSE;
  return succeeded
    ? static_cast<std::uint64_t>(counters.WorkingSetSize)
    : 0;
#else
  return 0;
#endif
}

class JobTelemetry
{
public:
  JobTelemetry()
  {
    elapsed_.start();
  }

  QJsonObject progress()
  {
    const std::uint64_t workerBytes = currentWorkingSetBytes();
    constexpr std::uint64_t MaximumJsonInteger =
      static_cast<std::uint64_t>((std::numeric_limits<qint64>::max)());
    const std::uint64_t workingSetBytes = (std::min)(workerBytes, MaximumJsonInteger);
    currentWorkingSetBytes_ = workingSetBytes;
    peakWorkingSetBytes_ = (std::max)(peakWorkingSetBytes_, workingSetBytes);
    return {
      {"elapsedMilliseconds", elapsed_.elapsed()},
      {"workingSetBytes", static_cast<qint64>(workingSetBytes)},
    };
  }

  QJsonObject statistics() const
  {
    return {
      {"elapsedMilliseconds", elapsed_.elapsed()},
      {"peakWorkingSetBytes", static_cast<qint64>(peakWorkingSetBytes_)},
    };
  }

  [[nodiscard]] std::uint64_t elapsedMilliseconds() const noexcept
  {
    return static_cast<std::uint64_t>(elapsed_.elapsed());
  }

  [[nodiscard]] std::uint64_t workingSetBytes() const noexcept
  {
    return currentWorkingSetBytes_;
  }

private:
  QElapsedTimer elapsed_;
  std::uint64_t currentWorkingSetBytes_ = 0;
  std::uint64_t peakWorkingSetBytes_ = 0;
};

void sendProgress(
  const QString& jobId,
  const QString& stage,
  int percent,
  JobTelemetry& telemetry)
{
  QJsonObject payload{
    {"stage", stage},
    {"percent", percent},
    {"messageKey", QString("meshing.stage.%1").arg(stage)},
  };
  const QJsonObject sample = telemetry.progress();
  payload.insert("elapsedMilliseconds", sample.value("elapsedMilliseconds"));
  payload.insert("workingSetBytes", sample.value("workingSetBytes"));
  sendMessage("progress", jobId, payload);
}

std::optional<QJsonObject> readJsonFile(const QString& path, QString& error)
{
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
  {
    error = QString("Cannot open %1: %2").arg(path, file.errorString());
    return std::nullopt;
  }
  if (file.size() > MaximumJsonBytes)
  {
    error = QString("JSON file exceeds %1 bytes").arg(MaximumJsonBytes);
    return std::nullopt;
  }
  QJsonParseError parseError;
  const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject())
  {
    error = QString("Invalid JSON object in %1: %2").arg(path, parseError.errorString());
    return std::nullopt;
  }
  return document.object();
}

enum class ControlReadStatus
{
  None,
  Message,
  Closed,
  Error,
};

struct ControlReadResult
{
  ControlReadStatus status = ControlReadStatus::None;
  QJsonObject message;
  QString error;
};

class ControlChannel
{
public:
  ControlReadResult readBlocking()
  {
    return read(true);
  }

  ControlReadResult poll()
  {
    return read(false);
  }

private:
  enum class NativeReadStatus
  {
    None,
    Data,
    Closed,
    Error,
  };

  ControlReadResult read(bool blocking)
  {
    while (true)
    {
      const qsizetype delimiter = buffer_.indexOf('\n');
      if (delimiter >= 0)
      {
        const QByteArray line = buffer_.left(delimiter);
        buffer_.remove(0, delimiter + 1);
        if (line.isEmpty() || line.size() > MaximumJsonBytes)
        {
          return {ControlReadStatus::Error, {}, "Empty or oversized control message"};
        }
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject())
        {
          return {
            ControlReadStatus::Error,
            {},
            QString("Invalid control JSON: %1").arg(parseError.errorString()),
          };
        }
        return {ControlReadStatus::Message, document.object(), {}};
      }
      if (buffer_.size() > MaximumJsonBytes)
      {
        return {ControlReadStatus::Error, {}, "Control message exceeds the byte limit"};
      }

      QString error;
      const NativeReadStatus nativeStatus = readNative(blocking, error);
      if (nativeStatus == NativeReadStatus::Data)
      {
        continue;
      }
      if (nativeStatus == NativeReadStatus::Closed)
      {
        return {ControlReadStatus::Closed, {}, "Main control channel closed"};
      }
      if (nativeStatus == NativeReadStatus::Error)
      {
        return {ControlReadStatus::Error, {}, std::move(error)};
      }
      return {};
    }
  }

  NativeReadStatus readNative(bool blocking, QString& error)
  {
    char chunk[4096];
#ifdef Q_OS_WIN
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr || input == INVALID_HANDLE_VALUE)
    {
      error = "Cannot access standard input";
      return NativeReadStatus::Error;
    }
    const DWORD inputType = GetFileType(input);
    if (!blocking && inputType == FILE_TYPE_DISK)
    {
      return NativeReadStatus::None;
    }
    DWORD available = 0;
    if (!blocking)
    {
      if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
      {
        const DWORD errorCode = GetLastError();
        if (errorCode == ERROR_BROKEN_PIPE)
        {
          return NativeReadStatus::Closed;
        }
        error = QString("Cannot inspect control pipe: Windows error %1")
          .arg(errorCode);
        return NativeReadStatus::Error;
      }
      if (available == 0)
      {
        return NativeReadStatus::None;
      }
    }
    const DWORD requested = blocking
      ? static_cast<DWORD>(sizeof(chunk))
      : qMin<DWORD>(available, static_cast<DWORD>(sizeof(chunk)));
    DWORD bytesRead = 0;
    if (!ReadFile(input, chunk, requested, &bytesRead, nullptr))
    {
      const DWORD errorCode = GetLastError();
      if (errorCode == ERROR_BROKEN_PIPE)
      {
        return NativeReadStatus::Closed;
      }
      error = QString("Cannot read control pipe: Windows error %1")
        .arg(errorCode);
      return NativeReadStatus::Error;
    }
    if (bytesRead == 0)
    {
      return NativeReadStatus::Closed;
    }
    buffer_.append(chunk, static_cast<qsizetype>(bytesRead));
#else
    if (!blocking)
    {
      pollfd descriptor{STDIN_FILENO, POLLIN, 0};
      const int pollResult = ::poll(&descriptor, 1, 0);
      if (pollResult < 0)
      {
        error = "Cannot inspect control pipe";
        return NativeReadStatus::Error;
      }
      if (pollResult == 0)
      {
        return NativeReadStatus::None;
      }
      if ((descriptor.revents & (POLLERR | POLLNVAL)) != 0)
      {
        error = "Control pipe reported an error";
        return NativeReadStatus::Error;
      }
      if ((descriptor.revents & POLLIN) == 0
        && (descriptor.revents & POLLHUP) != 0)
      {
        return NativeReadStatus::Closed;
      }
    }
    const ssize_t bytesRead = ::read(STDIN_FILENO, chunk, sizeof(chunk));
    if (bytesRead < 0)
    {
      error = "Cannot read control pipe";
      return NativeReadStatus::Error;
    }
    if (bytesRead == 0)
    {
      return NativeReadStatus::Closed;
    }
    buffer_.append(chunk, static_cast<qsizetype>(bytesRead));
#endif
    return NativeReadStatus::Data;
  }

  QByteArray buffer_;
};

QString sha256(const QString& path, QString& error)
{
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
  {
    error = QString("Cannot hash %1: %2").arg(path, file.errorString());
    return {};
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&file))
  {
    error = QString("Cannot read %1 while hashing").arg(path);
    return {};
  }
  return QString::fromLatin1(hash.result().toHex());
}

std::optional<QString> workspacePath(
  const QString& workspace,
  const QString& relativePath,
  QString& error)
{
  if (relativePath.isEmpty() || QDir::isAbsolutePath(relativePath))
  {
    error = QString("Expected a relative workspace path: %1").arg(relativePath);
    return std::nullopt;
  }
  const QString cleanRelative = QDir::cleanPath(relativePath);
  if (cleanRelative == ".." || cleanRelative.startsWith("../") || cleanRelative.startsWith("..\\"))
  {
    error = QString("Path escapes workspace: %1").arg(relativePath);
    return std::nullopt;
  }
  const QString absolute =
    QDir::fromNativeSeparators(QDir::cleanPath(QDir(workspace).absoluteFilePath(cleanRelative)));
  const QString prefix =
    QDir::fromNativeSeparators(QDir::cleanPath(workspace)) + '/';
  if (!absolute.startsWith(prefix, Qt::CaseInsensitive))
  {
    error = QString("Path escapes workspace: %1").arg(relativePath);
    return std::nullopt;
  }
  return absolute;
}

bool writeJsonAtomically(const QString& path, const QJsonObject& object, QString& error)
{
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly))
  {
    error = QString("Cannot write %1: %2").arg(path, file.errorString());
    return false;
  }
  if (file.write(QJsonDocument(object).toJson(QJsonDocument::Indented)) < 0 || !file.commit())
  {
    error = QString("Cannot commit %1: %2").arg(path, file.errorString());
    return false;
  }
  return true;
}

bool writeByteArrayAtomically(
  const QString& path,
  const QByteArray& bytes,
  QString& error)
{
  if (bytes.isEmpty())
  {
    error = "Artifact payload is empty";
    return false;
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly))
  {
    error = QString("Cannot write %1: %2").arg(path, file.errorString());
    return false;
  }
  if (file.write(bytes) != bytes.size() || !file.commit())
  {
    error = QString("Cannot commit %1: %2").arg(path, file.errorString());
    return false;
  }
  return true;
}

bool writeBinaryAtomically(
  const QString& path,
  const std::vector<std::uint8_t>& bytes,
  QString& error)
{
  if (bytes.empty()
    || bytes.size() > static_cast<std::size_t>((std::numeric_limits<qint64>::max)()))
  {
    error = "Neutral mesh payload size is invalid";
    return false;
  }
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly))
  {
    error = QString("Cannot write %1: %2").arg(path, file.errorString());
    return false;
  }
  const qint64 byteCount = static_cast<qint64>(bytes.size());
  if (file.write(reinterpret_cast<const char*>(bytes.data()), byteCount)
      != byteCount
    || !file.commit())
  {
    error = QString("Cannot commit %1: %2").arg(path, file.errorString());
    return false;
  }
  return true;
}

void writeDiagnosticLog(const QString& logPath, const std::vector<std::string>& lines)
{
  QSaveFile file(logPath);
  if (!file.open(QIODevice::WriteOnly))
  {
    return;
  }
  std::size_t written = 0;
  for (const std::string& line : lines)
  {
    const std::size_t needed = line.size() + 1;
    if (written + needed > MaximumDiagnosticLogBytes)
    {
      const QByteArray notice = "\n[CCEDA] Diagnostic log truncated at byte budget.\n";
      file.write(notice);
      break;
    }
    file.write(line.data(), static_cast<qint64>(line.size()));
    file.write("\n", 1);
    written += needed;
  }
  file.commit();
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

struct CancellationRequest
{
  QString reason;
  QString deadlineUtc;
};

std::optional<CancellationRequest> parseCancellation(
  const QJsonObject& message,
  const QString& jobId,
  QString& error)
{
  const QJsonObject protocol = message.value("protocol").toObject();
  const QJsonObject payload = message.value("payload").toObject();
  const QString reason = payload.value("reason").toString();
  const QString deadlineUtc = payload.value("deadlineUtc").toString();
  if (!hasOnlyKeys(message,
      {"type", "protocol", "messageId", "jobId", "timestampUtc", "payload"})
    || !hasOnlyKeys(protocol, {"major", "minor"})
    || message.value("type").toString() != "cancel"
    || protocol.value("major").toInt(-1) != ProtocolMajor
    || protocol.value("minor").toInt(-1) < ProtocolMinor
    || message.value("messageId").toString().isEmpty()
    || message.value("jobId").toString() != jobId
    || !QDateTime::fromString(
      message.value("timestampUtc").toString(), Qt::ISODateWithMs).isValid()
    || !hasOnlyKeys(payload, {"reason", "deadlineUtc"})
    || reason.trimmed() != reason || reason.isEmpty() || reason.size() > 256
    || !QDateTime::fromString(deadlineUtc, Qt::ISODateWithMs).isValid())
  {
    error = "Cancellation message does not match the active job or protocol";
    return std::nullopt;
  }
  return CancellationRequest{reason, deadlineUtc};
}

class WorkerRuntimeGuard
{
public:
  WorkerRuntimeGuard(
    QString jobId,
    ControlChannel& controlChannel,
    JobTelemetry& telemetry,
    cceda::domain::MeshingResourceLimits limits,
    std::function<void()> cleanup)
    : jobId_(std::move(jobId))
    , controlChannel_(controlChannel)
    , telemetry_(telemetry)
    , limits_(limits)
    , cleanup_(std::move(cleanup))
  {
  }

  std::optional<int> checkCancellation(const QString& stage)
  {
    const ControlReadResult control = controlChannel_.poll();
    if (control.status == ControlReadStatus::None)
    {
      return std::nullopt;
    }
    if (control.status == ControlReadStatus::Closed
      || control.status == ControlReadStatus::Error)
    {
      cleanup_();
      return fail(jobId_, "MESH_WORKER_LOST", stage, control.error);
    }
    QString cancellationError;
    const auto cancellation =
      parseCancellation(control.message, jobId_, cancellationError);
    if (!cancellation)
    {
      cleanup_();
      return fail(jobId_, "MESH_PROTOCOL_INCOMPATIBLE", stage, cancellationError);
    }
    sendMessage("cancelAck", jobId_, QJsonObject{
      {"reason", cancellation->reason},
      {"deadlineUtc", cancellation->deadlineUtc},
    });
    cleanup_();
    sendMessage("cancelled", jobId_, QJsonObject{
      {"reason", cancellation->reason},
      {"stage", stage},
      {"forced", false},
    });
    return 0;
  }

  std::optional<int> checkResourceLimits(const QString& stage)
  {
    const bool elapsedExceeded =
      limits_.maximumElapsedMilliseconds > 0
      && telemetry_.elapsedMilliseconds() >= limits_.maximumElapsedMilliseconds;
    const bool workingSetExceeded =
      limits_.maximumWorkingSetBytes > 0
      && telemetry_.workingSetBytes() >= limits_.maximumWorkingSetBytes;
    if (!elapsedExceeded && !workingSetExceeded)
    {
      return std::nullopt;
    }
    cleanup_();
    return fail(jobId_, "MESH_RESOURCE_LIMIT", stage,
      elapsedExceeded
        ? QString("Meshing exceeded the configured %1 ms wall-clock limit")
            .arg(limits_.maximumElapsedMilliseconds)
        : QString("Meshing exceeded the configured %1 byte working-set limit")
            .arg(limits_.maximumWorkingSetBytes));
  }

  // Runs a blocking Gmsh SDK operation on a compute thread while polling
  // cancellation, enforcing resource limits, and publishing 4 Hz telemetry.
  // If cancelled or resource-limited mid-call, terminates the isolated single-job
  // Worker process immediately after flushing control messages and cleaning up.
  struct MonitoredResult
  {
    bool succeeded = false;
    QString error;
    std::optional<int> terminalExitCode;
  };

  MonitoredResult runMonitored(
    const QString& stage,
    int percent,
    std::function<bool(QString&)> work)
  {
    if (const auto cancelled = checkCancellation(stage))
    {
      return {false, {}, *cancelled};
    }
    if (const auto limited = checkResourceLimits(stage))
    {
      return {false, {}, *limited};
    }

    std::atomic<bool> done{false};
    bool succeeded = false;
    QString workError;
    std::thread computeThread([&] {
      try
      {
        succeeded = work(workError);
      }
      catch (const std::exception& ex)
      {
        workError = QString::fromUtf8(
          ex.what() != nullptr ? ex.what() : "Gmsh SDK exception");
        succeeded = false;
      }
      catch (...)
      {
        workError = QStringLiteral("Unknown Gmsh SDK exception");
        succeeded = false;
      }
      done.store(true, std::memory_order_release);
    });

    QElapsedTimer telemetryTimer;
    telemetryTimer.start();
    while (!done.load(std::memory_order_acquire))
    {
      if (const auto cancelled = checkCancellation(stage))
      {
        computeThread.detach();
        std::fflush(stdout);
        std::_Exit(*cancelled);
      }
      if (const auto limited = checkResourceLimits(stage))
      {
        computeThread.detach();
        std::fflush(stdout);
        std::_Exit(*limited);
      }
      if (telemetryTimer.elapsed() >= 250)
      {
        sendProgress(jobId_, stage, percent, telemetry_);
        telemetryTimer.restart();
        if (const auto limited = checkResourceLimits(stage))
        {
          computeThread.detach();
          std::fflush(stdout);
          std::_Exit(*limited);
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    computeThread.join();

    if (const auto cancelled = checkCancellation(stage))
    {
      return {false, {}, *cancelled};
    }
    if (const auto limited = checkResourceLimits(stage))
    {
      return {false, {}, *limited};
    }
    return {succeeded, std::move(workError), std::nullopt};
  }

private:
  QString jobId_;
  ControlChannel& controlChannel_;
  JobTelemetry& telemetry_;
  cceda::domain::MeshingResourceLimits limits_;
  std::function<void()> cleanup_;
};

struct GmshNodeCoordinateLookup
{
  std::vector<double> coords;
  std::vector<std::size_t> denseIndex;
  std::unordered_map<std::size_t, std::size_t> sparseIndex;
  bool useDense = false;

  bool populate(QString& error)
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

  std::optional<std::array<double, 3>> find(std::size_t gmshNodeTag) const noexcept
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
};

struct MappedRegion
{
  const cceda::meshing::GeometryMapRegion* region = nullptr;
  std::vector<int> volumeTags;
  std::vector<int> surfaceTags;
};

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
  cceda::domain::MeshRegionId regionId,
  cceda::domain::MeshGeometryIdIndex elementGeometryIndex,
  cceda::domain::MeshGeometryIdIndex nodeGeometryIndex,
  const GmshNodeCoordinateLookup& nodeLookup,
  std::unordered_map<std::size_t, cceda::domain::MeshNodeId>& gmshToNeutralNodeId,
  cceda::domain::MeshNodeId& nextNodeId,
  cceda::domain::MeshElementId& nextElementId,
  cceda::domain::MeshModel& mesh,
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
  const cceda::domain::MeshElementType neutralType =
    expectedElementType == GmshElementTypeTriangle3
      ? cceda::domain::MeshElementType::Triangle3
      : cceda::domain::MeshElementType::Tetrahedron4;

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
      cceda::domain::MeshElement element;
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
          const cceda::domain::MeshNodeId assignedId = nextNodeId++;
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

void applyMeshGenerationOptions(
  const cceda::domain::MeshGenerationSettings& settings)
{
  gmsh::option::setNumber(
    "Mesh.Algorithm3D",
    settings.algorithm == cceda::domain::MeshGenerationAlgorithm::Hxt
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
  const std::optional<cceda::domain::MeshOptimizationMode> optMode =
    optModeId == "standard"
      ? std::optional(cceda::domain::MeshOptimizationMode::Standard)
      : optModeId == "multi-pass"
        ? std::optional(cceda::domain::MeshOptimizationMode::MultiPass)
        : std::nullopt;
  const auto optThreads = boundedUnsignedInteger(
    optimizationJson.value("maximumThreads"),
    cceda::domain::MaximumMeshingThreads);
  const auto maximumElapsedMilliseconds = boundedUnsignedInteger64(
    resourceLimits.value("maximumElapsedMilliseconds"),
    cceda::domain::MaximumMeshingElapsedMilliseconds);
  const auto maximumWorkingSetBytes = boundedUnsignedInteger64(
    resourceLimits.value("maximumWorkingSetBytes"),
    cceda::domain::MaximumMeshingWorkingSetBytes);

  if (geometryRevision <= 0 || targetMeshRevision <= 0
    || !hasOnlyKeys(input, {"meshBinaryPath", "sha256"})
    || !hasOnlyKeys(output,
      {"meshPath", "meshBinaryPath", "qualityPath", "resultPath"})
    || !hasOnlyKeys(optimizationJson, {"mode", "maximumThreads"})
    || !optMode || !optThreads
    || !hasOnlyKeys(resourceLimits,
      {"maximumElapsedMilliseconds", "maximumWorkingSetBytes"})
    || !maximumElapsedMilliseconds || !maximumWorkingSetBytes)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "Optimization request fields are missing or unsupported");
  }

  const cceda::domain::MeshOptimizationRequest effectiveOptimization{
    static_cast<cceda::domain::MeshRevision>(targetMeshRevision),
    static_cast<cceda::domain::GeometryRevision>(geometryRevision),
    *optMode,
    *optThreads,
  };
  const cceda::domain::MeshingResourceLimits effectiveResourceLimits{
    *maximumElapsedMilliseconds,
    *maximumWorkingSetBytes,
  };
  if (!cceda::domain::isValidMeshOptimizationRequest(effectiveOptimization)
    || !cceda::domain::isValidMeshingResourceLimits(effectiveResourceLimits))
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
  const cceda::meshing::MeshBinaryReadResult decodedInput =
    cceda::meshing::readMeshBinary(
      inputBinaryBytes,
      cceda::domain::MeshValidationMode::CommittedMesh);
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

  cceda::domain::MeshModel optimizedMesh = *decodedInput.mesh;
  std::vector<std::string> diagnosticLog;

  sendProgress(jobId, "optimizing", 35, telemetry);
  const int passCount =
    effectiveOptimization.mode == cceda::domain::MeshOptimizationMode::MultiPass
      ? 5 : 1;
  const auto optRun = guard.runMonitored(
    "optimizing", 35, [&](QString& workError) -> bool {
      gmsh::logger::start();
      gmsh::clear();
      gmsh::model::add("optimize-job");
      gmsh::option::setNumber(
        "General.NumThreads",
        static_cast<double>(effectiveOptimization.maximumThreads));

      using GroupKey = std::pair<cceda::domain::MeshRegionId, cceda::domain::MeshGeometryIdIndex>;
      std::map<GroupKey, std::vector<const cceda::domain::MeshElement*>> surfaceGroups;
      std::map<GroupKey, std::vector<const cceda::domain::MeshElement*>> volumeGroups;
      for (const auto& element : optimizedMesh.elements)
      {
        const GroupKey key{element.regionId, element.geometryIdIndex};
        if (element.type == cceda::domain::MeshElementType::Triangle3)
        {
          surfaceGroups[key].push_back(&element);
        }
        else
        {
          volumeGroups[key].push_back(&element);
        }
      }

      std::map<cceda::domain::MeshRegionId, std::vector<int>> regionSurfaceTags;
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
      std::unordered_map<cceda::domain::MeshNodeId, std::pair<int, int>> nodeEntity;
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

  qint64 optNodes = static_cast<qint64>(optimizedMesh.nodes.size());
  qint64 optTriangles = 0;
  qint64 optTetrahedra = 0;
  for (const auto& element : optimizedMesh.elements)
  {
    if (element.type == cceda::domain::MeshElementType::Triangle3)
    {
      ++optTriangles;
    }
    else if (element.type == cceda::domain::MeshElementType::Tetrahedron4)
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
  const cceda::mesh_quality::MeshQualityEvaluationResult evaluated =
    cceda::mesh_quality::evaluateMeshQuality(
      optimizedMesh,
      cceda::domain::MeshValidationMode::WorkerArtifact);
  if (!evaluated.succeeded())
  {
    removeOptArtifacts();
    return fail(jobId, "MESH_QUALITY_INVALID", "evaluating-quality",
      "Optimized neutral mesh quality evaluation rejected the mesh structure");
  }
  const cceda::meshing::MeshQualityJsonWriteResult qualityJson =
    cceda::meshing::writeMeshQualityJson(*evaluated.report, jobId);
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
  const cceda::meshing::MeshBinaryWriteResult encoded =
    cceda::meshing::writeMeshBinary(
      optimizedMesh,
      cceda::domain::MeshValidationMode::WorkerArtifact);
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
} // namespace

int main(int argc, char* argv[])
{
  QCoreApplication application(argc, argv);
  QCoreApplication::setApplicationName("cceda_gmsh_worker");
  QCoreApplication::setApplicationVersion("0.2-sdk");

  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addVersionOption();
  const QCommandLineOption workspaceOption("workspace", "Absolute job workspace.", "path");
  const QCommandLineOption gmshOption(
    "gmsh", "Optional legacy Gmsh executable path (unused by SDK worker).", "path");
  parser.addOption(workspaceOption);
  parser.addOption(gmshOption);
  parser.process(application);

  const QString workspace = QDir::cleanPath(parser.value(workspaceOption));
  if (!QDir::isAbsolutePath(workspace) || !QFileInfo(workspace).isDir())
  {
    return fail({}, "MESH_INPUT_INVALID", "initializing",
      "--workspace must name an existing absolute directory");
  }

  std::unique_ptr<GmshSdkSession> gmshSession;
  try
  {
    gmshSession = std::make_unique<GmshSdkSession>();
  }
  catch (const std::exception& ex)
  {
    return fail({}, "MESH_WORKER_LOST", "initializing",
      QString("Cannot initialize Gmsh SDK: %1")
        .arg(QString::fromUtf8(ex.what() ? ex.what() : "unknown error")));
  }
  catch (...)
  {
    return fail({}, "MESH_WORKER_LOST", "initializing",
      "Cannot initialize Gmsh SDK");
  }

  const QString backendVersion = QStringLiteral(GMSH_API_VERSION);
  sendMessage("hello", {}, QJsonObject{
    {"workerVersion", QCoreApplication::applicationVersion()},
    {"buildId", "gmsh-sdk-adapter"},
    {"backendId", "gmsh"},
    {"backendVersion", backendVersion},
    {"capabilities", QJsonObject{
      {"dimensions", QJsonArray{3}},
      {"elementTypes", QJsonArray{"Triangle3", "Tetrahedron4"}},
      {"modes", QJsonArray{"independent-solids", "conformal-multi-region"}},
      {"optimization", true},
      {"quality", true},
    }},
  });

  ControlChannel controlChannel;
  const ControlReadResult helloAckRead = controlChannel.readBlocking();
  if (helloAckRead.status != ControlReadStatus::Message)
  {
    return fail({}, "MESH_PROTOCOL_INCOMPATIBLE", "initializing",
      helloAckRead.error.isEmpty() ? "Missing helloAck" : helloAckRead.error);
  }
  const QJsonObject helloAck = helloAckRead.message;
  const QString jobId = helloAck.value("jobId").toString();
  const QJsonObject ackProtocol = helloAck.value("protocol").toObject();
  const QString acknowledgedWorkspace =
    QDir::cleanPath(helloAck.value("payload").toObject().value("workspace").toString());
  if (helloAck.value("type").toString() != "helloAck"
    || ackProtocol.value("major").toInt(-1) != ProtocolMajor
    || jobId.isEmpty()
    || acknowledgedWorkspace.compare(workspace, Qt::CaseInsensitive) != 0)
  {
    return fail(jobId, "MESH_PROTOCOL_INCOMPATIBLE", "initializing",
      "helloAck does not match Worker protocol or workspace");
  }

  JobTelemetry telemetry;
  sendProgress(jobId, "initializing", 5, telemetry);
  QString error;
  const auto request = readJsonFile(QDir(workspace).filePath("request.json"), error);
  if (!request)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing", error);
  }
  const QJsonObject requestObject = *request;
  const QString jobKind = requestObject.value("jobKind").toString("generate");
  if (jobKind == "optimize")
  {
    return runOptimizationJob(
      jobId, workspace, requestObject, backendVersion, controlChannel, telemetry);
  }

  if (!hasOnlyKeys(*request,
      {"protocol", "jobId", "sourceGeometryRevision", "geometry", "output",
        "settings", "resourceLimits"})
    || request->value("jobId").toString() != jobId
    || request->value("protocol").toObject().value("major").toInt(-1) != ProtocolMajor)
  {
    return fail(jobId, "MESH_INPUT_INVALID", "initializing",
      "request contains unknown fields or mismatched identity");
  }

  const qint64 geometryRevision = request->value("sourceGeometryRevision").toInteger(-1);
  const QJsonObject geometry = request->value("geometry").toObject();
  const QJsonObject output = request->value("output").toObject();
  const QJsonObject settings = request->value("settings").toObject();
  const QJsonObject resourceLimits =
    request->value("resourceLimits").toObject();
  const auto curvatureElements = boundedUnsignedInteger(
    settings.value("curvatureElementsPerCircle"),
    cceda::domain::MaximumCurvatureElementsPerCircle);
  const auto maximumThreads = boundedUnsignedInteger(
    settings.value("maximumThreads"),
    cceda::domain::MaximumMeshingThreads);
  const auto algorithm = meshAlgorithm(settings.value("algorithm"));
  const auto maximumElapsedMilliseconds = boundedUnsignedInteger64(
    resourceLimits.value("maximumElapsedMilliseconds"),
    cceda::domain::MaximumMeshingElapsedMilliseconds);
  const auto maximumWorkingSetBytes = boundedUnsignedInteger64(
    resourceLimits.value("maximumWorkingSetBytes"),
    cceda::domain::MaximumMeshingWorkingSetBytes);
  const QJsonObject geometrySchema = geometry.value("schema").toObject();
  const QJsonObject brep = geometry.value("brep").toObject();
  const QJsonObject geometryMapArtifact = geometry.value("map").toObject();
  if (geometryRevision <= 0
    || !hasOnlyKeys(geometry,
      {"schema", "mode", "canonicalUnit", "brep", "map"})
    || !hasOnlyKeys(geometrySchema, {"major", "minor"})
    || geometrySchema.value("major").toInt(-1)
      != cceda::meshing::GeometryMapSchemaMajor
    || geometrySchema.value("minor").toInt(-1)
      != cceda::meshing::GeometryMapSchemaMinor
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
    || geometryMapArtifact.value("path").toString()
      != "geometry/geometry-map.json"
    || output.value("meshBinaryPath").toString()
      != "output/result.meshbin"
    || output.value("qualityPath").toString()
      != "output/quality.json"
    || output.value("geometryMapResultPath").toString()
      != "output/geometry-map-result.json"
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
  const cceda::meshing::GeometryMapReadLimits mapLimits{
    16ULL * 1024ULL * 1024ULL,
    100'000,
    2'000'000,
    100'000,
    100'000,
    4096,
  };
  const auto parsed = cceda::meshing::readGeometryMap(mapFile, mapLimits);
  if (!parsed.succeeded()
    || parsed.map->sourceGeometryRevision
      != static_cast<std::uint64_t>(geometryRevision)
    || parsed.map->mode != geometry.value("mode").toString())
  {
    return fail(jobId, "MESH_INPUT_INVALID", "loading-geometry",
      parsed.succeeded()
        ? "Geometry map revision does not match request.json"
        : QString("Geometry map is invalid: %1").arg(parsed.detail));
  }
  const cceda::meshing::GeometryMap parsedGeometryMap = *parsed.map;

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

  const cceda::domain::MeshGenerationSettings effectiveSettings{
    settings.value("minimumSizeMm").toDouble(),
    settings.value("maximumSizeMm").toDouble(),
    *curvatureElements,
    settings.value("optimizeTetrahedra").toBool(),
    *maximumThreads,
    *algorithm,
  };
  const cceda::domain::MeshingResourceLimits effectiveResourceLimits{
    *maximumElapsedMilliseconds,
    *maximumWorkingSetBytes,
  };
  if (!cceda::domain::isValidMeshGenerationSettings(effectiveSettings)
    || !cceda::domain::isValidMeshingResourceLimits(effectiveResourceLimits))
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
  std::vector<const cceda::meshing::GeometryMapRegion*> orderedRegions;
  orderedRegions.reserve(parsedGeometryMap.regions.size());
  for (const auto& region : parsedGeometryMap.regions)
  {
    orderedRegions.push_back(&region);
  }
  std::sort(orderedRegions.begin(), orderedRegions.end(),
    [](const cceda::meshing::GeometryMapRegion* left,
       const cceda::meshing::GeometryMapRegion* right) {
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
      gmsh::logger::start();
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
      drainGmshLogger(diagnosticLog);
      gmsh::logger::stop();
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

  applyMeshGenerationOptions(effectiveSettings);

  cceda::domain::MeshModel neutralMesh;
  neutralMesh.meshRevision = 0;
  neutralMesh.sourceGeometryRevision =
    static_cast<cceda::domain::GeometryRevision>(geometryRevision);
  neutralMesh.creationTimeUtc = utcTimestamp().toStdString();
  neutralMesh.backendId = "gmsh";
  neutralMesh.backendVersion = backendVersion.toStdString();
  neutralMesh.conformity = parsedGeometryMap.mode == "conformal-multi-region"
    ? cceda::domain::MeshConformity::Conformal
    : cceda::domain::MeshConformity::NonConformal;

  std::unordered_map<std::string, cceda::domain::MeshGeometryIdIndex> internCache;
  const auto internCached = [&](const std::string& id) -> cceda::domain::MeshGeometryIdIndex {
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
    [&](int sTag, cceda::domain::MeshGeometryIdIndex fallback) -> cceda::domain::MeshGeometryIdIndex {
      if (surfaceTagToFaceId.empty())
      {
        return fallback;
      }
      const auto found = surfaceTagToFaceId.find(sTag);
      return found != surfaceTagToFaceId.end()
        ? internCached(found->second)
        : cceda::domain::NoMeshGeometryId;
    };

  std::uint64_t totalTriangles = 0;
  std::uint64_t totalTetrahedra = 0;
  cceda::domain::MeshNodeId nextNodeId = 1;
  cceda::domain::MeshElementId nextElementId = 1;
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
      std::vector<std::pair<int, cceda::domain::MeshGeometryIdIndex>> surfaceGeomPairs;
      surfaceGeomPairs.reserve(mapped.surfaceTags.size());
      for (const int sTag : mapped.surfaceTags)
      {
        const auto faceIdx = surfaceGeomIndexForTag(sTag, solidGeomIndex);
        if (faceIdx == cceda::domain::NoMeshGeometryId)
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
      const cceda::domain::MeshNodeId nextNodeBefore = nextNodeId;
      const cceda::domain::MeshElementId nextElementBefore = nextElementId;

      const auto solidRun = guard.runMonitored(
        "generating-volume", percent, [&](QString& workError) -> bool {
          gmsh::logger::start();
          gmsh::model::mesh::clear();
          gmsh::model::setVisibility(allModelEntities, 0, /*recursive=*/true);

          gmsh::vectorpair solidVolumes;
          solidVolumes.reserve(mapped.volumeTags.size());
          for (const int vTag : mapped.volumeTags)
          {
            solidVolumes.emplace_back(3, vTag);
          }
          gmsh::model::setVisibility(solidVolumes, 1, /*recursive=*/true);

          gmsh::model::mesh::generate(3);

          GmshNodeCoordinateLookup nodeLookup;
          if (!nodeLookup.populate(workError))
          {
            drainGmshLogger(diagnosticLog);
            gmsh::logger::stop();
            return false;
          }

          std::unordered_map<std::size_t, cceda::domain::MeshNodeId> localNodeMap;
          for (const auto& [sTag, faceGeomIndex] : surfaceGeomPairs)
          {
            if (!appendEntityElements(
                  2, sTag, GmshElementTypeTriangle3, mapped.region->regionId,
                  faceGeomIndex, solidGeomIndex, nodeLookup, localNodeMap,
                  nextNodeId, nextElementId, neutralMesh, solidTriangles, workError))
            {
              drainGmshLogger(diagnosticLog);
              gmsh::logger::stop();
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
              drainGmshLogger(diagnosticLog);
              gmsh::logger::stop();
              return false;
            }
          }

          drainGmshLogger(diagnosticLog);
          gmsh::logger::stop();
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
        try
        {
          gmsh::model::mesh::clear();
        }
        catch (...)
        {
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
        gmsh::logger::start();
        gmsh::model::mesh::generate(3);

        GmshNodeCoordinateLookup nodeLookup;
        if (!nodeLookup.populate(workError))
        {
          drainGmshLogger(diagnosticLog);
          gmsh::logger::stop();
          return false;
        }

        std::unordered_map<std::size_t, cceda::domain::MeshNodeId> sharedNodeMap;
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
            if (faceGeomIndex == cceda::domain::NoMeshGeometryId)
            {
              workError = QString("Gmsh surface tag %1 has no mapped source Face GeometryId")
                .arg(sTag);
              drainGmshLogger(diagnosticLog);
              gmsh::logger::stop();
              return false;
            }
            if (!appendEntityElements(
                  2, sTag, GmshElementTypeTriangle3, mapped.region->regionId,
                  faceGeomIndex, cceda::domain::NoMeshGeometryId, nodeLookup,
                  sharedNodeMap, nextNodeId, nextElementId, neutralMesh,
                  regionTriangles, workError))
            {
              drainGmshLogger(diagnosticLog);
              gmsh::logger::stop();
              return false;
            }
          }
          for (const int vTag : mapped.volumeTags)
          {
            if (!appendEntityElements(
                  3, vTag, GmshElementTypeTetrahedron4, mapped.region->regionId,
                  solidGeomIndex, cceda::domain::NoMeshGeometryId, nodeLookup,
                  sharedNodeMap, nextNodeId, nextElementId, neutralMesh,
                  regionTetrahedra, workError))
            {
              drainGmshLogger(diagnosticLog);
              gmsh::logger::stop();
              return false;
            }
          }
          if (regionTetrahedra == 0)
          {
            workError = QString("Conformal region %1 (%2) produced no tetrahedra")
              .arg(static_cast<qulonglong>(mapped.region->regionId))
              .arg(mapped.region->solidGeometryId);
            drainGmshLogger(diagnosticLog);
            gmsh::logger::stop();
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

        drainGmshLogger(diagnosticLog);
        gmsh::logger::stop();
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
  const cceda::mesh_quality::MeshQualityEvaluationResult evaluated =
    cceda::mesh_quality::evaluateMeshQuality(
      neutralMesh,
      cceda::domain::MeshValidationMode::WorkerArtifact);
  if (!evaluated.succeeded() || !evaluated.report->validForCommit())
  {
    removePublishedArtifacts();
    return fail(jobId, "MESH_QUALITY_INVALID", "evaluating-quality",
      evaluated.succeeded()
        ? "Neutral mesh contains commit-blocking quality issues"
        : "Neutral mesh quality evaluation rejected the mesh structure");
  }
  const cceda::meshing::MeshQualityJsonWriteResult qualityJson =
    cceda::meshing::writeMeshQualityJson(*evaluated.report, jobId);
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
  const cceda::meshing::MeshBinaryWriteResult encoded =
    cceda::meshing::writeMeshBinary(
      neutralMesh,
      cceda::domain::MeshValidationMode::WorkerArtifact);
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
  sendMessage("result", jobId, successPayload);
  return 0;
}
