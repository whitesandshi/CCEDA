#include "meshing/GmshWorkerInternal.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <thread>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <psapi.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

namespace cceda::meshing::worker
{
namespace
{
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
} // namespace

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

std::optional<domain::MeshGenerationAlgorithm> meshAlgorithm(
  const QJsonValue& value)
{
  if (!value.isString())
  {
    return std::nullopt;
  }
  const QString id = value.toString();
  if (id == "delaunay")
  {
    return domain::MeshGenerationAlgorithm::Delaunay;
  }
  if (id == "hxt")
  {
    return domain::MeshGenerationAlgorithm::Hxt;
  }
  return std::nullopt;
}

QString meshAlgorithmId(domain::MeshGenerationAlgorithm algorithm)
{
  return algorithm == domain::MeshGenerationAlgorithm::Hxt
    ? QStringLiteral("hxt")
    : QStringLiteral("delaunay");
}

std::vector<std::string> sourceGeometryIds(const GeometryMapRegion& region)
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
  const QStringList& failedGeometryIds,
  const QStringList& succeededGeometryIds)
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

JobTelemetry::JobTelemetry()
{
  elapsed_.start();
}

QJsonObject JobTelemetry::progress()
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

QJsonObject JobTelemetry::statistics() const
{
  return {
    {"elapsedMilliseconds", elapsed_.elapsed()},
    {"peakWorkingSetBytes", static_cast<qint64>(peakWorkingSetBytes_)},
  };
}

std::uint64_t JobTelemetry::elapsedMilliseconds() const noexcept
{
  return static_cast<std::uint64_t>(elapsed_.elapsed());
}

std::uint64_t JobTelemetry::workingSetBytes() const noexcept
{
  return currentWorkingSetBytes_;
}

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

std::optional<QJsonObject> readJsonFile(
  const QString& path, QString& error, qint64 maximumBytes)
{
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
  {
    error = QString("Cannot open %1: %2").arg(path, file.errorString());
    return std::nullopt;
  }
  if (file.size() > maximumBytes)
  {
    error = QString("JSON file exceeds %1 bytes").arg(maximumBytes);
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

ControlReadResult ControlChannel::readBlocking()
{
  return read(true);
}

ControlReadResult ControlChannel::poll()
{
  return read(false);
}

ControlReadResult ControlChannel::read(bool blocking)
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

ControlChannel::NativeReadStatus ControlChannel::readNative(bool blocking, QString& error)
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

WorkerRuntimeGuard::WorkerRuntimeGuard(
  QString jobId,
  ControlChannel& controlChannel,
  JobTelemetry& telemetry,
  domain::MeshingResourceLimits limits,
  std::function<void()> cleanup)
  : jobId_(std::move(jobId))
  , controlChannel_(controlChannel)
  , telemetry_(telemetry)
  , limits_(limits)
  , cleanup_(std::move(cleanup))
{
}

std::optional<int> WorkerRuntimeGuard::checkCancellation(const QString& stage)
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

std::optional<int> WorkerRuntimeGuard::checkResourceLimits(const QString& stage)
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

WorkerRuntimeGuard::MonitoredResult WorkerRuntimeGuard::runMonitored(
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
}
