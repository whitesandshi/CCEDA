#include "domain/MeshTaskHistory.h"
#include "persistence/MeshSettingsJson.h"
#include "persistence/MeshTaskHistoryJson.h"

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{
int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

cceda::domain::MeshJobSummary makeSuccessSummary()
{
  cceda::persistence::StoredMeshSettings settings;
  settings.mode = cceda::domain::MeshGenerationMode::ConformalMultiRegion;
  settings.generation.maximumSizeMm = 1.5;

  cceda::domain::MeshJobSummary s;
  s.jobId = "mesh-11111111-2222-3333-4444-555555555555";
  s.kind = cceda::domain::MeshJobKind::Generate;
  s.startedAtUtc = "2026-11-27T10:00:00.000Z";
  s.finishedAtUtc = "2026-11-27T10:00:02.500Z";
  s.sourceGeometryRevision = 1;
  s.resultingMeshRevision = 2;
  s.outcome = cceda::domain::MeshJobOutcome::Succeeded;
  s.settingsDigest = cceda::persistence::computeMeshSettingsDigest(settings);
  s.attemptCount = 1;
  s.nodeCount = 426;
  s.triangleCount = 740;
  s.tetrahedronCount = 1423;
  s.elapsedMilliseconds = 2500;
  s.peakWorkingSetBytes = 32ULL * 1024ULL * 1024ULL;
  return s;
}

cceda::domain::MeshJobSummary makeFailureSummary()
{
  cceda::domain::MeshJobSummary s;
  s.jobId = "opt-aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee";
  s.kind = cceda::domain::MeshJobKind::Optimize;
  s.startedAtUtc = "2026-11-27T10:01:00.000Z";
  s.finishedAtUtc = "2026-11-27T10:01:01.100Z";
  s.sourceGeometryRevision = 1;
  s.resultingMeshRevision = 2;
  s.outcome = cceda::domain::MeshJobOutcome::RolledBack;
  s.attemptCount = 1;
  s.elapsedMilliseconds = 1100;
  s.peakWorkingSetBytes = 24ULL * 1024ULL * 1024ULL;
  s.errorCode = "MESH_OPTIMIZATION_ROLLED_BACK";
  return s;
}
}

int main()
{
  using namespace cceda::domain;
  using namespace cceda::persistence;

  // Empty history roundtrip
  {
    MeshTaskHistory empty;
    const auto written = writeMeshTaskHistoryJson(empty);
    expect(written.succeeded(), "empty task history encodes cleanly");
    const auto read = readMeshTaskHistoryJson(written.bytes);
    expect(read.succeeded() && read.history->entries.empty(),
      "empty task history round-trips");
  }

  // Full multi-entry roundtrip + determinism
  {
    MeshTaskHistory history;
    appendMeshJobSummary(history, makeSuccessSummary());
    appendMeshJobSummary(history, makeFailureSummary());
    expect(history.entries.size() == 2, "valid summaries append to history");
    expect(history.entries.front().settingsDigest.size() == 64,
      "settings digest is a 64-character lowercase SHA-256 hex string");

    const auto written = writeMeshTaskHistoryJson(history);
    expect(written.succeeded(), "populated task history encodes cleanly");
    const auto read = readMeshTaskHistoryJson(written.bytes);
    expect(read.succeeded() && read.history->entries.size() == 2,
      "populated task history decodes cleanly");
    if (read.succeeded())
    {
      const auto& first = read.history->entries.at(0);
      const auto& second = read.history->entries.at(1);
      expect(first.jobId == "mesh-11111111-2222-3333-4444-555555555555"
          && first.kind == MeshJobKind::Generate
          && first.outcome == MeshJobOutcome::Succeeded
          && first.resultingMeshRevision == 2
          && first.tetrahedronCount == 1423
          && first.peakWorkingSetBytes == 32ULL * 1024ULL * 1024ULL,
        "first entry fields round-trip exactly");
      expect(second.kind == MeshJobKind::Optimize
          && second.outcome == MeshJobOutcome::RolledBack
          && second.errorCode == "MESH_OPTIMIZATION_ROLLED_BACK"
          && second.settingsDigest.empty(),
        "second entry fields round-trip exactly");
      const auto rewritten = writeMeshTaskHistoryJson(*read.history);
      expect(rewritten.succeeded() && rewritten.bytes == written.bytes,
        "re-encoding produces deterministic byte-identical JSON");
    }
  }

  // Rejection cases
  {
    MeshJobSummary badSuccess = makeSuccessSummary();
    badSuccess.resultingMeshRevision = 0;
    expect(!isValidMeshJobSummary(badSuccess),
      "succeeded summary without resulting mesh revision is rejected");

    MeshJobSummary badDigest = makeSuccessSummary();
    badDigest.settingsDigest = "NOT_A_VALID_SHA256";
    expect(!isValidMeshJobSummary(badDigest),
      "invalid settings digest is rejected");

    MeshTaskHistory badHistory;
    badHistory.entries.push_back(badSuccess);
    expect(!writeMeshTaskHistoryJson(badHistory).succeeded(),
      "writer rejects invalid task history");

    const QByteArray bomBytes = QByteArray("\xEF\xBB\xBF")
      + writeMeshTaskHistoryJson(MeshTaskHistory{}).bytes;
    expect(readMeshTaskHistoryJson(bomBytes).error == MeshTaskHistoryJsonError::InvalidJson,
      "BOM-prefixed JSON is rejected");

    const QByteArray oversized(MaximumMeshTaskHistoryJsonBytes + 1, ' ');
    expect(readMeshTaskHistoryJson(oversized).error == MeshTaskHistoryJsonError::InputTooLarge,
      "oversized input is rejected before parsing");

    const QByteArray wrongSchema =
      R"({"schema":{"name":"cceda.mesh-task-history","major":1,"minor":0},"entries":[]})";
    expect(readMeshTaskHistoryJson(wrongSchema).error == MeshTaskHistoryJsonError::UnsupportedSchema,
      "unsupported major schema version is rejected");

    const QByteArray duplicateKey =
      R"({"schema":{"name":"cceda.mesh-task-history","major":0,"minor":1},"entries":[],"entries":[]})";
    expect(readMeshTaskHistoryJson(duplicateKey).error == MeshTaskHistoryJsonError::InvalidStructure,
      "duplicate JSON keys are rejected");

    const QByteArray unknownKey =
      R"({"schema":{"name":"cceda.mesh-task-history","major":0,"minor":1},"entries":[],"extra":1})";
    expect(readMeshTaskHistoryJson(unknownKey).error == MeshTaskHistoryJsonError::InvalidStructure,
      "unknown root members are rejected");
  }

  // Bounded entry cap
  {
    MeshTaskHistory capped;
    for (std::size_t i = 0; i < MaximumMeshTaskHistoryEntries + 5; ++i)
    {
      auto item = makeSuccessSummary();
      item.jobId = "mesh-item-" + std::to_string(i);
      appendMeshJobSummary(capped, std::move(item));
    }
    expect(capped.entries.size() == MaximumMeshTaskHistoryEntries
        && capped.entries.front().jobId == "mesh-item-5"
        && capped.entries.back().jobId == "mesh-item-504",
      "appendMeshJobSummary enforces the bounded history cap by dropping oldest entries");
  }

  if (failures == 0)
  {
    std::cout << "All mesh task history JSON tests passed.\n";
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
