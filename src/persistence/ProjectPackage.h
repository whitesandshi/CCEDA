#pragma once

#include "application/AcceptedMeshQuality.h"
#include "domain/GeometryHealing.h"
#include "domain/GeometryValidation.h"
#include "domain/MeshConstraint.h"
#include "domain/MeshNamedGroup.h"
#include "domain/MeshTaskHistory.h"
#include "domain/ProjectState.h"
#include "geometry/IGeometryHealingService.h"
#include "geometry/IProjectGeometryStorage.h"
#include "mesh_quality/MeshQualityColoring.h"
#include "persistence/MeshSettingsJson.h"

#include <QStringList>

class QTemporaryDir;
namespace cceda::geometry { class IGeometryService; }

namespace cceda::persistence
{
struct ProjectIdentity
{
  QString id;
  QString createdAt;
};

[[nodiscard]] ProjectIdentity newProjectIdentity();

// The workspace owns the exact source bytes used for STEP import, or copied
// from a verified package. The external source path is never needed again.
struct ProjectSource
{
  std::shared_ptr<QTemporaryDir> workspace;
  QString name;
  QString sha256;
  [[nodiscard]] QString path() const;
};

struct ProjectImportResult
{
  domain::GeometryImportResult geometry;
  ProjectSource source;
  std::optional<double> sourceStagingMs;
};

[[nodiscard]] ProjectImportResult importProjectStep(const QString& path,
  geometry::IGeometryService& geometry);

class ProjectSaveSnapshot
{
public:
  [[nodiscard]] static std::optional<ProjectSaveSnapshot> capture(
    const domain::ProjectState& state, const ProjectIdentity& identity,
    const ProjectSource& source, const StoredMeshSettings& settings,
    domain::HealingHistory healingHistory = {},
    std::vector<geometry::HealingUndoSnapshot> healingSnapshots = {},
    std::optional<domain::GeometryValidationReport> validationReport = std::nullopt,
    domain::MeshTaskHistory taskHistory = {},
    mesh_quality::MeshQualityColoringSelection qualityColoring = {},
    std::vector<domain::MeshConstraint> localConstraints = {},
    std::vector<domain::MeshNamedGroup> namedGroups = {});

private:
  friend QString saveProjectPackage(const QString&, const ProjectSaveSnapshot&,
    const geometry::IProjectGeometryStorage&, const QString&);
  ProjectIdentity identity_;
  ProjectSource source_;
  StoredMeshSettings settings_;
  domain::GeometryRevision geometryRevision_ = 0;
  domain::MeshRevision lastMeshRevision_ = 0;
  std::shared_ptr<const domain::MeshModel> mesh_;
  domain::HealingHistory healingHistory_;
  std::vector<geometry::HealingUndoSnapshot> healingSnapshots_;
  std::optional<domain::GeometryValidationReport> validationReport_;
  domain::MeshTaskHistory taskHistory_;
  mesh_quality::MeshQualityColoringSelection qualityColoring_;
  std::vector<domain::MeshConstraint> localConstraints_;
  std::vector<domain::MeshNamedGroup> namedGroups_;
};

struct OpenedProject
{
  ProjectIdentity identity;
  ProjectSource source;
  StoredMeshSettings settings;
  domain::MeshRevision lastMeshRevision = 0;
  std::shared_ptr<geometry::PreparedProjectGeometry> geometry;
  std::shared_ptr<const domain::MeshModel> mesh;
  std::shared_ptr<const application::AcceptedMeshQuality> quality;
  domain::HealingHistory healingHistory;
  std::vector<geometry::HealingUndoSnapshot> healingSnapshots;
  std::optional<domain::GeometryValidationReport> validationReport;
  domain::MeshTaskHistory taskHistory;
  mesh_quality::MeshQualityColoringSelection qualityColoring;
  std::vector<domain::MeshConstraint> localConstraints;
  std::vector<domain::MeshNamedGroup> namedGroups;
  QStringList missingOptionalLogs;
  QStringList damagedUndoSnapshots;
};

struct ProjectOpenResult
{
  std::optional<OpenedProject> project;
  QString error;
};

// An empty error string indicates success. These package operations are
// blocking and run on one worker while the owner serializes project mutations.
[[nodiscard]] QString saveProjectPackage(const QString& path, const ProjectSaveSnapshot& snapshot,
  const geometry::IProjectGeometryStorage& geometry, const QString& createdBy);
[[nodiscard]] ProjectOpenResult openProjectPackage(const QString& path,
  const geometry::IProjectGeometryStorage& geometry);

}
