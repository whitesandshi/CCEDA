#pragma once

#include "domain/Revisions.h"

#include <cstddef>
#include <string>
#include <vector>

namespace cceda::domain
{
enum class HealingActionKind
{
  FixTolerance,
  FixDegeneratedEdges,
  FixShape,
  SewFaces,
  SolidifyShells,
  RemoveSmallFeatures,
  FragmentSolids,
  RepairInvalidBrep,
};

enum class HealingClassification
{
  SafeAutomatic,
  NeedsConfirmation,
};

[[nodiscard]] constexpr HealingClassification healingClassificationFor(
  HealingActionKind kind) noexcept
{
  switch (kind)
  {
  case HealingActionKind::FixTolerance:
  case HealingActionKind::FixDegeneratedEdges:
  case HealingActionKind::FixShape:
    return HealingClassification::SafeAutomatic;
  case HealingActionKind::SewFaces:
  case HealingActionKind::SolidifyShells:
  case HealingActionKind::RemoveSmallFeatures:
  case HealingActionKind::FragmentSolids:
  case HealingActionKind::RepairInvalidBrep:
    return HealingClassification::NeedsConfirmation;
  }
  return HealingClassification::NeedsConfirmation;
}

struct HealingAction
{
  HealingActionKind kind = HealingActionKind::FixShape;
  std::vector<std::string> targetIds;
  double toleranceMm = 1.0e-3;
};

struct HealingPlan
{
  GeometryRevision targetRevision = 0;
  HealingClassification classification = HealingClassification::SafeAutomatic;
  std::vector<HealingAction> actions;
  std::vector<std::string> addressedIssueIds;
  std::vector<std::string> estimatedAffectedIds;
  std::string summaryKey;

  [[nodiscard]] bool isValid() const noexcept
  {
    return targetRevision > 0 && !actions.empty();
  }
};

struct IdMappingEntry
{
  std::string oldId;
  std::string newId;
};

struct IdMappingSummary
{
  std::size_t mappedCount = 0;
  std::vector<IdMappingEntry> mappings;
  std::vector<std::string> unmappedOldIds;
};

enum class HealingOperationStatus
{
  Succeeded,
  ConfirmationRequired,
  RevisionMismatch,
  InvalidPlan,
  NoChangesNeeded,
  RolledBack,
  Unavailable,
  Failed,
};

struct HealingOperation
{
  std::string operationId;
  HealingActionKind actionKind = HealingActionKind::FixShape;
  HealingClassification classification = HealingClassification::SafeAutomatic;
  std::vector<std::string> targetIds;
  GeometryRevision beforeRevision = 0;
  GeometryRevision afterRevision = 0;
  std::vector<std::string> addressedIssueIds;
  IdMappingSummary mappingSummary;
  bool confirmed = false;
  bool succeeded = false;
  std::string resultSummary;
};

struct HealingHistory
{
  std::vector<HealingOperation> operations;
  std::size_t currentIndex = 0;

  [[nodiscard]] bool canUndo() const noexcept
  {
    return currentIndex > 0 && currentIndex <= operations.size();
  }

  [[nodiscard]] bool canRedo() const noexcept
  {
    return currentIndex < operations.size();
  }
};
}
