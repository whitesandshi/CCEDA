#pragma once

#include "domain/Revisions.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cceda::domain
{
inline constexpr std::size_t MaximumMeshTaskHistoryEntries = 500;
inline constexpr std::size_t MaximumMeshJobIdentifierLength = 128;
inline constexpr std::size_t MaximumMeshJobTimestampLength = 64;
inline constexpr std::size_t MaximumMeshJobErrorCodeLength = 128;
inline constexpr std::uint32_t MaximumRecordedMeshJobAttempts = 100;

enum class MeshJobKind : std::uint8_t
{
  Generate = 1,
  Optimize = 2,
};

enum class MeshJobOutcome : std::uint8_t
{
  Succeeded = 1,
  RolledBack = 2,
  Cancelled = 3,
  Failed = 4,
  WorkerLost = 5,
};

[[nodiscard]] constexpr bool isValidMeshJobKind(MeshJobKind kind) noexcept
{
  return kind == MeshJobKind::Generate || kind == MeshJobKind::Optimize;
}

[[nodiscard]] constexpr bool isValidMeshJobOutcome(MeshJobOutcome outcome) noexcept
{
  return outcome == MeshJobOutcome::Succeeded
    || outcome == MeshJobOutcome::RolledBack
    || outcome == MeshJobOutcome::Cancelled
    || outcome == MeshJobOutcome::Failed
    || outcome == MeshJobOutcome::WorkerLost;
}

// Lightweight job summary persisted in mesh/task-history.json.
// Never stores mesh node/element arrays or raw solver logs.
struct MeshJobSummary
{
  std::string jobId;
  MeshJobKind kind = MeshJobKind::Generate;
  std::string startedAtUtc;
  std::string finishedAtUtc;
  GeometryRevision sourceGeometryRevision = 0;
  MeshRevision resultingMeshRevision = 0;
  MeshJobOutcome outcome = MeshJobOutcome::Failed;
  std::string settingsDigest;
  std::uint32_t attemptCount = 1;
  std::uint64_t nodeCount = 0;
  std::uint64_t triangleCount = 0;
  std::uint64_t tetrahedronCount = 0;
  std::uint64_t elapsedMilliseconds = 0;
  std::uint64_t peakWorkingSetBytes = 0;
  std::string errorCode;
};

struct MeshTaskHistory
{
  std::vector<MeshJobSummary> entries;
};

[[nodiscard]] inline bool isSafeAsciiToken(
  std::string_view value,
  std::size_t maxLength) noexcept
{
  if (value.empty() || value.size() > maxLength)
  {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](unsigned char ch) {
    return ch >= 0x21 && ch <= 0x7E;
  });
}

[[nodiscard]] inline bool isLowercaseSha256Hex(std::string_view value) noexcept
{
  if (value.size() != 64)
  {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
  });
}

[[nodiscard]] inline bool isValidMeshJobSummary(
  const MeshJobSummary& summary) noexcept
{
  if (!isSafeAsciiToken(summary.jobId, MaximumMeshJobIdentifierLength)
    || !isValidMeshJobKind(summary.kind)
    || !isValidMeshJobOutcome(summary.outcome)
    || !isSafeAsciiToken(summary.startedAtUtc, MaximumMeshJobTimestampLength)
    || !isSafeAsciiToken(summary.finishedAtUtc, MaximumMeshJobTimestampLength)
    || summary.sourceGeometryRevision == 0
    || summary.attemptCount > MaximumRecordedMeshJobAttempts)
  {
    return false;
  }
  if (!summary.settingsDigest.empty()
    && !isLowercaseSha256Hex(summary.settingsDigest))
  {
    return false;
  }
  if (!summary.errorCode.empty()
    && !isSafeAsciiToken(summary.errorCode, MaximumMeshJobErrorCodeLength))
  {
    return false;
  }
  if (summary.outcome == MeshJobOutcome::Succeeded)
  {
    if (summary.resultingMeshRevision == 0 || !summary.errorCode.empty())
    {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool isValidMeshTaskHistory(
  const MeshTaskHistory& history) noexcept
{
  if (history.entries.size() > MaximumMeshTaskHistoryEntries)
  {
    return false;
  }
  return std::all_of(history.entries.begin(), history.entries.end(),
    [](const MeshJobSummary& summary) {
      return isValidMeshJobSummary(summary);
    });
}

inline void appendMeshJobSummary(
  MeshTaskHistory& history,
  MeshJobSummary summary)
{
  if (!isValidMeshJobSummary(summary))
  {
    return;
  }
  history.entries.push_back(std::move(summary));
  if (history.entries.size() > MaximumMeshTaskHistoryEntries)
  {
    const auto overflow = history.entries.size() - MaximumMeshTaskHistoryEntries;
    history.entries.erase(
      history.entries.begin(),
      history.entries.begin() + static_cast<std::ptrdiff_t>(overflow));
  }
}
}
