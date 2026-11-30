#pragma once

#include "persistence/ProjectPackage.h"
#include "persistence/ProjectZipArchive.h"

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

class QIODevice;

namespace cceda::persistence::detail
{
inline constexpr auto ProjectPath = "project.json";
inline constexpr auto HistoryPath = "geometry/healing-history.json";
inline constexpr auto ReportPath = "geometry/report.json";
inline constexpr auto SnapshotsPrefix = "geometry/snapshots/";
inline constexpr auto SettingsPath = "mesh/settings.json";
inline constexpr auto ConstraintsPath = "mesh/constraints.json";
inline constexpr auto NamedGroupsPath = "mesh/named-groups.json";
inline constexpr auto SourcePath = "source/original.step";
inline constexpr auto XcafPath = "geometry/model.xbf";
inline constexpr auto MeshPath = "mesh/current.meshbin";
inline constexpr auto QualityPath = "mesh/quality.json";
inline constexpr auto QualityColoringPath = "mesh/quality-coloring.json";
inline constexpr auto TaskHistoryPath = "mesh/task-history.json";
inline constexpr auto PackageFeature = "project-snapshot-0.1";
inline constexpr auto EmptyHealingHistory =
  R"({"operations":[],"schema":"cceda.healing-history/0.1"})";
inline constexpr qint64 MaximumSourceBytes = 2LL * 1024 * 1024 * 1024;
inline constexpr qint64 MaximumXcafBytes = 1024LL * 1024 * 1024;
inline constexpr qint64 MaximumProjectJsonBytes = 8 * 1024 * 1024;
inline constexpr std::uint64_t MaximumRevision = (1ULL << 53) - 1;

struct BytesResult
{
  qint64 size = 0;
  QString sha256;
};

// Codecs and metadata helpers (ProjectPackageCodecs.cpp)
[[nodiscard]] std::filesystem::path nativePath(const QString& path);
[[nodiscard]] QString utcNow();
[[nodiscard]] bool validSourceName(const QString& name);
[[nodiscard]] ProjectZipOptions zipOptions();
[[nodiscard]] const ProjectManifestEntry* entryFor(
  const ProjectManifest& manifest, const QString& path);
[[nodiscard]] std::optional<std::uint64_t> jsonRevision(const QJsonValue& value);
[[nodiscard]] bool validSourceUnit(const QString& name, double scale);
[[nodiscard]] bool validOperationId(const QString& id);

[[nodiscard]] QJsonObject projectJson(
  const ProjectManifest& manifest,
  domain::GeometryRevision revision,
  domain::MeshRevision lastMeshRevision,
  bool hasMesh,
  const domain::GeometryDocument* document);
[[nodiscard]] bool loadSourceUnits(
  const QJsonValue& value, domain::GeometryDocument& document);
[[nodiscard]] std::optional<QByteArray> encodeHealingHistoryJson(
  const domain::HealingHistory& history);
[[nodiscard]] bool decodeHealingHistoryJson(
  const QByteArray& bytes, domain::HealingHistory& out);
[[nodiscard]] std::optional<QByteArray> encodeValidationReportJson(
  const domain::GeometryValidationReport& report);
[[nodiscard]] std::optional<domain::GeometryValidationReport> decodeValidationReportJson(
  const QByteArray& bytes, domain::GeometryRevision expectedRevision);

// Archive streaming, mapping validation, and recovery (ProjectPackageResources.cpp)
[[nodiscard]] std::optional<BytesResult> streamResource(
  QIODevice& input, qint64 expected, qint64 maximum, QIODevice* output = nullptr);
[[nodiscard]] bool validMapping(
  const domain::MeshModel& mesh, const domain::GeometryDocument& document);
[[nodiscard]] bool copyEntry(
  const ProjectZipReader& archive, const QString& name, qint64 maxBytes,
  const QString& destination);
[[nodiscard]] std::optional<QByteArray> loadBytes(
  const ProjectZipReader& archive, const QString& name, qint64 maxBytes);
[[nodiscard]] std::shared_ptr<const domain::MeshModel> loadMesh(
  const ProjectZipReader& archive);
[[nodiscard]] std::shared_ptr<const application::AcceptedMeshQuality> loadQuality(
  const ProjectZipReader& archive, const domain::MeshModel& mesh);
void recoverUndoSnapshots(
  const ProjectZipReader& archive,
  domain::HealingHistory& decodedHistory,
  OpenedProject& project);
}
