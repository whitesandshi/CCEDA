#include "application/MeshingJobController.h"
#include "application/MeshingJobControllerInternal.h"
#include "meshing/MeshConstraintProtocol.h"

#include <QtConcurrent/QtConcurrentRun>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace cceda::application
{
namespace
{
bool hasValidJobId(const QString& jobId)
{
  static const QRegularExpression pattern(
    QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
  return pattern.match(jobId).hasMatch();
}

bool isSha256(const QString& digest)
{
  static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{64}$"));
  return pattern.match(digest).hasMatch();
}

bool hasValidSettings(const MeshingJobSubmission& submission)
{
  return domain::isValidMeshGenerationSettings(submission.settings)
    && domain::isValidMeshGenerationMode(submission.mode)
    && domain::isValidMeshConstraintList(submission.localConstraints);
}

domain::MeshGenerationAlgorithm fallbackAlgorithm(
  domain::MeshGenerationAlgorithm algorithm) noexcept
{
  return algorithm == domain::MeshGenerationAlgorithm::Delaunay
    ? domain::MeshGenerationAlgorithm::Hxt
    : domain::MeshGenerationAlgorithm::Delaunay;
}

MeshingJobFailure makeFailure(
  MeshingJobFailureKind kind,
  const QString& jobId,
  domain::GeometryRevision sourceGeometryRevision,
  QString code,
  QString stage,
  QString detail,
  bool retryable = false,
  std::uint32_t attemptCount = 0,
  QStringList sourceGeometryIds = {},
  QStringList succeededGeometryIds = {})
{
  return {
    kind,
    jobId,
    sourceGeometryRevision,
    std::move(code),
    std::move(stage),
    std::move(detail),
    retryable,
    attemptCount,
    std::move(sourceGeometryIds),
    std::move(succeededGeometryIds),
  };
}
}

class MeshingJobController::Implementation
{
public:
  Implementation(
    MeshingJobController* owner,
    domain::ProjectState& projectState,
    MeshingRuntimeConfiguration configuration)
    : owner_(owner)
    , projectState_(projectState)
    , configuration_(std::move(configuration))
    , workerClient_(owner)
  {
    // A QObject context makes these functor connections disconnect when the
    // controller is destroyed.
    // https://doc.qt.io/qt-6.8/qobject.html#connect-4
    QObject::connect(&preparationWatcher_,
      &QFutureWatcher<meshing::GmshJobWorkspaceResult>::finished,
      owner_,
      [this] { preparationFinished(); });
    QObject::connect(&validationWatcher_,
      &QFutureWatcher<detail::ArtifactValidation>::finished,
      owner_,
      [this] { validationFinished(); });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::progressChanged,
      owner_, [this](const meshing::GmshWorkerProgress& progress) {
        workerProgressed(progress);
      });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::succeeded,
      owner_, [this](const meshing::GmshWorkerResult& result) {
        workerSucceeded(result);
      });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::cancelled,
      owner_, [this](const meshing::GmshWorkerCancellation& cancellation) {
        workerCancelled(cancellation);
      });
    QObject::connect(&workerClient_, &meshing::GmshWorkerClient::failed,
      owner_, [this](const meshing::GmshWorkerFailure& failure) {
        workerFailed(failure);
      });
  }

  std::optional<MeshingJobFailure> submit(const MeshingJobSubmission& submission)
  {
    const domain::GeometryRevision revision = projectState_.geometryRevision();
    if (state_ != State::Idle)
    {
      return makeFailure(
        MeshingJobFailureKind::AlreadyRunning,
        submission.jobId,
        revision,
        "MESH_JOB_ALREADY_RUNNING",
        "validating",
        "This project already has an active mesh job");
    }
    if (!hasValidSubmission(submission, revision))
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        submission.jobId,
        revision,
        "MESH_INPUT_INVALID",
        "validating",
        "Meshing paths, job identity, revision, size budget, settings, or resource limits are invalid");
    }

    detail::ActiveJob active;
    active.isOptimization = false;
    active.submission = submission;
    active.submission.localConstraints =
      domain::canonicalizeMeshConstraints(active.submission.localConstraints);
    active.sourceGeometryRevision = revision;
    active_ = std::move(active);
    jobTimer_.start();
    lastStage_ = "initializing";
    startPreparation();
    return std::nullopt;
  }

  std::optional<MeshingJobFailure> optimize(
    const MeshOptimizationJobSubmission& submission)
  {
    const domain::GeometryRevision revision = projectState_.geometryRevision();
    if (state_ != State::Idle)
    {
      return makeFailure(
        MeshingJobFailureKind::AlreadyRunning,
        submission.jobId,
        revision,
        "MESH_JOB_ALREADY_RUNNING",
        "validating",
        "This project already has an active mesh job");
    }
    const auto currentMesh = projectState_.currentMeshHandle();
    if (!projectState_.isOwnerThread()
      || projectState_.meshState() != domain::MeshState::Ready
      || !currentMesh
      || projectState_.meshRevision() == 0)
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        submission.jobId,
        revision,
        "MESH_OPTIMIZATION_UNAVAILABLE",
        "validating",
        "A ready committed mesh is required before running mesh optimization");
    }
    if (!hasValidOptimizationSubmission(
        submission, projectState_.meshRevision(), revision))
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        submission.jobId,
        revision,
        "MESH_INPUT_INVALID",
        "validating",
        "Optimization job identity, revisions, settings, or resource limits are invalid");
    }

    detail::ActiveJob active;
    active.isOptimization = true;
    active.optimizationSubmission = submission;
    active.preOptimizationMesh = currentMesh;
    active.sourceGeometryRevision = revision;
    active_ = std::move(active);
    jobTimer_.start();
    lastStage_ = "initializing";
    startPreparation();
    return std::nullopt;
  }

  std::optional<MeshingJobFailure> cancel(
    const QString& reason,
    int deadlineMilliseconds)
  {
    const QString cleanReason = reason.trimmed();
    if (!active_ || state_ == State::Idle || isCancelling()
      || cleanReason.isEmpty() || cleanReason.size() > 256
      || deadlineMilliseconds <= 0 || deadlineMilliseconds > 60'000)
    {
      return makeFailure(
        MeshingJobFailureKind::InvalidRequest,
        active_ ? active_->jobId() : QString{},
        active_ ? active_->sourceGeometryRevision : projectState_.geometryRevision(),
        "MESH_CANCELLATION_INVALID",
        "cancelling",
        "Cancellation requires one active job, a bounded reason, and a valid deadline");
    }

    if (state_ == State::Running)
    {
      if (const auto failure =
          workerClient_.cancel(cleanReason, deadlineMilliseconds))
      {
        return makeFailure(
          MeshingJobFailureKind::InvalidRequest,
          active_->jobId(),
          active_->sourceGeometryRevision,
          failure->code,
          failure->stage,
          failure->detail,
          failure->retryable);
      }
    }

    cancellation_ = MeshingJobCancellation{
      active_->jobId(),
      active_->sourceGeometryRevision,
      cleanReason,
      lastStage_,
      false,
    };
    switch (state_)
    {
      case State::Preparing:
        state_ = State::CancellingPreparation;
        break;
      case State::Running:
        state_ = State::CancellingWorker;
        break;
      case State::Verifying:
        state_ = State::CancellingVerification;
        break;
      default:
        break;
    }
    emit owner_->cancelling(*cancellation_);
    return std::nullopt;
  }

  bool isRunning() const noexcept
  {
    return state_ != State::Idle;
  }

  bool isCancelling() const noexcept
  {
    return state_ == State::CancellingPreparation
      || state_ == State::CancellingWorker
      || state_ == State::CancellingVerification;
  }

private:
  enum class State
  {
    Idle,
    Preparing,
    Running,
    Verifying,
    CancellingPreparation,
    CancellingWorker,
    CancellingVerification,
  };

  bool hasValidSubmission(
    const MeshingJobSubmission& submission,
    domain::GeometryRevision revision) const
  {
    const QFileInfo workerInfo(configuration_.workerExecutable);
    const QFileInfo backendInfo(configuration_.backendExecutable);
    const QFileInfo brepInfo(submission.geometrySnapshotBrep);
    const QFileInfo mapInfo(submission.geometrySnapshotMap);
    return revision > 0
      && hasValidJobId(submission.jobId)
      && hasValidSettings(submission)
      && domain::isValidMeshingResourceLimits(submission.resourceLimits)
      && domain::isValidMeshingRetryPolicy(submission.retryPolicy)
      && QDir::isAbsolutePath(configuration_.jobsRoot)
      && QDir::isAbsolutePath(configuration_.workerExecutable)
      && workerInfo.isFile()
      && (configuration_.backendExecutable.isEmpty()
        || (QDir::isAbsolutePath(configuration_.backendExecutable)
          && backendInfo.isFile()))
      && !configuration_.mainBuildId.isEmpty()
      && configuration_.maximumGeometryBytes > 0
      && QDir::isAbsolutePath(submission.geometrySnapshotBrep)
      && QDir::isAbsolutePath(submission.geometrySnapshotMap)
      && brepInfo.isFile() && !brepInfo.isSymbolicLink()
      && mapInfo.isFile() && !mapInfo.isSymbolicLink()
      && isSha256(submission.geometrySnapshotSha256)
      && isSha256(submission.geometrySnapshotMapSha256);
  }

  bool hasValidOptimizationSubmission(
    const MeshOptimizationJobSubmission& submission,
    domain::MeshRevision currentMeshRevision,
    domain::GeometryRevision currentGeometryRevision) const
  {
    const bool useNativeWorker =
      submission.request.backend == domain::MeshOptimizationBackend::Native;
    const QString& selectedWorker = useNativeWorker
      ? configuration_.nativeWorkerExecutable
      : configuration_.workerExecutable;
    const QFileInfo workerInfo(selectedWorker);
    const QFileInfo backendInfo(configuration_.backendExecutable);
    return currentGeometryRevision > 0
      && currentMeshRevision > 0
      && hasValidJobId(submission.jobId)
      && domain::isValidMeshOptimizationRequest(submission.request)
      && submission.request.targetMeshRevision == currentMeshRevision
      && submission.request.sourceGeometryRevision == currentGeometryRevision
      && domain::isValidMeshingResourceLimits(submission.resourceLimits)
      && QDir::isAbsolutePath(configuration_.jobsRoot)
      && QDir::isAbsolutePath(selectedWorker)
      && workerInfo.isFile()
      && (useNativeWorker
        || configuration_.backendExecutable.isEmpty()
        || (QDir::isAbsolutePath(configuration_.backendExecutable)
          && backendInfo.isFile()))
      && !configuration_.mainBuildId.isEmpty();
  }

  bool geometryIsCurrent() const
  {
    if (!active_
      || active_->sourceGeometryRevision != projectState_.geometryRevision())
    {
      return false;
    }
    if (active_->isOptimization)
    {
      return projectState_.meshState() == domain::MeshState::Ready
        && active_->preOptimizationMesh != nullptr
        && projectState_.meshRevision() == active_->preOptimizationMesh->meshRevision;
    }
    return true;
  }

  MeshingJobFailure staleFailure() const
  {
    return makeFailure(
      MeshingJobFailureKind::StaleGeometry,
      active_->jobId(),
      active_->sourceGeometryRevision,
      "MESH_RESULT_STALE",
      "completed",
      active_->isOptimization
        ? "Geometry or committed mesh changed after this optimization job was submitted"
        : "Geometry changed after this mesh job was submitted");
  }

  std::uint32_t attemptLimit() const noexcept
  {
    if (!active_ || active_->isOptimization)
    {
      return 1;
    }
    return active_->submission.retryPolicy.automaticRetry
      ? active_->submission.retryPolicy.maximumAttempts : 1;
  }

  void startPreparation()
  {
    if (!active_)
    {
      return;
    }

    active_->preparedJob.reset();
    active_->workerResult.reset();
    state_ = State::Preparing;

    if (active_->isOptimization)
    {
      active_->attemptResourceLimits =
        active_->optimizationSubmission.resourceLimits;
      active_->workspace = QDir::cleanPath(
        QDir(configuration_.jobsRoot).filePath(active_->jobId()));
      const QString workspace = active_->workspace;
      const QString jobId = active_->jobId();
      const domain::MeshOptimizationRequest optRequest =
        active_->optimizationSubmission.request;
      const domain::MeshingResourceLimits resourceLimits =
        active_->attemptResourceLimits;
      const auto preMesh = active_->preOptimizationMesh;
      preparationWatcher_.setFuture(
        QtConcurrent::run([workspace, jobId, optRequest, resourceLimits, preMesh] {
          return detail::prepareOptimizationWorkspace(
            workspace, jobId, optRequest, resourceLimits, preMesh);
        }));
      return;
    }

    active_->attemptSettings = active_->submission.settings;
    if (active_->attemptNumber > 1)
    {
      active_->attemptSettings.algorithm = fallbackAlgorithm(
        active_->submission.settings.algorithm);
    }
    active_->attemptResourceLimits = active_->submission.resourceLimits;
    if (active_->attemptResourceLimits.maximumElapsedMilliseconds > 0)
    {
      const std::uint64_t elapsed = static_cast<std::uint64_t>(
        std::max<qint64>(0, jobTimer_.elapsed()));
      if (elapsed >= active_->attemptResourceLimits.maximumElapsedMilliseconds)
      {
        finishFailure(makeFailure(
          MeshingJobFailureKind::WorkerFailure,
          active_->jobId(),
          active_->sourceGeometryRevision,
          "MESH_RESOURCE_LIMIT",
          "initializing",
          "The total meshing time budget was exhausted before the next attempt",
          false,
          active_->attemptNumber));
        return;
      }
      active_->attemptResourceLimits.maximumElapsedMilliseconds -= elapsed;
    }

    const QString workspaceName = active_->attemptNumber == 1
      ? active_->submission.jobId
      : QString("%1.attempt-%2")
          .arg(active_->submission.jobId)
          .arg(active_->attemptNumber);
    active_->workspace = QDir::cleanPath(
      QDir(configuration_.jobsRoot).filePath(workspaceName));
    const meshing::GmshSnapshotJobWorkspaceRequest request{
      active_->workspace,
      active_->submission.geometrySnapshotBrep,
      active_->submission.geometrySnapshotMap,
      active_->submission.geometrySnapshotSha256,
      active_->submission.geometrySnapshotMapSha256,
      active_->submission.jobId,
      active_->sourceGeometryRevision,
      active_->attemptSettings,
      active_->attemptResourceLimits,
      configuration_.maximumGeometryBytes,
      active_->submission.mode,
      active_->submission.localConstraints,
    };
    preparationWatcher_.setFuture(
      QtConcurrent::run([request] {
        return meshing::prepareGmshSnapshotJobWorkspace(request);
      }));
  }

  void preparationFinished()
  {
    if ((state_ != State::Preparing && state_ != State::CancellingPreparation)
      || !active_)
    {
      return;
    }
    const meshing::GmshJobWorkspaceResult result = preparationWatcher_.result();
    if (state_ == State::CancellingPreparation)
    {
      finishCancelled();
      return;
    }
    if (!result.succeeded())
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::WorkspacePreparationFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_WORKSPACE_PREPARATION_FAILED",
        "initializing",
        result.detail));
      return;
    }
    active_->preparedJob = *result.job;
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }

    state_ = State::Running;
    lastStage_ = "initializing";
    const bool useNativeWorker = active_->isOptimization
      && active_->optimizationSubmission.request.backend
        == domain::MeshOptimizationBackend::Native;
    const QString selectedWorker = useNativeWorker
      ? configuration_.nativeWorkerExecutable
      : configuration_.workerExecutable;
    const auto startFailure = workerClient_.start({
      selectedWorker,
      useNativeWorker ? QString{} : configuration_.backendExecutable,
      active_->preparedJob->workspace,
      active_->jobId(),
      active_->sourceGeometryRevision,
      configuration_.mainBuildId,
      active_->attemptResourceLimits,
      active_->isOptimization
        ? meshing::GmshWorkerJobKind::Optimize
        : meshing::GmshWorkerJobKind::Generate,
      active_->isOptimization && active_->preOptimizationMesh
        ? active_->preOptimizationMesh->meshRevision : 0,
      (!active_->isOptimization && !active_->submission.localConstraints.empty())
        ? static_cast<std::uint64_t>(active_->submission.localConstraints.size()) : 0,
      (!active_->isOptimization && !active_->submission.localConstraints.empty())
        ? meshing::meshConstraintsProtocolSha256(active_->submission.localConstraints)
        : QString{},
      useNativeWorker ? QStringLiteral("native") : QStringLiteral("gmsh"),
    });
    if (startFailure)
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::WorkerFailure,
        active_->jobId(),
        active_->sourceGeometryRevision,
        startFailure->code,
        startFailure->stage,
        startFailure->detail,
        startFailure->retryable));
    }
  }

  void workerProgressed(const meshing::GmshWorkerProgress& progress)
  {
    if ((state_ == State::Running || state_ == State::CancellingWorker) && active_)
    {
      lastStage_ = progress.stage;
      active_->peakWorkingSetBytes = std::max(
        active_->peakWorkingSetBytes, progress.workingSetBytes);
      if (state_ == State::Running)
      {
        emit owner_->progressChanged({
          active_->jobId(),
          active_->sourceGeometryRevision,
          progress.stage,
          progress.percent,
          static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
          progress.workingSetBytes,
          active_->attemptNumber,
          attemptLimit(),
        });
      }
    }
  }

  void workerSucceeded(const meshing::GmshWorkerResult& result)
  {
    if (state_ != State::Running || !active_)
    {
      return;
    }
    active_->workerResult = result;
    active_->peakWorkingSetBytes = std::max(
      active_->peakWorkingSetBytes, result.peakWorkingSetBytes);
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }

    state_ = State::Verifying;
    lastStage_ = "writing-result";
    const detail::ActiveJob active = *active_;
    validationWatcher_.setFuture(
      QtConcurrent::run([active] {
        return active.isOptimization
          ? detail::validateOptimizationArtifacts(active)
          : detail::validateGenerationArtifacts(active);
      }));
  }

  void workerFailed(const meshing::GmshWorkerFailure& failure)
  {
    if ((state_ != State::Running && state_ != State::CancellingWorker)
      || !active_)
    {
      return;
    }
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }
    if (state_ == State::Running
      && !active_->isOptimization
      && failure.retryable
      && active_->attemptNumber < attemptLimit())
    {
      removePublishedArtifacts();
      ++active_->attemptNumber;
      lastStage_ = "retrying";
      emit owner_->progressChanged({
        active_->jobId(),
        active_->sourceGeometryRevision,
        lastStage_,
        std::nullopt,
        static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
        active_->peakWorkingSetBytes,
        active_->attemptNumber,
        attemptLimit(),
      });
      startPreparation();
      return;
    }
    finishFailure(makeFailure(
      MeshingJobFailureKind::WorkerFailure,
      active_->jobId(),
      active_->sourceGeometryRevision,
      failure.code,
      failure.stage,
      failure.detail,
      failure.retryable,
      active_->attemptNumber,
      failure.sourceGeometryIds,
      failure.succeededGeometryIds));
  }

  void workerCancelled(const meshing::GmshWorkerCancellation& cancellation)
  {
    if (state_ != State::CancellingWorker || !active_ || !cancellation_)
    {
      return;
    }
    cancellation_->stage = cancellation.stage;
    cancellation_->forced = cancellation.forced;
    finishCancelled();
  }

  void validationFinished()
  {
    if ((state_ != State::Verifying && state_ != State::CancellingVerification)
      || !active_
      || !active_->preparedJob || !active_->workerResult)
    {
      return;
    }
    detail::ArtifactValidation validation = validationWatcher_.future().takeResult();
    if (state_ == State::CancellingVerification)
    {
      finishCancelled();
      return;
    }
    if (!geometryIsCurrent())
    {
      finishFailure(staleFailure());
      return;
    }
    if (!validation.valid)
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::OutputValidationFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_OUTPUT_CORRUPT",
        "writing-result",
        validation.detail));
      return;
    }

    if (active_->isOptimization)
    {
      if (!validation.optimizationResult)
      {
        finishFailure(makeFailure(
          MeshingJobFailureKind::OutputValidationFailed,
          active_->jobId(),
          active_->sourceGeometryRevision,
          "MESH_OUTPUT_CORRUPT",
          "writing-result",
          "Optimization verification did not produce an optimization summary"));
        return;
      }

      const auto& prepared = *active_->preparedJob;
      const auto& worker = *active_->workerResult;
      domain::MeshOptimizationResult optimizationResult =
        std::move(*validation.optimizationResult);
      std::shared_ptr<AcceptedMeshQuality> acceptedQuality;

      if (!optimizationResult.rolledBack)
      {
        if (!validation.mesh || !validation.quality
          || !validation.issueElementDetails)
        {
          finishFailure(makeFailure(
            MeshingJobFailureKind::OutputValidationFailed,
            active_->jobId(),
            active_->sourceGeometryRevision,
            "MESH_OUTPUT_CORRUPT",
            "writing-result",
            "Verified optimization output did not retain mesh and quality data"));
          return;
        }
        std::shared_ptr<mesh_quality::MeshQualityReport> elementMetrics;
        if (validation.qualityReport)
        {
          elementMetrics = std::make_shared<mesh_quality::MeshQualityReport>(
            std::move(*validation.qualityReport));
        }
        acceptedQuality = makeAcceptedMeshQuality(
          std::move(*validation.quality),
          std::move(*validation.issueElementDetails),
          0,
          elementMetrics);
        lastStage_ = "committing";
        if (!projectState_.commitMesh(std::move(*validation.mesh)))
        {
          finishFailure(makeFailure(
            MeshingJobFailureKind::ProjectCommitFailed,
            active_->jobId(),
            active_->sourceGeometryRevision,
            "MESH_COMMIT_REJECTED",
            "committing",
            "Project state rejected the optimized Worker mesh"));
          return;
        }
        const domain::MeshRevision committedMeshRevision =
          projectState_.meshRevision();
        acceptedQuality->meshRevision = committedMeshRevision;
        if (elementMetrics)
        {
          elementMetrics->meshRevision = committedMeshRevision;
        }
        optimizationResult.resultingMeshRevision = committedMeshRevision;
        optimizationResult.optimizedQuality.meshRevision = committedMeshRevision;
      }

      MeshOptimizationJobResult optJobResult{
        active_->jobId(),
        prepared.workspace,
        prepared.resultPath,
        prepared.meshPath,
        worker.meshSha256.toLower(),
        prepared.meshBinaryPath,
        worker.meshBinarySha256.toLower(),
        prepared.qualityPath,
        worker.qualitySha256.toLower(),
        std::move(optimizationResult),
        std::move(acceptedQuality),
        worker.nodeCount,
        worker.triangleCount,
        worker.tetrahedronCount,
        static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
        active_->peakWorkingSetBytes,
      };
      state_ = State::Idle;
      active_.reset();
      cancellation_.reset();
      emit owner_->optimizationCompleted(optJobResult);
      return;
    }

    if (!validation.mesh || !validation.quality
      || !validation.issueElementDetails)
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::OutputValidationFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_OUTPUT_CORRUPT",
        "writing-result",
        "Verified output did not retain mesh and quality data"));
      return;
    }
    std::shared_ptr<mesh_quality::MeshQualityReport> elementMetrics;
    if (validation.qualityReport)
    {
      elementMetrics = std::make_shared<mesh_quality::MeshQualityReport>(
        std::move(*validation.qualityReport));
    }
    std::shared_ptr<AcceptedMeshQuality> quality =
      makeAcceptedMeshQuality(
        std::move(*validation.quality),
        std::move(*validation.issueElementDetails),
        0,
        elementMetrics);

    lastStage_ = "committing";
    if (!projectState_.commitMesh(std::move(*validation.mesh)))
    {
      finishFailure(makeFailure(
        MeshingJobFailureKind::ProjectCommitFailed,
        active_->jobId(),
        active_->sourceGeometryRevision,
        "MESH_COMMIT_REJECTED",
        "committing",
        "Project state rejected the verified Worker mesh"));
      return;
    }
    const auto& prepared = *active_->preparedJob;
    const auto& worker = *active_->workerResult;
    const domain::MeshRevision committedMeshRevision =
      projectState_.meshRevision();
    quality->meshRevision = committedMeshRevision;
    if (elementMetrics)
    {
      elementMetrics->meshRevision = committedMeshRevision;
    }
    ExperimentalMeshingJobResult result{
      active_->submission.jobId,
      active_->sourceGeometryRevision,
      prepared.workspace,
      prepared.resultPath,
      prepared.meshPath,
      worker.meshSha256.toLower(),
      prepared.meshBinaryPath,
      worker.meshBinarySha256.toLower(),
      prepared.geometryMapResultPath,
      worker.geometryMapResultSha256.toLower(),
      prepared.qualityPath,
      worker.qualitySha256.toLower(),
      worker.nodeCount,
      worker.triangleCount,
      worker.tetrahedronCount,
      static_cast<std::uint64_t>(std::max<qint64>(0, jobTimer_.elapsed())),
      active_->peakWorkingSetBytes,
      committedMeshRevision,
      worker.effectiveSettings,
      worker.effectiveResourceLimits,
      quality,
      active_->attemptNumber,
      active_->submission.localConstraints,
    };
    state_ = State::Idle;
    active_.reset();
    cancellation_.reset();
    emit owner_->experimentalSucceeded(result);
  }

  void finishCancelled()
  {
    if (!active_ || !cancellation_)
    {
      return;
    }
    removePublishedArtifacts();
    const MeshingJobCancellation cancellation = *cancellation_;
    state_ = State::Idle;
    active_.reset();
    cancellation_.reset();
    emit owner_->cancelled(cancellation);
  }

  void finishFailure(MeshingJobFailure failure)
  {
    if (active_ && failure.attemptCount == 0)
    {
      failure.attemptCount = active_->attemptNumber;
    }
    removePublishedArtifacts();
    state_ = State::Idle;
    active_.reset();
    cancellation_.reset();
    emit owner_->failed(failure);
  }

  void removePublishedArtifacts()
  {
    if (!active_ || !active_->preparedJob)
    {
      return;
    }
    QFile::remove(active_->preparedJob->meshPath);
    QFile::remove(active_->preparedJob->meshBinaryPath);
    QFile::remove(active_->preparedJob->geometryMapResultPath);
    QFile::remove(active_->preparedJob->qualityPath);
    QFile::remove(active_->preparedJob->resultPath);
  }

  MeshingJobController* owner_ = nullptr;
  domain::ProjectState& projectState_;
  MeshingRuntimeConfiguration configuration_;
  meshing::GmshWorkerClient workerClient_;
  QFutureWatcher<meshing::GmshJobWorkspaceResult> preparationWatcher_;
  QFutureWatcher<detail::ArtifactValidation> validationWatcher_;
  QElapsedTimer jobTimer_;
  std::optional<detail::ActiveJob> active_;
  std::optional<MeshingJobCancellation> cancellation_;
  QString lastStage_ = "initializing";
  State state_ = State::Idle;
};

MeshingJobController::MeshingJobController(
  domain::ProjectState& projectState,
  MeshingRuntimeConfiguration configuration,
  QObject* parent)
  : QObject(parent)
  , implementation_(std::make_unique<Implementation>(
      this, projectState, std::move(configuration)))
{
}

MeshingJobController::~MeshingJobController() = default;

std::optional<MeshingJobFailure> MeshingJobController::submit(
  const MeshingJobSubmission& submission)
{
  return implementation_->submit(submission);
}

std::optional<MeshingJobFailure> MeshingJobController::optimize(
  const MeshOptimizationJobSubmission& submission)
{
  return implementation_->optimize(submission);
}

std::optional<MeshingJobFailure> MeshingJobController::cancel(
  const QString& reason,
  int deadlineMilliseconds)
{
  return implementation_->cancel(reason, deadlineMilliseconds);
}

bool MeshingJobController::isRunning() const noexcept
{
  return implementation_->isRunning();
}

bool MeshingJobController::isCancelling() const noexcept
{
  return implementation_->isCancelling();
}
}
