#pragma once

#include "domain/MeshConstraint.h"
#include "domain/MeshGenerationSettings.h"
#include "domain/MeshModel.h"
#include "domain/MeshOptimizationSettings.h"
#include "domain/MeshingResourceLimits.h"
#include "meshing/GeometryMap.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QString>
#include <QStringList>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cceda::meshing::worker
{
inline constexpr int ProtocolMajor = 0;
inline constexpr int ProtocolMinor = 1;
inline constexpr qint64 MaximumJsonBytes = 64 * 1024;
inline constexpr qint64 MaximumRequestJsonBytes = 512 * 1024;
inline constexpr std::uint64_t MaximumNeutralNodes = 10'000'000;
inline constexpr std::uint64_t MaximumNeutralElements = 40'000'000;
inline constexpr std::size_t MaximumDiagnosticLogBytes = 2 * 1024 * 1024;
inline constexpr int GmshAlgo3DDelaunay = 1;
inline constexpr int GmshAlgo3DHxt = 10;
inline constexpr int GmshElementTypeTriangle3 = 2;
inline constexpr int GmshElementTypeTetrahedron4 = 4;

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
  [[nodiscard]] ControlReadResult readBlocking();
  [[nodiscard]] ControlReadResult poll();

private:
  enum class NativeReadStatus
  {
    None,
    Data,
    Closed,
    Error,
  };

  [[nodiscard]] ControlReadResult read(bool blocking);
  [[nodiscard]] NativeReadStatus readNative(bool blocking, QString& error);

  QByteArray buffer_;
};

class JobTelemetry
{
public:
  JobTelemetry();

  [[nodiscard]] QJsonObject progress();
  [[nodiscard]] QJsonObject statistics() const;
  [[nodiscard]] std::uint64_t elapsedMilliseconds() const noexcept;
  [[nodiscard]] std::uint64_t workingSetBytes() const noexcept;

private:
  QElapsedTimer elapsed_;
  std::uint64_t currentWorkingSetBytes_ = 0;
  std::uint64_t peakWorkingSetBytes_ = 0;
};

struct CancellationRequest
{
  QString reason;
  QString deadlineUtc;
};

class WorkerRuntimeGuard
{
public:
  struct MonitoredResult
  {
    bool succeeded = false;
    QString error;
    std::optional<int> terminalExitCode;
  };

  WorkerRuntimeGuard(
    QString jobId,
    ControlChannel& controlChannel,
    JobTelemetry& telemetry,
    domain::MeshingResourceLimits limits,
    std::function<void()> cleanup);

  [[nodiscard]] std::optional<int> checkCancellation(const QString& stage);
  [[nodiscard]] std::optional<int> checkResourceLimits(const QString& stage);
  [[nodiscard]] MonitoredResult runMonitored(
    const QString& stage,
    int percent,
    std::function<bool(QString&)> work);

private:
  QString jobId_;
  ControlChannel& controlChannel_;
  JobTelemetry& telemetry_;
  domain::MeshingResourceLimits limits_;
  std::function<void()> cleanup_;
};

// Protocol, telemetry, and workspace I/O helpers (GmshWorkerProtocol.cpp)
[[nodiscard]] std::optional<std::uint32_t> boundedUnsignedInteger(
  const QJsonValue& value,
  std::uint32_t maximum);
[[nodiscard]] std::optional<std::uint64_t> boundedUnsignedInteger64(
  const QJsonValue& value,
  std::uint64_t maximum);
[[nodiscard]] std::optional<domain::MeshGenerationAlgorithm> meshAlgorithm(
  const QJsonValue& value);
[[nodiscard]] QString meshAlgorithmId(domain::MeshGenerationAlgorithm algorithm);
[[nodiscard]] std::vector<std::string> sourceGeometryIds(
  const GeometryMapRegion& region);
[[nodiscard]] QString utcTimestamp();
void sendMessage(const QString& type, const QString& jobId, const QJsonObject& payload);
[[nodiscard]] int fail(
  const QString& jobId,
  const QString& code,
  const QString& stage,
  const QString& detail,
  const QStringList& failedGeometryIds = {},
  const QStringList& succeededGeometryIds = {});
void sendProgress(
  const QString& jobId,
  const QString& stage,
  int percent,
  JobTelemetry& telemetry);
[[nodiscard]] std::optional<QJsonObject> readJsonFile(
  const QString& path,
  QString& error,
  qint64 maximumBytes = MaximumRequestJsonBytes);
[[nodiscard]] QString sha256(const QString& path, QString& error);
[[nodiscard]] std::optional<QString> workspacePath(
  const QString& workspace,
  const QString& relativePath,
  QString& error);
[[nodiscard]] bool writeJsonAtomically(
  const QString& path,
  const QJsonObject& object,
  QString& error);
[[nodiscard]] bool writeByteArrayAtomically(
  const QString& path,
  const QByteArray& bytes,
  QString& error);
[[nodiscard]] bool writeBinaryAtomically(
  const QString& path,
  const std::vector<std::uint8_t>& bytes,
  QString& error);
void writeDiagnosticLog(
  const QString& logPath,
  const std::vector<std::string>& lines);
[[nodiscard]] bool hasOnlyKeys(
  const QJsonObject& object,
  const QSet<QString>& allowed);
[[nodiscard]] std::optional<CancellationRequest> parseCancellation(
  const QJsonObject& message,
  const QString& jobId,
  QString& error);

// Shared Gmsh SDK session and mesh extraction helpers (GmshWorkerOptimizationJob.cpp)
class GmshSdkSession
{
public:
  GmshSdkSession();
  ~GmshSdkSession();

  GmshSdkSession(const GmshSdkSession&) = delete;
  GmshSdkSession& operator=(const GmshSdkSession&) = delete;

private:
  bool initialized_ = false;
};

struct GmshNodeCoordinateLookup
{
  std::vector<double> coords;
  std::vector<std::size_t> denseIndex;
  std::unordered_map<std::size_t, std::size_t> sparseIndex;
  bool useDense = false;

  [[nodiscard]] bool populate(QString& error);
  [[nodiscard]] std::optional<std::array<double, 3>> find(
    std::size_t gmshNodeTag) const noexcept;
};

void drainGmshLogger(std::vector<std::string>& sink);

class GmshLoggerScope
{
public:
  explicit GmshLoggerScope(std::vector<std::string>& sink);
  ~GmshLoggerScope();

  GmshLoggerScope(const GmshLoggerScope&) = delete;
  GmshLoggerScope& operator=(const GmshLoggerScope&) = delete;

  void finish(QString* outFirstError = nullptr);

private:
  std::vector<std::string>& sink_;
  bool active_ = false;
};
[[nodiscard]] bool collectBoundarySurfaces(
  const std::vector<int>& volumeTags,
  std::vector<int>& outSurfaceTags,
  QString& error);
[[nodiscard]] bool appendEntityElements(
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
  QString& error);
void applyMeshGenerationOptions(const domain::MeshGenerationSettings& settings);

struct MappedRegionInfo
{
  const GeometryMapRegion* region = nullptr;
  std::vector<int> volumeTags;
  std::vector<int> surfaceTags;
};

struct ResolvedLocalSizeConstraint
{
  domain::MeshConstraint constraint;
  std::vector<int> volumeTags;
  std::vector<int> surfaceTags;
};

// Local sizing field helpers (GmshWorkerSizeFields.cpp)
[[nodiscard]] bool resolveLocalSizeConstraints(
  const std::vector<domain::MeshConstraint>& constraints,
  const std::vector<MappedRegionInfo>& regions,
  const std::unordered_map<int, std::string>& surfaceTagToFaceId,
  std::vector<ResolvedLocalSizeConstraint>& outResolved,
  QString& error);

[[nodiscard]] bool applyLocalSizeFields(
  const std::vector<ResolvedLocalSizeConstraint>& resolvedConstraints,
  const domain::MeshGenerationSettings& settings,
  double modelDiagonalMm,
  const std::unordered_set<int>* visibleVolumeFilter,
  const std::unordered_set<int>* visibleSurfaceFilter,
  QString& error);

// Worker job entrypoints
[[nodiscard]] int runOptimizationJob(
  const QString& jobId,
  const QString& workspace,
  const QJsonObject& requestObject,
  const QString& backendVersion,
  ControlChannel& controlChannel,
  JobTelemetry& telemetry);
[[nodiscard]] int runGenerationJob(
  const QString& jobId,
  const QString& workspace,
  const QJsonObject& requestObject,
  const QString& backendVersion,
  ControlChannel& controlChannel,
  JobTelemetry& telemetry);
}
