#pragma once

#include "domain/GeometryDocument.h"
#include "domain/GeometryHealing.h"
#include "domain/GeometryValidation.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cceda::geometry
{
struct HealingCommitResult
{
  domain::HealingOperationStatus status = domain::HealingOperationStatus::Unavailable;
  std::optional<domain::HealingOperation> operation;
  std::optional<domain::GeometryDocument> document;
  std::string detail;
};

struct HealingUndoRedoResult
{
  domain::HealingOperationStatus status = domain::HealingOperationStatus::Unavailable;
  std::optional<domain::HealingOperation> operation;
  std::optional<domain::GeometryDocument> document;
  std::string detail;
};

struct HealingUndoSnapshot
{
  std::string operationId;
  std::vector<std::uint8_t> beforeXcafBytes;
  std::vector<std::uint8_t> afterXcafBytes;
};

class IGeometryHealingService
{
public:
  virtual ~IGeometryHealingService() = default;

  [[nodiscard]] virtual domain::HealingPlan planSafeAutomatic(
    domain::GeometryRevision revision,
    const domain::GeometryValidationReport& report) const = 0;

  [[nodiscard]] virtual domain::HealingPlan planRepair(
    domain::GeometryRevision revision,
    domain::HealingActionKind kind,
    const std::vector<std::string>& targetIds,
    double toleranceMm = 1.0e-3,
    const std::vector<std::string>& issueIds = {}) const = 0;

  [[nodiscard]] virtual HealingCommitResult commitPlan(
    const domain::HealingPlan& plan,
    bool confirmed) = 0;

  [[nodiscard]] virtual HealingUndoRedoResult undo(
    domain::GeometryRevision expectedCurrentRevision) = 0;

  [[nodiscard]] virtual HealingUndoRedoResult redo(
    domain::GeometryRevision expectedCurrentRevision) = 0;

  [[nodiscard]] virtual domain::HealingHistory history() const = 0;

  [[nodiscard]] virtual std::vector<HealingUndoSnapshot> reachableSnapshots() const = 0;

  virtual void clearHistory() = 0;

  virtual void restoreHistory(
    domain::HealingHistory history,
    std::vector<HealingUndoSnapshot> snapshots) = 0;
};
}
