#pragma once

#include "domain/GeometryDocument.h"
#include "domain/GeometryValidation.h"
#include "domain/MeshGenerationSettings.h"

#include <cstddef>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace cceda::domain
{
enum class MeshingGateStatus
{
  Allowed,
  BlockedNoMeshableSolids,
  BlockedFatalIssue,
  BlockedConformalError,
  ConfirmSkipBlockedSolids,
};

struct MeshingGateDecision
{
  MeshingGateStatus status = MeshingGateStatus::BlockedNoMeshableSolids;
  std::vector<std::string> blockedTargetIds;
  std::size_t warningCount = 0;
  std::size_t validMeshableSolidCount = 0;
};

[[nodiscard]] inline MeshingGateDecision evaluateMeshingValidationGate(
  const GeometryDocument& document,
  const std::optional<GeometryValidationReport>& report,
  MeshGenerationMode mode)
{
  MeshingGateDecision decision;
  std::unordered_set<std::string> meshableSolidIds;
  std::unordered_set<std::string> blockedSet;
  const auto addBlocked = [&](const std::string& id) {
    if (!id.empty() && blockedSet.insert(id).second)
    {
      decision.blockedTargetIds.push_back(id);
    }
  };

  for (const GeometryEntity& entity : document.entities)
  {
    if (entity.kind != GeometryKind::Solid)
    {
      continue;
    }
    if (entity.valid && entity.meshable)
    {
      meshableSolidIds.insert(entity.id);
    }
    else
    {
      addBlocked(entity.id);
    }
  }
  decision.validMeshableSolidCount = meshableSolidIds.size();

  bool hasFatal = false;
  if (report.has_value()
      && report->status == GeometryValidationReportStatus::Completed
      && report->revision == document.revision
      && document.revision > 0)
  {
    for (const SolidBrepCheckResult& check : report->solidChecks)
    {
      if (check.issue.has_value()
          && check.issue->severity == GeometryIssueSeverity::Fatal)
      {
        hasFatal = true;
        addBlocked(check.targetId);
      }
      else if (check.status == SolidBrepCheckStatus::Invalid)
      {
        addBlocked(check.targetId);
      }
    }
    for (const GeometryIssue& issue : report->issues)
    {
      if (issue.severity == GeometryIssueSeverity::Warning)
      {
        ++decision.warningCount;
      }
      else if (issue.severity == GeometryIssueSeverity::Fatal)
      {
        hasFatal = true;
        if (!issue.targetIds.empty())
        {
          for (const std::string& id : issue.targetIds) { addBlocked(id); }
        }
        else
        {
          addBlocked(issue.targetId);
        }
      }
      else if (issue.severity == GeometryIssueSeverity::Error)
      {
        if (!issue.targetIds.empty())
        {
          for (const std::string& id : issue.targetIds) { addBlocked(id); }
        }
        else
        {
          addBlocked(issue.targetId);
        }
      }
    }
  }

  if (hasFatal)
  {
    decision.status = MeshingGateStatus::BlockedFatalIssue;
    return decision;
  }
  if (decision.validMeshableSolidCount == 0)
  {
    decision.status = MeshingGateStatus::BlockedNoMeshableSolids;
    return decision;
  }
  if (!decision.blockedTargetIds.empty())
  {
    if (mode == MeshGenerationMode::ConformalMultiRegion)
    {
      decision.status = MeshingGateStatus::BlockedConformalError;
      return decision;
    }
    std::size_t unblockedMeshable = 0;
    for (const std::string& solidId : meshableSolidIds)
    {
      if (blockedSet.count(solidId) == 0)
      {
        ++unblockedMeshable;
      }
    }
    decision.status = unblockedMeshable > 0
      ? MeshingGateStatus::ConfirmSkipBlockedSolids
      : MeshingGateStatus::BlockedNoMeshableSolids;
    return decision;
  }

  decision.status = MeshingGateStatus::Allowed;
  return decision;
}
}
