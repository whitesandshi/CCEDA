#include "application/MeshingJobController.h"
#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryService.h"
#include "geometry/OccGeometrySnapshotService.h"
#include "meshing/MeshBinaryCodec.h"
#include "meshing/MeshQualityJson.h"
#include "mesh_quality/MeshQuality.h"

#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <STEPControl_Writer.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Pnt.hxx>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>

#include <unordered_map>
#include <unordered_set>
namespace
{
using cceda::application::ExperimentalMeshingJobResult;
using cceda::application::MeshOptimizationJobResult;
using cceda::application::MeshOptimizationJobSubmission;
using cceda::application::MeshingJobController;
using cceda::application::MeshingJobCancellation;
using cceda::application::MeshingJobFailure;
using cceda::application::MeshingJobFailureKind;
using cceda::application::MeshingJobProgress;
using cceda::application::MeshingJobSubmission;
using cceda::application::MeshingRuntimeConfiguration;

struct SnapshotInput
{
  QString brep;
  QString map;
  QString brepSha256;
  QString mapSha256;
};
cceda::domain::MeshModel makeExistingWorkerMesh(
  cceda::domain::GeometryRevision sourceRevision)
{
  using namespace cceda::domain;

  MeshModel mesh;
  mesh.sourceGeometryRevision = sourceRevision;
  mesh.creationTimeUtc = "2026-07-26T00:00:00.000Z";
  mesh.backendId = "existing";
  mesh.backendVersion = "1";
  mesh.conformity = MeshConformity::NonConformal;
  mesh.nodes = {
    {1, 0.0, 0.0, 0.0, mesh.internGeometryId("existing/vertex-1")},
    {2, 1.0, 0.0, 0.0, mesh.internGeometryId("existing/vertex-2")},
    {3, 0.0, 1.0, 0.0, mesh.internGeometryId("existing/vertex-3")},
    {4, 0.0, 0.0, 1.0, NoMeshGeometryId},
  };
  mesh.elements = {
    {101, MeshElementType::Triangle3, mesh.internGeometryId("existing/face-1"),
      {1, 2, 3, 0}, 10},
    {102, MeshElementType::Tetrahedron4, mesh.internGeometryId("existing/solid-1"),
      {1, 2, 3, 4}, 10},
  };
  mesh.regions = {
    {10, {"existing/solid-1"}},
  };
  return mesh;
}


MeshingJobSubmission submissionFor(
  QString jobId,
  const SnapshotInput& snapshot,
  cceda::domain::MeshGenerationSettings settings = {},
  cceda::domain::MeshingResourceLimits resourceLimits = {},
  cceda::domain::MeshingRetryPolicy retryPolicy = {})
{
  return {
    std::move(jobId),
    snapshot.brep,
    snapshot.map,
    snapshot.brepSha256,
    snapshot.mapSha256,
    settings,
    resourceLimits,
    retryPolicy,
  };
}

bool require(bool condition, const char* message)
{
  if (!condition)
  {
    std::cerr << "FAILED: " << message << '\n';
  }
  return condition;
}

bool writeTwoSolidStep(const QString& path)
{
  BRep_Builder builder;
  TopoDS_Compound compound;
  builder.MakeCompound(compound);
  builder.Add(compound, BRepPrimAPI_MakeBox(
    gp_Pnt(0.0, 0.0, 0.0), 1.0, 1.0, 1.0).Solid());
  builder.Add(compound, BRepPrimAPI_MakeBox(
    gp_Pnt(3.0, 0.0, 0.0), 1.0, 1.0, 1.0).Solid());
  STEPControl_Writer writer;
  const QByteArray nativePath = QFile::encodeName(path);
  return writer.Transfer(compound, STEPControl_AsIs) == IFSelect_RetDone
    && writer.Write(nativePath.constData()) == IFSelect_RetDone;
}

SnapshotInput snapshotInput(
  const cceda::geometry::GeometrySnapshot& snapshot)
{
  return {
    QString::fromStdWString(snapshot.geometryPath.wstring()),
    QString::fromStdWString(snapshot.geometryMapPath.wstring()),
    QString::fromStdString(snapshot.geometrySha256),
    QString::fromStdString(snapshot.geometryMapSha256),
  };
}

bool waitUntil(const std::function<bool()>& predicate, int timeoutMs = 30000)
{
  QElapsedTimer timer;
  timer.start();
  while (!predicate() && timer.elapsed() < timeoutMs)
  {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    QThread::msleep(5);
  }
  QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  return predicate();
}

MeshingRuntimeConfiguration configuration(
  const QString& worker,
  const QString& backend,
  const QString& jobsRoot,
  const QString& nativeWorker = {})
{
  return {
    worker,
    backend,
    jobsRoot,
    "controller-tests",
    32ULL * 1024ULL * 1024ULL,
    nativeWorker,
  };
}

bool successfulJobCommitsQualityValidMesh(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  std::optional<ExperimentalMeshingJobResult> result;
  std::optional<MeshingJobFailure> failure;
  bool lateCancellationRejected = false;
  std::uint64_t lastElapsedMilliseconds = 0;
  std::uint64_t maximumWorkingSetBytes = 0;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult& value) { result = value; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress& progress) {
      lastElapsedMilliseconds = progress.elapsedMilliseconds;
      maximumWorkingSetBytes = std::max(
        maximumWorkingSetBytes, progress.workingSetBytes);
      if (progress.stage == "completed")
      {
        lateCancellationRejected =
          controller.cancel("too late", 1'000).has_value();
      }
    });

  const cceda::domain::MeshGenerationSettings submittedSettings{
    0.0, 0.0, 18, true, 2};
  const auto rejection = controller.submit(
    submissionFor("success-job", snapshot, submittedSettings));
  if (!require(!rejection.has_value(), "valid job should be accepted")
    || !require(waitUntil([&] { return result.has_value() || failure.has_value(); }),
      "accepted job should reach a terminal state")
    || !require(!failure.has_value(), "valid job should not fail")
    || !require(result.has_value(), "valid job should produce a result"))
  {
    if (failure)
    {
      std::cerr << failure->code.toStdString() << ": "
                << failure->detail.toStdString() << '\n';
    }
    return false;
  }

  return require(result->jobId == "success-job", "result should retain the job ID")
    && require(result->sourceGeometryRevision == project.geometryRevision(),
      "result should retain the captured geometry revision")
    && require(result->committedMeshRevision == project.meshRevision(),
      "result should expose the committed mesh revision")
    && require(result->effectiveSettings.curvatureElementsPerCircle == 18
        && result->effectiveSettings.optimizeTetrahedra
        && result->effectiveSettings.maximumThreads == 2,
      "result should expose the validated effective meshing settings")
    && require(result->effectiveResourceLimits.maximumElapsedMilliseconds == 0
        && result->effectiveResourceLimits.maximumWorkingSetBytes == 0,
      "result should expose the disabled default resource limits")
    && require(result->elapsedMilliseconds >= lastElapsedMilliseconds
        && result->peakWorkingSetBytes >= maximumWorkingSetBytes
        && result->peakWorkingSetBytes > 0,
      "result should expose validated Worker resource telemetry")
    && require(result->quality != nullptr,
      "result should retain the accepted quality snapshot")
    && require(result->quality->meshRevision == project.meshRevision()
        && result->quality->sourceGeometryRevision == project.geometryRevision(),
      "accepted quality should bind the committed mesh and geometry revisions")
    && require(result->quality->validForCommit
        && result->quality->numericSummaries.size() == 8
        && result->quality->booleanSummary.sampleCount == result->triangleCount,
      "accepted quality should expose the canonical metric summaries")
    && require(result->quality->issueElementDetails.size()
        <= result->quality->issues.size(),
      "accepted quality details should remain bounded by unique issue elements")
    && require(QFileInfo(result->manifestPath).isFile(),
      "verified result manifest should exist")
    && require(result->intermediateMeshPath.isEmpty() && result->meshSha256.isEmpty(),
      "SDK worker result should not emit an intermediate ASCII MSH path or digest")
    && require(QFileInfo(result->neutralMeshPath).isFile(),
      "verified neutral mesh should exist")
    && require(result->meshBinarySha256.size() == 64,
      "result should expose the verified neutral mesh digest")
    && require(QFileInfo(result->geometryMapResultPath).isFile(),
      "verified geometry-map result should exist")
    && require(result->geometryMapResultSha256.size() == 64,
      "result should expose the verified geometry-map digest")
    && require(QFileInfo(result->qualityPath).isFile(),
      "verified quality result should exist")
    && require(result->qualitySha256.size() == 64,
      "result should expose the verified quality digest")
    && require(result->nodeCount > 0 && result->triangleCount > 0
      && result->tetrahedronCount > 0, "result should expose non-zero mesh counts")
    && require(project.currentMesh() != nullptr
        && project.meshState() == cceda::domain::MeshState::Ready,
      "quality-verified mesh should become the current ready mesh")
    && require(project.meshRevision() == 1
        && project.currentMesh()->meshRevision == project.meshRevision(),
      "successful Controller commit should assign mesh revision one")
    && require(project.currentMesh()->sourceGeometryRevision
        == project.geometryRevision(),
      "committed mesh should belong to the current geometry revision")
    && require(project.canExportMesh(),
      "quality-valid committed mesh should be exportable")
    && require(lateCancellationRejected,
      "cancellation after completed progress should be rejected")
    && require(!controller.isRunning(), "controller should return to idle after success");
}

bool multiRegionJobCommitsEverySolid(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(
    worker, backend, jobs.path()));

  std::optional<ExperimentalMeshingJobResult> result;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult& value) { result = value; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(
    submissionFor("multi-region-job", snapshot));
  if (!require(!rejection.has_value(), "multi-region job should be accepted")
    || !require(waitUntil([&] { return result.has_value() || failure.has_value(); }),
      "multi-region job should reach a terminal state")
    || !require(!failure.has_value(), "multi-region job should not fail")
    || !require(result.has_value(), "multi-region job should produce a result")
    || !require(project.currentMesh() != nullptr,
      "multi-region job should commit a current mesh"))
  {
    if (failure)
    {
      std::cerr << failure->code.toStdString() << ": "
                << failure->detail.toStdString() << '\n';
    }
    return false;
  }

  std::unordered_map<cceda::domain::MeshRegionId, std::string> solidByRegion;
  for (const cceda::domain::MeshRegion& region :
      project.currentMesh()->regions)
  {
    if (region.sourceGeometryIds.size() != 1
      || !solidByRegion.emplace(
        region.id, region.sourceGeometryIds.front()).second)
    {
      return false;
    }
  }
  std::unordered_set<std::string> triangleFaceIds;
  for (const cceda::domain::MeshElement& element : project.currentMesh()->elements)
  {
    if (element.type == cceda::domain::MeshElementType::Triangle3)
    {
      triangleFaceIds.emplace(project.currentMesh()->elementGeometryId(element));
    }
  }
  return require(solidByRegion.size() == 2,
      "committed mesh should retain both independent-Solid regions")
    && require(triangleFaceIds.size() >= 12,
      "committed multi-Solid mesh should retain distinct source Face associations on Triangle3")
    && require(std::all_of(
        project.currentMesh()->elements.begin(),
        project.currentMesh()->elements.end(),
        [&](const cceda::domain::MeshElement& element) {
          const auto expected = solidByRegion.find(element.regionId);
          if (expected == solidByRegion.end())
          {
            return false;
          }
          const std::string_view geomId = project.currentMesh()->elementGeometryId(element);
          if (element.type == cceda::domain::MeshElementType::Triangle3)
          {
            return !geomId.empty() && geomId != expected->second;
          }
          return geomId == expected->second;
        }),
      "every committed element should retain its Face (Triangle3) or Solid (Tetrahedron4) association");
}

bool resourceLimitedJobPreservesExistingMesh(
  const QString& worker,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  if (!require(project.commitMesh(
      makeExistingWorkerMesh(project.geometryRevision())),
    "resource-limit fixture should seed a current mesh"))
  {
    return false;
  }
  const auto previousMeshRevision = project.meshRevision();
  const auto previousFirstElementId = project.currentMesh()->elements.front().id;
  MeshingJobController controller(project, configuration(
    QCoreApplication::applicationFilePath(), QString{}, jobs.path()));

  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(submissionFor(
    "resource-limit-job", snapshot, {}, {250, 0}, {true, 2}));
  return require(!rejection.has_value(), "resource-limited job should be accepted")
    && require(waitUntil([&] { return succeeded || failure.has_value(); }, 5'000),
      "resource-limited job should reach a terminal state")
    && require(!succeeded, "resource-limited job must not publish success")
    && require(failure.has_value(), "resource-limited job should publish failure")
    && require(failure->kind == MeshingJobFailureKind::WorkerFailure,
      "resource-limited job should remain a Worker failure at controller boundary")
    && require(failure->code == "MESH_RESOURCE_LIMIT",
      "resource-limited job should use the stable error code")
    && require(failure->attemptCount == 1,
      "resource-limit failure must not consume an automatic retry")
    && require(!QFileInfo::exists(QDir(jobs.path()).filePath(
      "resource-limit-job.attempt-2")),
      "resource-limit failure must not create a retry workspace")
    && require(project.meshState() == cceda::domain::MeshState::Ready,
      "resource failure should preserve the ready mesh state")
    && require(project.meshRevision() == previousMeshRevision,
      "resource failure should preserve the mesh revision")
    && require(project.currentMesh() != nullptr
        && project.currentMesh()->elements.front().id == previousFirstElementId,
      "resource failure should preserve the current mesh")
    && require(!QFileInfo(QDir(jobs.path()).filePath(
      "resource-limit-job/output/result.json")).exists(),
      "resource failure retained a result manifest")
    && require(!QFileInfo(QDir(jobs.path()).filePath(
      "resource-limit-job/output/result.meshbin")).exists(),
      "resource failure retained a neutral mesh")
    && require(!controller.isRunning(),
      "controller should be idle after resource failure");
}

bool retryPolicyIsBoundedAndUsesFreshWorkspace(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(
    QCoreApplication::applicationFilePath(), QString{}, jobs.path()));

  qputenv("CCEDA_TEST_RETRY_WORKER", worker.toUtf8());
  std::optional<ExperimentalMeshingJobResult> result;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult& value) { result = value; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(submissionFor(
    "retry-job", snapshot, {}, {}, {true, 2}));
  const bool finished = waitUntil(
    [&] { return result.has_value() || failure.has_value(); }, 60'000);
  qunsetenv("CCEDA_TEST_RETRY_WORKER");
  if (!require(!rejection.has_value(), "bounded retry job should be accepted")
    || !require(finished, "bounded retry job should reach a terminal state")
    || !require(!failure.has_value(), "approved fallback should recover the job")
    || !require(result.has_value(), "fallback success should publish a result"))
  {
    if (failure)
    {
      std::cerr << failure->code.toStdString() << ": "
                << failure->detail.toStdString() << '\n';
    }
    return false;
  }

  return require(result->attemptCount == 2,
      "fallback success should report exactly two attempts")
    && require(result->effectiveSettings.algorithm
        == cceda::domain::MeshGenerationAlgorithm::Hxt,
      "attempt two should use the approved alternate algorithm")
    && require(result->workspace.endsWith("retry-job.attempt-2"),
      "fallback must publish from a fresh attempt workspace")
    && require(QFileInfo::exists(QDir(jobs.path()).filePath(
      "retry-job/logs/gmsh.log")),
      "failed attempt diagnostics should remain traceable")
    && require(QFileInfo::exists(QDir(jobs.path()).filePath(
      "retry-job.attempt-2/output/result.json")),
      "successful fallback output should remain traceable")
    && require(project.meshState() == cceda::domain::MeshState::Ready,
      "only the verified fallback mesh should become current");
}

bool automaticRetryIsDisabledByDefault(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(
    QCoreApplication::applicationFilePath(), QString{}, jobs.path()));

  qputenv("CCEDA_TEST_RETRY_WORKER", worker.toUtf8());
  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(submissionFor(
    "retry-disabled-job", snapshot));
  const bool finished = waitUntil(
    [&] { return succeeded || failure.has_value(); }, 30'000);
  qunsetenv("CCEDA_TEST_RETRY_WORKER");
  return require(!rejection.has_value(),
      "default retry-policy job should be accepted")
    && require(finished, "default retry-policy job should terminate")
    && require(!succeeded, "disabled automatic retry must not recover")
    && require(failure.has_value()
        && failure->code == "MESH_VOLUME_GENERATION_FAILED",
      "disabled automatic retry should expose the first generation failure")
    && require(failure->attemptCount == 1,
      "disabled automatic retry should report one attempt")
    && require(!QFileInfo::exists(QDir(jobs.path()).filePath(
      "retry-disabled-job.attempt-2")),
      "disabled automatic retry must not create a fallback workspace");
}

bool concurrentSubmissionIsRejected(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  bool terminal = false;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { terminal = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure&) { terminal = true; });

  const auto first = controller.submit(submissionFor("first-job", snapshot));
  const auto second = controller.submit(submissionFor("second-job", snapshot));
  return require(!first.has_value(), "first job should be accepted")
    && require(second.has_value(), "second active job should be rejected")
    && require(second->kind == MeshingJobFailureKind::AlreadyRunning,
      "concurrent rejection should have a stable kind")
    && require(waitUntil([&] { return terminal; }),
      "first job should still complete after concurrent rejection");
}

bool geometryChangeMakesInFlightResultStale(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  const auto submittedRevision = project.geometryRevision();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  std::optional<MeshingJobFailure> failure;
  bool succeeded = false;
  bool revisionChanged = false;
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress&) {
      if (!revisionChanged)
      {
        revisionChanged = true;
        project.commitGeometryChange();
      }
    });
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(submissionFor("stale-job", snapshot));
  return require(!rejection.has_value(), "stale test job should be accepted")
    && require(waitUntil([&] { return succeeded || failure.has_value(); }),
      "stale test job should reach a terminal state")
    && require(revisionChanged, "test should change revision while the job is active")
    && require(!succeeded, "stale result must never be published as success")
    && require(failure.has_value(), "stale result should publish a failure")
    && require(failure->kind == MeshingJobFailureKind::StaleGeometry,
      "stale result should have a stable failure kind")
    && require(failure->sourceGeometryRevision == submittedRevision,
      "stale failure should identify the submitted revision")
    && require(!controller.isRunning(), "controller should return to idle after stale result");
}

bool modifiedWorkerOutputIsRejected(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  bool tampered = false;
  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress& progress) {
      if (!tampered && progress.stage == "completed")
      {
        QFile geometryMapResult(QDir(jobs.path()).filePath(
          "tamper-job/output/geometry-map-result.json"));
        if (geometryMapResult.open(QIODevice::Append))
        {
          tampered = geometryMapResult.write("\n ") > 0;
        }
      }
    });
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(submissionFor("tamper-job", snapshot));
  return require(!rejection.has_value(), "tamper test job should be accepted")
    && require(waitUntil([&] { return succeeded || failure.has_value(); }),
      "tamper test job should reach a terminal state")
    && require(tampered, "test should modify the published Worker geometry map")
    && require(!succeeded, "modified Worker output must not be published")
    && require(failure.has_value(), "modified output should publish a failure")
    && require(failure->kind == MeshingJobFailureKind::OutputValidationFailed,
      "modified output should fail main-side artifact validation")
    && require(failure->code == "MESH_OUTPUT_CORRUPT",
      "modified output should use the protocol error code");
}

bool modifiedNeutralMeshIsRejected(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  bool tampered = false;
  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress& progress) {
      if (!tampered && progress.stage == "completed")
      {
        QFile neutralMesh(QDir(jobs.path()).filePath(
          "meshbin-tamper-job/output/result.meshbin"));
        if (neutralMesh.open(QIODevice::Append))
        {
          tampered = neutralMesh.write("x") == 1;
        }
      }
    });
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(
    submissionFor("meshbin-tamper-job", snapshot));
  return require(!rejection.has_value(), "meshbin tamper job should be accepted")
    && require(waitUntil([&] { return succeeded || failure.has_value(); }),
      "meshbin tamper job should reach a terminal state")
    && require(tampered, "test should modify the published neutral mesh")
    && require(!succeeded, "modified neutral mesh must not be published")
    && require(failure.has_value(), "modified neutral mesh should publish a failure")
    && require(failure->kind == MeshingJobFailureKind::OutputValidationFailed,
      "modified neutral mesh should fail main-side artifact validation")
    && require(failure->code == "MESH_OUTPUT_CORRUPT",
      "modified neutral mesh should use the protocol error code");
}

bool modifiedQualityIsRejected(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  if (!require(project.commitMesh(
      makeExistingWorkerMesh(project.geometryRevision())),
    "quality tamper fixture should seed a current mesh"))
  {
    return false;
  }
  const auto previousMeshRevision = project.meshRevision();
  const auto previousFirstElementId = project.currentMesh()->elements.front().id;
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  bool tampered = false;
  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress& progress) {
      if (!tampered && progress.stage == "completed")
      {
        QFile quality(QDir(jobs.path()).filePath(
          "quality-tamper-job/output/quality.json"));
        if (quality.open(QIODevice::Append))
        {
          tampered = quality.write("\n ") > 0;
        }
      }
    });
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(
    submissionFor("quality-tamper-job", snapshot));
  return require(!rejection.has_value(), "quality tamper job should be accepted")
    && require(waitUntil([&] { return succeeded || failure.has_value(); }),
      "quality tamper job should reach a terminal state")
    && require(tampered, "test should modify the published quality artifact")
    && require(!succeeded, "modified quality output must not be published")
    && require(failure.has_value(), "modified quality output should publish a failure")
    && require(failure->kind == MeshingJobFailureKind::OutputValidationFailed,
      "modified quality output should fail main-side artifact validation")
    && require(failure->code == "MESH_OUTPUT_CORRUPT",
      "modified quality output should use the protocol error code")
    && require(project.meshState() == cceda::domain::MeshState::Ready,
      "rejected quality output should preserve the ready mesh state")
    && require(project.meshRevision() == previousMeshRevision,
      "rejected quality output should preserve the mesh revision")
    && require(project.currentMesh() != nullptr
        && project.currentMesh()->elements.front().id == previousFirstElementId,
      "rejected quality output should preserve the current mesh");
}

bool modifiedSealedInputMapIsRejected(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  bool tampered = false;
  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress& progress) {
      if (!tampered && progress.stage == "completed")
      {
        QFile inputMap(QDir(jobs.path()).filePath(
          "input-map-tamper-job/geometry/geometry-map.json"));
        if (inputMap.open(QIODevice::Append))
        {
          tampered = inputMap.write("\n ") > 0;
        }
      }
    });
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(
    submissionFor("input-map-tamper-job", snapshot));
  return require(!rejection.has_value(), "input-map tamper job should be accepted")
    && require(waitUntil([&] { return succeeded || failure.has_value(); }),
      "input-map tamper job should reach a terminal state")
    && require(tampered, "test should modify the sealed input geometry map")
    && require(!succeeded, "modified input geometry map must not be trusted")
    && require(failure.has_value(), "modified input map should publish a failure")
    && require(failure->kind == MeshingJobFailureKind::OutputValidationFailed,
      "modified input map should fail artifact validation")
    && require(failure->code == "MESH_OUTPUT_CORRUPT",
      "modified input map should use the protocol error code");
}

bool cancelledJobDoesNotPublishOrMutateProject(
  const QString& worker,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  const auto revision = project.geometryRevision();
  MeshingJobController controller(
    project,
    configuration(QCoreApplication::applicationFilePath(), QString{}, jobs.path()));

  bool cancelAccepted = false;
  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  std::optional<MeshingJobCancellation> cancelling;
  std::optional<MeshingJobCancellation> cancelled;
  QObject::connect(&controller, &MeshingJobController::progressChanged,
    &controller, [&](const MeshingJobProgress& progress) {
      if (!cancelAccepted && progress.stage == "generating-volume")
      {
        cancelAccepted = !controller.cancel("user requested", 2'000).has_value();
      }
    });
  QObject::connect(&controller, &MeshingJobController::cancelling,
    &controller, [&](const MeshingJobCancellation& value) { cancelling = value; });
  QObject::connect(&controller, &MeshingJobController::cancelled,
    &controller, [&](const MeshingJobCancellation& value) { cancelled = value; });
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const auto rejection = controller.submit(submissionFor("cancel-job", snapshot));
  return require(!rejection.has_value(), "cancel test job should be accepted")
    && require(waitUntil([&] {
      return succeeded || failure.has_value() || cancelled.has_value();
    }), "cancel test job should reach a terminal state")
    && require(cancelAccepted, "active controller cancellation should be accepted")
    && require(cancelling.has_value(), "controller should publish Cancelling")
    && require(cancelled.has_value(), "controller should publish Cancelled")
    && require(!cancelled->forced, "responsive Worker cancellation should be cooperative")
    && require(cancelled->reason == "user requested",
      "controller cancellation reason should round-trip")
    && require(cancelled->sourceGeometryRevision == revision,
      "controller cancellation should retain the submitted revision")
    && require(!succeeded, "cancelled controller job must not publish success")
    && require(!failure.has_value(), "cancelled controller job must not publish failure")
    && require(project.currentMesh() == nullptr,
      "cancelled job must not create a current mesh")
    && require(!QFileInfo(QDir(jobs.path()).filePath(
      "cancel-job/output/quality.json")).exists(),
      "cancelled controller job retained quality output")
    && require(project.geometryRevision() == revision,
      "cancelled job must not change geometry")
    && require(!QFileInfo(QDir(jobs.path()).filePath(
      "cancel-job/output/gmsh-intermediate.msh")).exists(),
      "cancelled controller job retained formal mesh output")
    && require(!controller.isRunning(), "controller should be idle after cancellation")
    && require(!controller.isCancelling(),
      "controller should leave Cancelling after its terminal state");
}

bool preparationCanBeCancelledBeforeWorkerLaunch(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  bool succeeded = false;
  std::optional<MeshingJobFailure> failure;
  std::optional<MeshingJobCancellation> cancelled;
  QObject::connect(&controller, &MeshingJobController::experimentalSucceeded,
    &controller, [&](const ExperimentalMeshingJobResult&) { succeeded = true; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });
  QObject::connect(&controller, &MeshingJobController::cancelled,
    &controller, [&](const MeshingJobCancellation& value) { cancelled = value; });

  const auto rejection = controller.submit(submissionFor("prepare-cancel", snapshot));
  const auto cancelRejection = controller.cancel("cancel before launch", 1'000);
  return require(!rejection.has_value(), "preparation-cancel job should be accepted")
    && require(!cancelRejection.has_value(),
      "cancellation during preparation should be accepted")
    && require(waitUntil([&] {
      return succeeded || failure.has_value() || cancelled.has_value();
    }), "preparation cancellation should reach a terminal state")
    && require(cancelled.has_value(), "preparation cancellation should publish Cancelled")
    && require(cancelled->stage == "initializing",
      "preparation cancellation should report the initializing stage")
    && require(!succeeded, "preparation cancellation must not publish success")
    && require(!failure.has_value(), "preparation cancellation must not publish failure")
    && require(!QFileInfo(QDir(jobs.path()).filePath(
      "prepare-cancel/output/gmsh-intermediate.msh")).exists(),
      "preparation cancellation should not launch the Worker")
    && require(!controller.isRunning(),
      "controller should be idle after preparation cancellation");
}

bool invalidSubmissionIsRejectedBeforeWorkStarts(
  const QString& worker,
  const QString& backend,
  const SnapshotInput& snapshot)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(project, configuration(worker, backend, jobs.path()));

  const auto idleCancellation = controller.cancel("nothing active", 1'000);
  const auto rejection = controller.submit(submissionFor("../escape", snapshot));
  auto invalidRetryPolicy = submissionFor("invalid-retry-policy", snapshot);
  invalidRetryPolicy.retryPolicy.maximumAttempts = 3;
  const auto retryPolicyRejection = controller.submit(invalidRetryPolicy);
  return require(idleCancellation.has_value(),
      "idle controller cancellation should be rejected")
    && require(idleCancellation->kind == MeshingJobFailureKind::InvalidRequest,
      "idle cancellation should have invalid-request kind")
    && require(rejection.has_value(), "unsafe job ID should be rejected")
    && require(rejection->kind == MeshingJobFailureKind::InvalidRequest,
      "unsafe job ID should have invalid-request kind")
    && require(retryPolicyRejection.has_value()
        && retryPolicyRejection->kind == MeshingJobFailureKind::InvalidRequest,
      "an out-of-range retry attempt count should be rejected")
    && require(!controller.isRunning(), "rejected job should not start work")
    && require(!QFileInfo(QDir(jobs.path()).filePath("../escape")).exists(),
      "rejected job should not create a workspace outside the jobs root");
}

cceda::domain::MeshModel makeOptimizableTetrahedralMesh(
  cceda::domain::GeometryRevision sourceRevision,
  double interiorZ)
{
  using namespace cceda::domain;

  MeshModel mesh;
  mesh.sourceGeometryRevision = sourceRevision;
  mesh.creationTimeUtc = "2026-11-27T00:00:00.000Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15.2";
  mesh.conformity = MeshConformity::NonConformal;
  const auto solid1 = mesh.internGeometryId("solid-1");
  const auto face1 = mesh.internGeometryId("solid-1/face-1");
  const auto face2 = mesh.internGeometryId("solid-1/face-2");
  const auto face3 = mesh.internGeometryId("solid-1/face-3");
  const auto face4 = mesh.internGeometryId("solid-1/face-4");
  mesh.nodes = {
    {1, 0.0, 0.0, 0.0, solid1},
    {2, 1.0, 0.0, 0.0, solid1},
    {3, 0.0, 1.0, 0.0, solid1},
    {4, 0.0, 0.0, 1.0, solid1},
    {5, 0.1, 0.1, interiorZ, solid1},
  };
  mesh.elements = {
    {1, MeshElementType::Triangle3, face1, {1, 3, 2, 0}, 1},
    {2, MeshElementType::Triangle3, face2, {1, 2, 4, 0}, 1},
    {3, MeshElementType::Triangle3, face3, {2, 3, 4, 0}, 1},
    {4, MeshElementType::Triangle3, face4, {3, 1, 4, 0}, 1},
    {5, MeshElementType::Tetrahedron4, solid1, {1, 2, 3, 5}, 1},
    {6, MeshElementType::Tetrahedron4, solid1, {1, 2, 5, 4}, 1},
    {7, MeshElementType::Tetrahedron4, solid1, {2, 3, 5, 4}, 1},
    {8, MeshElementType::Tetrahedron4, solid1, {3, 1, 5, 4}, 1},
  };
  mesh.regions = {{1, {"solid-1"}}};
  return mesh;
}

bool optimizationCommitsImprovedMesh(
  const QString& worker,
  const QString& backend)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  if (!require(project.commitMesh(
      makeOptimizableTetrahedralMesh(project.geometryRevision(), 0.01)),
    "optimization fixture should seed a mesh with a skewed interior vertex"))
  {
    return false;
  }
  const auto initialMeshRevision = project.meshRevision();
  MeshingJobController controller(
    project, configuration(worker, backend, jobs.path()));

  std::optional<MeshOptimizationJobResult> result;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::optimizationCompleted,
    &controller, [&](const MeshOptimizationJobResult& value) { result = value; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const MeshOptimizationJobSubmission submission{
    "optimize-success-job",
    {
      initialMeshRevision,
      project.geometryRevision(),
      cceda::domain::MeshOptimizationMode::Standard,
      0,
    },
    {},
  };
  const auto rejection = controller.optimize(submission);
  if (!require(!rejection.has_value(),
      "valid optimization request should be accepted")
    || !require(waitUntil([&] { return result.has_value() || failure.has_value(); }),
      "optimization job should reach a terminal state")
    || !require(!failure.has_value(), "valid optimization job should not fail")
    || !require(result.has_value(),
      "valid optimization job should emit optimizationCompleted"))
  {
    if (failure)
    {
      std::cerr << failure->code.toStdString() << ": "
                << failure->detail.toStdString() << '\n';
    }
    return false;
  }

  const auto* beforeJacobian = cceda::domain::findOptimizationNumericSummary(
    result->optimization.originalQuality,
    cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian);
  const auto* afterJacobian = cceda::domain::findOptimizationNumericSummary(
    result->optimization.optimizedQuality,
    cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian);

  return require(!result->optimization.rolledBack,
      "improved mesh optimization should commit without rollback")
    && require(result->optimization.resultingMeshRevision == initialMeshRevision + 1,
      "committed optimization should advance mesh revision")
    && require(project.meshState() == cceda::domain::MeshState::Ready,
      "committed optimization should keep mesh state Ready")
    && require(project.meshRevision() == initialMeshRevision + 1,
      "ProjectState should reflect the new mesh revision")
    && require(result->quality != nullptr
        && result->quality->meshRevision == project.meshRevision(),
      "committed optimization should publish accepted quality for the new revision")
    && require(beforeJacobian && afterJacobian
        && beforeJacobian->minimum && afterJacobian->minimum
        && *afterJacobian->minimum > *beforeJacobian->minimum,
      "Gmsh Relocate3D optimization should improve minimum scaled Jacobian")
    && require(cceda::domain::isValidMeshOptimizationResult(result->optimization),
      "published optimization result should pass domain contract validation")
    && require(!controller.isRunning(),
      "controller should return to idle after optimization");
}

bool optimizationRollsBackWhenInvalidOrWorse(
  const QString& worker,
  const char* behavior,
  const QString& jobId)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  if (!require(project.commitMesh(
      makeOptimizableTetrahedralMesh(project.geometryRevision(), 0.2)),
    "rollback fixture should seed a healthy mesh"))
  {
    return false;
  }
  const auto initialMeshRevision = project.meshRevision();
  const auto initialNode5 = project.currentMesh()->nodes.at(4);
  MeshingJobController controller(
    project, configuration(QCoreApplication::applicationFilePath(), QString{}, jobs.path()));

  qputenv("CCEDA_TEST_OPTIMIZE_BEHAVIOR", behavior);
  std::optional<MeshOptimizationJobResult> result;
  std::optional<MeshingJobFailure> failure;
  QObject::connect(&controller, &MeshingJobController::optimizationCompleted,
    &controller, [&](const MeshOptimizationJobResult& value) { result = value; });
  QObject::connect(&controller, &MeshingJobController::failed,
    &controller, [&](const MeshingJobFailure& value) { failure = value; });

  const MeshOptimizationJobSubmission submission{
    jobId,
    {
      initialMeshRevision,
      project.geometryRevision(),
      cceda::domain::MeshOptimizationMode::Standard,
      0,
    },
    {},
  };
  const auto rejection = controller.optimize(submission);
  const bool finished = waitUntil(
    [&] { return result.has_value() || failure.has_value(); });
  qunsetenv("CCEDA_TEST_OPTIMIZE_BEHAVIOR");

  if (!require(!rejection.has_value(), "rollback test optimization should be accepted")
    || !require(finished, "rollback test optimization should finish")
    || !require(!failure.has_value(), "rollback should complete cleanly with rolledBack=true")
    || !require(result.has_value(), "rollback should emit optimizationCompleted"))
  {
    if (failure)
    {
      std::cerr << failure->code.toStdString() << ": "
                << failure->detail.toStdString() << '\n';
    }
    return false;
  }

  return require(result->optimization.rolledBack,
      "invalid or materially worse optimization must roll back")
    && require(!result->optimization.rollbackReason.empty(),
      "rolled back optimization must supply a reason")
    && require(result->optimization.resultingMeshRevision == initialMeshRevision,
      "rolled back optimization must preserve original mesh revision")
    && require(project.meshState() == cceda::domain::MeshState::Ready,
      "rolled back optimization must keep mesh state Ready")
    && require(project.meshRevision() == initialMeshRevision,
      "rolled back optimization must not change ProjectState meshRevision")
    && require(project.currentMesh() != nullptr
        && project.currentMesh()->nodes.at(4).x == initialNode5.x
        && project.currentMesh()->nodes.at(4).y == initialNode5.y
        && project.currentMesh()->nodes.at(4).z == initialNode5.z,
      "rolled back optimization must preserve the original mesh unchanged")
    && require(cceda::domain::isValidMeshOptimizationResult(result->optimization),
      "rolled back optimization result should satisfy domain validation")
    && require(!controller.isRunning(),
      "controller should be idle after rollback");
}

bool optimizationRejectsMissingOrStaleMesh(
  const QString& worker,
  const QString& backend)
{
  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(
    project, configuration(worker, backend, jobs.path()));

  const auto missingRejection = controller.optimize({
    "opt-missing",
    {1, project.geometryRevision(), cceda::domain::MeshOptimizationMode::Standard, 0},
    {},
  });
  if (!require(missingRejection.has_value()
      && missingRejection->kind == MeshingJobFailureKind::InvalidRequest,
    "optimization without a Ready mesh should be rejected"))
  {
    return false;
  }

  if (!require(project.commitMesh(
      makeOptimizableTetrahedralMesh(project.geometryRevision(), 0.2)),
    "stale fixture should commit a mesh"))
  {
    return false;
  }
  const auto oldMeshRevision = project.meshRevision();
  const auto oldGeometryRevision = project.geometryRevision();
  project.commitGeometryChange();
  const auto staleRejection = controller.optimize({
    "opt-stale",
    {oldMeshRevision, oldGeometryRevision,
      cceda::domain::MeshOptimizationMode::Standard, 0},
    {},
  });
  return require(staleRejection.has_value()
      && staleRejection->kind == MeshingJobFailureKind::InvalidRequest,
    "optimization on a stale mesh should be rejected");
}

cceda::domain::MeshModel makeFlippableFlatBipyramidMesh(
  cceda::domain::GeometryRevision geometryRevision)
{
  using namespace cceda::domain;
  MeshModel mesh;
  mesh.meshRevision = 0;
  mesh.sourceGeometryRevision = geometryRevision;
  mesh.creationTimeUtc = "2026-11-30T00:00:00Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15";
  mesh.conformity = MeshConformity::NonConformal;
  const auto solid1 = mesh.internGeometryId("solid-1");
  const auto face1 = mesh.internGeometryId("face-1");
  constexpr double Pi = 3.14159265358979323846;
  const double r = 2.0;
  const double h = 0.25;
  mesh.nodes = {
    {1, r, 0.0, 0.0, face1},
    {2, r * std::cos(2.0 * Pi / 3.0), r * std::sin(2.0 * Pi / 3.0), 0.0, face1},
    {3, r * std::cos(4.0 * Pi / 3.0), r * std::sin(4.0 * Pi / 3.0), 0.0, face1},
    {4, 0.0, 0.0, h, face1},
    {5, 0.0, 0.0, -h, face1},
  };
  mesh.elements = {
    {1, MeshElementType::Triangle3, face1, {1, 2, 4, 0}, 1},
    {2, MeshElementType::Triangle3, face1, {2, 3, 4, 0}, 1},
    {3, MeshElementType::Triangle3, face1, {3, 1, 4, 0}, 1},
    {4, MeshElementType::Triangle3, face1, {2, 1, 5, 0}, 1},
    {5, MeshElementType::Triangle3, face1, {3, 2, 5, 0}, 1},
    {6, MeshElementType::Triangle3, face1, {1, 3, 5, 0}, 1},
    {7, MeshElementType::Tetrahedron4, solid1, {1, 2, 3, 4}, 1},
    {8, MeshElementType::Tetrahedron4, solid1, {2, 1, 3, 5}, 1},
  };
  mesh.regions = {{1, {"solid-1"}}};
  return mesh;
}

bool nativeOptimizationCommitsSmoothedAndFlippedMesh(
  const QString& worker,
  const QString& backend,
  const QString& nativeWorker)
{
  if (!require(!nativeWorker.isEmpty(),
      "native worker path must be configured for native optimization test"))
  {
    return false;
  }

  // Case A: Interior smoothing through isolated cceda_native_worker
  {
    QTemporaryDir jobs;
    cceda::domain::ProjectState project;
    project.commitImportedGeometry();
    if (!require(project.commitMesh(
        makeOptimizableTetrahedralMesh(project.geometryRevision(), 0.01)),
      "native smoothing fixture should seed a skewed mesh"))
    {
      return false;
    }
    const auto initialRev = project.meshRevision();
    MeshingJobController controller(
      project, configuration(worker, backend, jobs.path(), nativeWorker));

    std::optional<MeshOptimizationJobResult> result;
    std::optional<MeshingJobFailure> failure;
    QObject::connect(&controller, &MeshingJobController::optimizationCompleted,
      &controller, [&](const MeshOptimizationJobResult& value) { result = value; });
    QObject::connect(&controller, &MeshingJobController::failed,
      &controller, [&](const MeshingJobFailure& value) { failure = value; });

    const MeshOptimizationJobSubmission submission{
      "native-opt-smooth-job",
      {
        initialRev,
        project.geometryRevision(),
        cceda::domain::MeshOptimizationMode::MultiPass,
        0,
        cceda::domain::MeshOptimizationBackend::Native,
      },
      {},
    };
    const auto rejection = controller.optimize(submission);
    if (!require(!rejection.has_value(), "native smoothing request should be accepted")
      || !require(waitUntil([&] { return result.has_value() || failure.has_value(); }),
        "native smoothing job should finish")
      || !require(!failure.has_value(), "native smoothing job should not fail")
      || !require(result.has_value(), "native smoothing job should emit completion"))
    {
      if (failure)
      {
        std::cerr << failure->code.toStdString() << ": "
                  << failure->detail.toStdString() << '\n';
      }
      return false;
    }

    const auto* beforeJac = cceda::domain::findOptimizationNumericSummary(
      result->optimization.originalQuality,
      cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian);
    const auto* afterJac = cceda::domain::findOptimizationNumericSummary(
      result->optimization.optimizedQuality,
      cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian);
    if (!require(!result->optimization.rolledBack,
          "native smoothing should commit without rollback")
      || !require(project.meshRevision() == initialRev + 1,
          "native smoothing should advance mesh revision")
      || !require(project.currentMesh() != nullptr
          && project.currentMesh()->backendId == "native",
          "committed mesh should record native backend trace")
      || !require(beforeJac && afterJac && beforeJac->minimum && afterJac->minimum
          && *afterJac->minimum > *beforeJac->minimum,
          "native smoothing should improve minimum scaled Jacobian"))
    {
      return false;
    }
  }

  // Case B: 2-3 bistellar flip through isolated cceda_native_worker (2 tets -> 3 tets)
  {
    QTemporaryDir jobs;
    cceda::domain::ProjectState project;
    project.commitImportedGeometry();
    if (!require(project.commitMesh(
        makeFlippableFlatBipyramidMesh(project.geometryRevision())),
      "native flip fixture should seed a flat 2-tet bipyramid"))
    {
      return false;
    }
    const auto initialRev = project.meshRevision();
    MeshingJobController controller(
      project, configuration(worker, backend, jobs.path(), nativeWorker));

    std::optional<MeshOptimizationJobResult> result;
    std::optional<MeshingJobFailure> failure;
    QObject::connect(&controller, &MeshingJobController::optimizationCompleted,
      &controller, [&](const MeshOptimizationJobResult& value) { result = value; });
    QObject::connect(&controller, &MeshingJobController::failed,
      &controller, [&](const MeshingJobFailure& value) { failure = value; });

    const MeshOptimizationJobSubmission submission{
      "native-opt-flip-job",
      {
        initialRev,
        project.geometryRevision(),
        cceda::domain::MeshOptimizationMode::Standard,
        0,
        cceda::domain::MeshOptimizationBackend::Native,
      },
      {},
    };
    const auto rejection = controller.optimize(submission);
    if (!require(!rejection.has_value(), "native flip request should be accepted")
      || !require(waitUntil([&] { return result.has_value() || failure.has_value(); }),
        "native flip job should finish")
      || !require(!failure.has_value(), "native flip job should not fail")
      || !require(result.has_value(), "native flip job should emit completion"))
    {
      if (failure)
      {
        std::cerr << failure->code.toStdString() << ": "
                  << failure->detail.toStdString() << '\n';
      }
      return false;
    }

    const auto* beforeJac = cceda::domain::findOptimizationNumericSummary(
      result->optimization.originalQuality,
      cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian);
    const auto* afterJac = cceda::domain::findOptimizationNumericSummary(
      result->optimization.optimizedQuality,
      cceda::domain::MeshOptimizationMetric::TetrahedronScaledJacobian);
    if (!require(!result->optimization.rolledBack,
          "native 2-3 flip should commit without rollback")
      || !require(result->triangleCount == 6 && result->tetrahedronCount == 3,
          "native 2-3 flip should preserve 6 boundary triangles and produce 3 tetrahedra")
      || !require(beforeJac && afterJac && beforeJac->minimum && afterJac->minimum
          && *afterJac->minimum > *beforeJac->minimum,
          "native 2-3 flip should improve minimum scaled Jacobian")
      || !require(cceda::domain::isValidMeshOptimizationResult(result->optimization),
          "native 2-3 flip result should pass domain contract validation"))
    {
      return false;
    }
  }

  return true;
}
}

int runMockControllerWorker(const QString& workspace)
{
  auto send = [](const QString& type, const QString& jobId, const QJsonObject& payload) {
    static int seq = 0;
    const QJsonObject msg{
      {"type", type},
      {"protocol", QJsonObject{{"major", 0}, {"minor", 1}}},
      {"messageId", QString::number(++seq)},
      {"jobId", jobId},
      {"timestampUtc", "2026-11-28T00:00:00.000Z"},
      {"payload", payload},
    };
    const QByteArray line = QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';
    std::fwrite(line.constData(), 1, static_cast<std::size_t>(line.size()), stdout);
    std::fflush(stdout);
  };
  auto sha256Hex = [](const QByteArray& bytes) {
    return QString::fromLatin1(
      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
  };

  QFile reqFile(QDir(workspace).filePath("request.json"));
  if (!reqFile.open(QIODevice::ReadOnly))
  {
    return 1;
  }
  const QJsonObject request = QJsonDocument::fromJson(reqFile.readAll()).object();
  const QByteArray retryWorker = qgetenv("CCEDA_TEST_RETRY_WORKER");
  if (!retryWorker.isEmpty())
  {
    const QString algorithm = request.value("settings").toObject().value("algorithm").toString();
    if (algorithm != "delaunay")
    {
      QProcess realWorker;
      realWorker.setProcessChannelMode(QProcess::ForwardedChannels);
      realWorker.setInputChannelMode(QProcess::ForwardedInputChannel);
      realWorker.start(QString::fromUtf8(retryWorker), {"--workspace", workspace});
      if (!realWorker.waitForStarted(5'000) || !realWorker.waitForFinished(60'000))
      {
        realWorker.kill();
        realWorker.waitForFinished(5'000);
        return 1;
      }
      return realWorker.exitStatus() == QProcess::NormalExit
        ? realWorker.exitCode() : 1;
    }
    send("hello", "", QJsonObject{
      {"workerVersion", "0.2-mock"},
      {"buildId", "mock-retry-worker"},
      {"backendId", "gmsh"},
      {"backendVersion", "4.15.2"},
      {"capabilities", QJsonObject{
        {"dimensions", QJsonArray{3}},
        {"elementTypes", QJsonArray{"Triangle3", "Tetrahedron4"}},
        {"modes", QJsonArray{"independent-solids", "conformal-multi-region"}},
        {"optimization", true},
        {"quality", true},
      }},
    });
    char lineBuf[8192];
    if (std::fgets(lineBuf, sizeof(lineBuf), stdin) == nullptr)
    {
      return 1;
    }
    const QString jobId =
      QJsonDocument::fromJson(QByteArray(lineBuf)).object().value("jobId").toString();
    QDir().mkpath(QDir(workspace).filePath("logs"));
    QFile logFile(QDir(workspace).filePath("logs/gmsh.log"));
    if (logFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
      logFile.write("simulated Delaunay generation failure\n");
      logFile.close();
    }
    send("error", jobId, QJsonObject{
      {"code", "MESH_VOLUME_GENERATION_FAILED"},
      {"stage", "generating-volume"},
      {"summaryKey", "meshing.worker_failed"},
      {"retryable", true},
      {"detail", "simulated Delaunay generation failure"},
    });
    return 1;
  }

  const QByteArray optBehavior = qgetenv("CCEDA_TEST_OPTIMIZE_BEHAVIOR");
  if (!optBehavior.isEmpty() && request.value("jobKind").toString() == "optimize")
  {
    send("hello", "", QJsonObject{
      {"workerVersion", "0.2-mock"},
      {"buildId", "mock-optimize-worker"},
      {"backendId", "gmsh"},
      {"backendVersion", "4.15.2"},
      {"capabilities", QJsonObject{
        {"dimensions", QJsonArray{3}},
        {"elementTypes", QJsonArray{"Triangle3", "Tetrahedron4"}},
        {"modes", QJsonArray{"independent-solids", "conformal-multi-region"}},
        {"optimization", true},
        {"quality", true},
      }},
    });
    char lineBuf[8192];
    if (std::fgets(lineBuf, sizeof(lineBuf), stdin) == nullptr)
    {
      return 1;
    }
    const QString jobId =
      QJsonDocument::fromJson(QByteArray(lineBuf)).object().value("jobId").toString();

    QFile inMeshFile(QDir(workspace).filePath("mesh/input.meshbin"));
    if (!inMeshFile.open(QIODevice::ReadOnly))
    {
      return 1;
    }
    const QByteArray rawIn = inMeshFile.readAll();
    const std::vector<std::uint8_t> inVec(
      reinterpret_cast<const std::uint8_t*>(rawIn.constData()),
      reinterpret_cast<const std::uint8_t*>(rawIn.constData()) + rawIn.size());
    const auto decoded = cceda::meshing::readMeshBinary(
      inVec, cceda::domain::MeshValidationMode::CommittedMesh);
    if (!decoded.succeeded())
    {
      return 1;
    }
    cceda::domain::MeshModel mesh = *decoded.mesh;
    mesh.meshRevision = 0;
    mesh.backendId = "gmsh";
    mesh.backendVersion = "4.15.2";
    mesh.nodes.at(4).z = (optBehavior == "invert") ? -0.5 : 0.005;

    const auto qualityEval = cceda::mesh_quality::evaluateMeshQuality(
      mesh, cceda::domain::MeshValidationMode::WorkerArtifact);
    const auto qualityJson =
      cceda::meshing::writeMeshQualityJson(*qualityEval.report, jobId);
    const auto meshBin = cceda::meshing::writeMeshBinary(
      mesh, cceda::domain::MeshValidationMode::WorkerArtifact);
    if (!qualityEval.succeeded() || !qualityJson.succeeded() || !meshBin.succeeded())
    {
      return 1;
    }
    const QDir root(workspace);
    QDir().mkpath(root.filePath("output"));
    const QByteArray binBytes(
      reinterpret_cast<const char*>(meshBin.bytes.data()),
      static_cast<qsizetype>(meshBin.bytes.size()));
    QFile binOut(root.filePath("output/result.meshbin"));
    QFile qualOut(root.filePath("output/quality.json"));
    if (!binOut.open(QIODevice::WriteOnly | QIODevice::Truncate)
      || binOut.write(binBytes) != binBytes.size()
      || !qualOut.open(QIODevice::WriteOnly | QIODevice::Truncate)
      || qualOut.write(qualityJson.bytes) != qualityJson.bytes.size())
    {
      return 1;
    }
    binOut.close();
    qualOut.close();

    const QString binSha = sha256Hex(binBytes);
    const QString qualSha = sha256Hex(qualityJson.bytes);
    const QJsonObject stats{{"elapsedMilliseconds", 10}, {"peakWorkingSetBytes", 4096}};
    const QJsonObject manifest{
      {"experimental", true},
      {"jobKind", "optimize"},
      {"format", "gmsh-sdk-neutral-meshbin"},
      {"jobId", jobId},
      {"sourceGeometryRevision", request.value("sourceGeometryRevision")},
      {"targetMeshRevision", request.value("targetMeshRevision")},
      {"backendId", "gmsh"},
      {"backendVersion", "4.15.2"},
      {"meshBinaryPath", "output/result.meshbin"},
      {"meshBinarySha256", binSha},
      {"qualityPath", "output/quality.json"},
      {"qualitySha256", qualSha},
      {"effectiveOptimization", request.value("optimization")},
      {"effectiveResourceLimits", request.value("resourceLimits")},
      {"statistics", stats},
      {"counts", QJsonObject{{"nodes", 5}, {"elements", 8}, {"triangles", 4}, {"tetrahedra", 4}}},
    };
    QFile resOut(root.filePath("output/result.json"));
    const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
    if (!resOut.open(QIODevice::WriteOnly | QIODevice::Truncate)
      || resOut.write(manifestBytes) != manifestBytes.size())
    {
      return 1;
    }
    resOut.close();
    send("progress", jobId, QJsonObject{
      {"stage", "completed"},
      {"percent", 100},
      {"messageKey", "meshing.stage.completed"},
      {"elapsedMilliseconds", 10},
      {"workingSetBytes", 4096},
    });
    send("result", jobId, QJsonObject{
      {"status", "experimental-success"},
      {"sourceGeometryRevision", request.value("sourceGeometryRevision")},
      {"targetMeshRevision", request.value("targetMeshRevision")},
      {"resultPath", "output/result.json"},
      {"nodeCount", 5},
      {"triangleCount", 4},
      {"tetrahedronCount", 4},
      {"meshBinarySha256", binSha},
      {"qualitySha256", qualSha},
      {"effectiveOptimization", request.value("optimization")},
      {"effectiveResourceLimits", request.value("resourceLimits")},
      {"statistics", stats},
    });
    return 0;
  }

  // Slow / cooperative-cancel mock worker for resource-limit-job and cancel-job.
  send("hello", "", QJsonObject{
    {"workerVersion", "0.2-mock"},
    {"buildId", "mock-slow-worker"},
    {"backendId", "gmsh"},
    {"backendVersion", "4.15.2"},
    {"capabilities", QJsonObject{
      {"dimensions", QJsonArray{3}},
      {"elementTypes", QJsonArray{"Triangle3", "Tetrahedron4"}},
      {"modes", QJsonArray{"independent-solids", "conformal-multi-region"}},
      {"optimization", true},
      {"quality", true},
    }},
  });
  char lineBuf[8192];
  if (std::fgets(lineBuf, sizeof(lineBuf), stdin) == nullptr)
  {
    return 1;
  }
  const QString jobId =
    QJsonDocument::fromJson(QByteArray(lineBuf)).object().value("jobId").toString();
  send("progress", jobId, QJsonObject{
    {"stage", "generating-volume"},
    {"percent", 35},
    {"messageKey", "meshing.stage.generating-volume"},
    {"elapsedMilliseconds", 10},
    {"workingSetBytes", 4096},
  });
  if (workspace.contains("cancel-job"))
  {
    if (std::fgets(lineBuf, sizeof(lineBuf), stdin) == nullptr)
    {
      return 1;
    }
    const QJsonObject cancelMsg = QJsonDocument::fromJson(QByteArray(lineBuf)).object();
    const QJsonObject cancelPayload = cancelMsg.value("payload").toObject();
    send("cancelAck", jobId, QJsonObject{
      {"reason", cancelPayload.value("reason").toString()},
      {"deadlineUtc", cancelPayload.value("deadlineUtc").toString()},
    });
    send("cancelled", jobId, QJsonObject{
      {"reason", cancelPayload.value("reason").toString()},
      {"stage", "generating-volume"},
      {"forced", false},
    });
    return 0;
  }
  QThread::msleep(10'000);
  return 1;
}

bool localSizingConstraintsRefineTargetSolidAndFace(
  const QString& worker,
  const QString& backend,
  const cceda::domain::GeometryDocument& multiDocument,
  const SnapshotInput& multiSnapshot,
  const SnapshotInput& conformalSnapshot)
{
  std::vector<std::string> solidIds;
  for (const auto& entity : multiDocument.entities)
  {
    if (entity.kind == cceda::domain::GeometryKind::Solid && entity.meshable)
    {
      solidIds.push_back(entity.id);
    }
  }
  if (!require(solidIds.size() == 2,
      "local sizing fixture must have exactly two meshable Solids"))
  {
    return false;
  }
  std::string faceOnSolid2;
  for (const auto& entity : multiDocument.entities)
  {
    if (entity.kind == cceda::domain::GeometryKind::Face
      && entity.parentId == solidIds[1])
    {
      faceOnSolid2 = entity.id;
      break;
    }
  }
  if (!require(!faceOnSolid2.empty(),
      "local sizing fixture must expose a Face on the second Solid"))
  {
    return false;
  }

  QTemporaryDir jobs;
  cceda::domain::ProjectState project;
  project.commitImportedGeometry();
  MeshingJobController controller(
    project, configuration(worker, backend, jobs.path()));

  auto runJob = [&](const MeshingJobSubmission& sub,
                    std::optional<ExperimentalMeshingJobResult>& outResult,
                    std::optional<MeshingJobFailure>& outFailure) -> bool {
    outResult.reset();
    outFailure.reset();
    const auto c1 = QObject::connect(
      &controller, &MeshingJobController::experimentalSucceeded,
      &controller, [&](const ExperimentalMeshingJobResult& r) { outResult = r; });
    const auto c2 = QObject::connect(
      &controller, &MeshingJobController::failed,
      &controller, [&](const MeshingJobFailure& f) { outFailure = f; });
    const auto rejection = controller.submit(sub);
    if (rejection)
    {
      QObject::disconnect(c1);
      QObject::disconnect(c2);
      outFailure = rejection;
      return true;
    }
    const bool finished = waitUntil([&] {
      return outResult.has_value() || outFailure.has_value();
    }, 30'000);
    QObject::disconnect(c1);
    QObject::disconnect(c2);
    return finished;
  };

  auto countElements = [](const cceda::domain::MeshModel& mesh,
                          const std::string& targetId,
                          cceda::domain::MeshElementType type) -> std::size_t {
    std::size_t count = 0;
    for (const auto& el : mesh.elements)
    {
      if (el.type == type && mesh.elementGeometryId(el) == targetId)
      {
        ++count;
      }
    }
    return count;
  };

  // 1. Baseline coarse mesh on the 1x1x1 mm boxes (maximumSizeMm = 0.5)
  auto baselineSub = submissionFor("local-size-baseline", multiSnapshot);
  baselineSub.settings.maximumSizeMm = 0.5;
  std::optional<ExperimentalMeshingJobResult> baselineResult;
  std::optional<MeshingJobFailure> baselineFailure;
  if (!require(runJob(baselineSub, baselineResult, baselineFailure),
      "baseline coarse mesh should finish")
    || !require(baselineResult.has_value() && !baselineFailure.has_value(),
      "baseline coarse mesh should succeed"))
  {
    return false;
  }
  const auto baselineMesh = project.currentMeshHandle();
  const std::size_t baselineSolid1Tets = countElements(
    *baselineMesh, solidIds[0], cceda::domain::MeshElementType::Tetrahedron4);
  const std::size_t baselineFace2Tris = countElements(
    *baselineMesh, faceOnSolid2, cceda::domain::MeshElementType::Triangle3);

  // 2. Refined Solid 1 (0.2 mm) + Refined Face on Solid 2 (0.15 mm, transition 0.4 mm)
  auto refinedSub = submissionFor("local-size-refined", multiSnapshot);
  refinedSub.settings.maximumSizeMm = 0.5;
  refinedSub.localConstraints = {
    {cceda::domain::MeshConstraintTargetKind::Face, faceOnSolid2, 0.15, 0.4, true},
    {cceda::domain::MeshConstraintTargetKind::Solid, solidIds[0], 0.2, 0.0, true},
  };
  std::optional<ExperimentalMeshingJobResult> refinedResult;
  std::optional<MeshingJobFailure> refinedFailure;
  if (!require(runJob(refinedSub, refinedResult, refinedFailure),
      "locally refined mesh should finish")
    || !require(refinedResult.has_value() && !refinedFailure.has_value(),
      "locally refined mesh should succeed"))
  {
    if (refinedFailure)
    {
      std::cerr << refinedFailure->code.toStdString() << ": "
                << refinedFailure->detail.toStdString() << '\n';
    }
    return false;
  }
  const auto refinedMesh = project.currentMeshHandle();
  const std::size_t refinedSolid1Tets = countElements(
    *refinedMesh, solidIds[0], cceda::domain::MeshElementType::Tetrahedron4);
  const std::size_t refinedFace2Tris = countElements(
    *refinedMesh, faceOnSolid2, cceda::domain::MeshElementType::Triangle3);

  if (!require(refinedSolid1Tets > baselineSolid1Tets,
      "Solid local size constraint should increase tetrahedra in target Solid")
    || !require(refinedFace2Tris > baselineFace2Tris,
      "Face local size constraint with transition should refine target Face triangles")
    || !require(refinedResult->effectiveLocalConstraints
        == cceda::domain::canonicalizeMeshConstraints(refinedSub.localConstraints),
      "result should echo canonical effective local constraints"))
  {
    std::cerr << "Baseline solid1 tets=" << baselineSolid1Tets
              << " refined=" << refinedSolid1Tets
              << "; baseline face2 tris=" << baselineFace2Tris
              << " refined=" << refinedFace2Tris << '\n';
    return false;
  }

  // 3. Conformal multi-region mode with local Solid + Face sizing
  auto conformalSub = submissionFor("local-size-conformal", conformalSnapshot);
  conformalSub.mode = cceda::domain::MeshGenerationMode::ConformalMultiRegion;
  conformalSub.settings.maximumSizeMm = 0.5;
  conformalSub.localConstraints = {
    {cceda::domain::MeshConstraintTargetKind::Solid, solidIds[0], 0.25, 0.3, true},
    {cceda::domain::MeshConstraintTargetKind::Face, faceOnSolid2, 0.2, 0.0, true},
  };
  std::optional<ExperimentalMeshingJobResult> conformalResult;
  std::optional<MeshingJobFailure> conformalFailure;
  if (!require(runJob(conformalSub, conformalResult, conformalFailure),
      "conformal locally refined mesh should finish")
    || !require(conformalResult.has_value() && !conformalFailure.has_value(),
      "conformal locally refined mesh should succeed"))
  {
    if (conformalFailure)
    {
      std::cerr << conformalFailure->code.toStdString() << ": "
                << conformalFailure->detail.toStdString() << '\n';
    }
    return false;
  }
  const auto revisionBeforeBad = project.meshRevision();

  // 4. Unknown target fails closed and preserves existing committed mesh
  auto badTargetSub = submissionFor("local-size-unknown-target", multiSnapshot);
  badTargetSub.localConstraints = {
    {cceda::domain::MeshConstraintTargetKind::Solid, "rev1/nonexistent-solid", 1.0, 0.0, true},
  };
  std::optional<ExperimentalMeshingJobResult> badResult;
  std::optional<MeshingJobFailure> badFailure;
  return require(runJob(badTargetSub, badResult, badFailure),
      "unknown local constraint target job should finish")
    && require(!badResult.has_value() && badFailure.has_value()
        && badFailure->code == "MESH_INPUT_INVALID",
      "unknown local constraint target should fail closed with MESH_INPUT_INVALID")
    && require(project.meshRevision() == revisionBeforeBad
        && project.meshState() == cceda::domain::MeshState::Ready,
      "failed local constraint job must preserve existing committed mesh");
}

int main(int argc, char* argv[])
{
  QCoreApplication application(argc, argv);
  if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == "--workspace")
  {
    return runMockControllerWorker(QString::fromLocal8Bit(argv[2]));
  }
  if (argc != 4 && argc != 5)
  {
    std::cerr << "Usage: MeshingJobControllerTests <worker> <gmsh> <step> [native-worker]\n";
    return EXIT_FAILURE;
  }

  const QString worker = QFileInfo(QString::fromLocal8Bit(argv[1])).absoluteFilePath();
  const QString backend = QFileInfo(QString::fromLocal8Bit(argv[2])).absoluteFilePath();
  const QString step = QFileInfo(QString::fromLocal8Bit(argv[3])).absoluteFilePath();
  const QString nativeWorker = argc == 5
    ? QFileInfo(QString::fromLocal8Bit(argv[4])).absoluteFilePath()
    : QString{};
  const auto repository =
    std::make_shared<cceda::geometry::OccGeometryRepository>();
  cceda::geometry::OccGeometryService geometryService(repository);
  cceda::geometry::OccGeometrySnapshotService snapshotService(repository);
  const auto imported = geometryService.importStep(
    std::filesystem::path(step.toStdWString()));
  QTemporaryDir snapshotRoot(QDir::current().filePath(
    "cceda-controller-source-XXXXXX"));
  if (!imported.success || !snapshotRoot.isValid())
  {
    std::cerr << "Cannot create Controller source snapshot fixture\n";
    return EXIT_FAILURE;
  }
  const auto created = snapshotService.createSnapshot({
    imported.document.revision,
    std::filesystem::path(snapshotRoot.path().toStdWString()) / "geometry",
    32ULL * 1024ULL * 1024ULL,
  });
  if (!created.succeeded())
  {
    std::cerr << "Cannot create Controller snapshot: " << created.detail << '\n';
    return EXIT_FAILURE;
  }
  const SnapshotInput snapshot = snapshotInput(*created.snapshot);

  QTemporaryDir multiSource(QDir::current().filePath(
    "cceda-controller-multi-source-XXXXXX"));
  QTemporaryDir multiSnapshotRoot(QDir::current().filePath(
    "cceda-controller-multi-snapshot-XXXXXX"));
  const QString multiStep =
    QDir(multiSource.path()).filePath("two-solids.step");
  const auto multiRepository =
    std::make_shared<cceda::geometry::OccGeometryRepository>();
  cceda::geometry::OccGeometryService multiGeometryService(multiRepository);
  cceda::geometry::OccGeometrySnapshotService multiSnapshotService(
    multiRepository);
  if (!multiSource.isValid() || !multiSnapshotRoot.isValid()
    || !writeTwoSolidStep(multiStep))
  {
    std::cerr << "Cannot create Controller multi-region STEP fixture\n";
    return EXIT_FAILURE;
  }
  const auto multiImported = multiGeometryService.importStep(
    std::filesystem::path(multiStep.toStdWString()));
  const auto multiCreated = multiSnapshotService.createSnapshot({
    multiImported.document.revision,
    std::filesystem::path(multiSnapshotRoot.path().toStdWString()) / "geometry",
    32ULL * 1024ULL * 1024ULL,
  });
  if (!multiImported.success || !multiCreated.succeeded()
    || multiCreated.snapshot->regions.size() != 2)
  {
    std::cerr << "Cannot create Controller multi-region snapshot fixture\n";
    return EXIT_FAILURE;
  }
  const SnapshotInput multiSnapshot = snapshotInput(*multiCreated.snapshot);
  QTemporaryDir conformalSnapshotRoot(QDir::current().filePath(
    "cceda-controller-conformal-snapshot-XXXXXX"));
  const auto conformalCreated = multiSnapshotService.createSnapshot({
    multiImported.document.revision,
    std::filesystem::path(conformalSnapshotRoot.path().toStdWString()) / "geometry",
    32ULL * 1024ULL * 1024ULL,
    cceda::domain::MeshGenerationMode::ConformalMultiRegion,
  });
  if (!conformalSnapshotRoot.isValid() || !conformalCreated.succeeded())
  {
    std::cerr << "Cannot create Controller conformal snapshot fixture\n";
    return EXIT_FAILURE;
  }
  const SnapshotInput conformalSnapshot = snapshotInput(*conformalCreated.snapshot);

  const bool ok = successfulJobCommitsQualityValidMesh(
      worker, backend, snapshot)
    && multiRegionJobCommitsEverySolid(worker, backend, multiSnapshot)
    && localSizingConstraintsRefineTargetSolidAndFace(
      worker, backend, multiImported.document, multiSnapshot, conformalSnapshot)
    && resourceLimitedJobPreservesExistingMesh(worker, snapshot)
    && automaticRetryIsDisabledByDefault(worker, backend, snapshot)
    && retryPolicyIsBoundedAndUsesFreshWorkspace(worker, backend, snapshot)
    && concurrentSubmissionIsRejected(worker, backend, snapshot)
    && geometryChangeMakesInFlightResultStale(worker, backend, snapshot)
    && modifiedWorkerOutputIsRejected(worker, backend, snapshot)
    && modifiedNeutralMeshIsRejected(worker, backend, snapshot)
    && modifiedQualityIsRejected(worker, backend, snapshot)
    && modifiedSealedInputMapIsRejected(worker, backend, snapshot)
    && cancelledJobDoesNotPublishOrMutateProject(worker, snapshot)
    && preparationCanBeCancelledBeforeWorkerLaunch(worker, backend, snapshot)
    && invalidSubmissionIsRejectedBeforeWorkStarts(worker, backend, snapshot)
    && optimizationCommitsImprovedMesh(worker, backend)
    && nativeOptimizationCommitsSmoothedAndFlippedMesh(worker, backend, nativeWorker)
    && optimizationRollsBackWhenInvalidOrWorse(worker, "invert", "opt-rollback-invert")
    && optimizationRollsBackWhenInvalidOrWorse(worker, "degrade", "opt-rollback-degrade")
    && optimizationRejectsMissingOrStaleMesh(worker, backend);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
