#pragma once

#include "geometry/IGeometryHealingService.h"

#include <memory>
#include <mutex>
#include <vector>

namespace cceda::geometry
{
class OccGeometryRepository;

class OccGeometryHealingService final : public IGeometryHealingService
{
public:
  explicit OccGeometryHealingService(std::shared_ptr<OccGeometryRepository> repository);

  [[nodiscard]] domain::HealingPlan planSafeAutomatic(
    domain::GeometryRevision revision,
    const domain::GeometryValidationReport& report) const override;

  [[nodiscard]] domain::HealingPlan planRepair(
    domain::GeometryRevision revision,
    domain::HealingActionKind kind,
    const std::vector<std::string>& targetIds,
    double toleranceMm = 1.0e-3,
    const std::vector<std::string>& issueIds = {}) const override;

  [[nodiscard]] HealingCommitResult commitPlan(
    const domain::HealingPlan& plan,
    bool confirmed) override;

  [[nodiscard]] HealingUndoRedoResult undo(
    domain::GeometryRevision expectedCurrentRevision) override;

  [[nodiscard]] HealingUndoRedoResult redo(
    domain::GeometryRevision expectedCurrentRevision) override;

  [[nodiscard]] domain::HealingHistory history() const override;

  [[nodiscard]] std::vector<HealingUndoSnapshot> reachableSnapshots() const override;

  void clearHistory() override;

  void restoreHistory(
    domain::HealingHistory history,
    std::vector<HealingUndoSnapshot> snapshots) override;

private:
  std::shared_ptr<OccGeometryRepository> repository_;
  mutable std::mutex mutex_;
  domain::HealingHistory history_;
  std::vector<HealingUndoSnapshot> snapshots_;
};
}
