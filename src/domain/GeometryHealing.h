#pragma once

#include "domain/Revisions.h"

#include <cstddef>
#include <string>
#include <string_view>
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
  GeometryRevision beforeRevision = 0;
  GeometryRevision afterRevision = 0;
  std::size_t mappedCount = 0;
  std::vector<IdMappingEntry> mappings;
  std::vector<std::string> unchangedOwnerIds;
  std::vector<std::string> unmappedOldIds;
};

// Extracts the owning Part/Assembly node ID from a revision-qualified topology
// subshape ID formatted as: geometry/<rev>/<ownerId>/<kind>/<index>.
// Returns an empty view if geometryId does not match this format.
[[nodiscard]] inline std::string_view extractTopologyOwnerId(
  std::string_view geometryId) noexcept
{
  constexpr std::string_view kPrefix = "geometry/";
  if (geometryId.size() <= kPrefix.size()
      || geometryId.substr(0, kPrefix.size()) != kPrefix)
  {
    return {};
  }
  const std::size_t revEnd = geometryId.find('/', kPrefix.size());
  if (revEnd == std::string_view::npos || revEnd == kPrefix.size())
  {
    return {};
  }
  const std::size_t ownerStart = revEnd + 1;
  constexpr std::string_view kMarkers[] = {
    "/solid/", "/shell/", "/face/", "/wire/", "/edge/", "/vertex/"
  };
  for (const std::string_view marker : kMarkers)
  {
    const std::size_t pos = geometryId.rfind(marker);
    if (pos != std::string_view::npos && pos > ownerStart)
    {
      return geometryId.substr(ownerStart, pos - ownerStart);
    }
  }
  return {};
}

// Rewrites the geometry revision prefix of a topology subshape ID from
// geometry/<anyRev>/<rest> to geometry/<targetRevision>/<rest>.
// Returns an empty string if targetRevision == 0 or geometryId is not
// a revision-qualified topology ID.
[[nodiscard]] inline std::string rewriteTopologyIdRevision(
  std::string_view geometryId,
  GeometryRevision targetRevision)
{
  if (targetRevision == 0)
  {
    return {};
  }
  constexpr std::string_view kPrefix = "geometry/";
  if (geometryId.size() <= kPrefix.size()
      || geometryId.substr(0, kPrefix.size()) != kPrefix)
  {
    return {};
  }
  const std::size_t revEnd = geometryId.find('/', kPrefix.size());
  if (revEnd == std::string_view::npos || revEnd == kPrefix.size())
  {
    return {};
  }
  std::string rewritten;
  rewritten.reserve(geometryId.size() + 8);
  rewritten.append(kPrefix);
  rewritten.append(std::to_string(targetRevision));
  rewritten.append(geometryId.substr(revEnd));
  return rewritten;
}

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
