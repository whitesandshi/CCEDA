#pragma once

#include "application/IMeshExporter.h"

#include <memory>
#include <vector>

namespace cceda::application
{
class CompositeMeshExporter final : public IMeshExporter
{
public:
  explicit CompositeMeshExporter(
    std::vector<std::shared_ptr<IMeshExporter>> exporters);

  [[nodiscard]] MeshExportStageResult writeStagedMesh(
    const domain::MeshModel& mesh,
    const domain::MeshExportSettings& settings,
    const std::filesystem::path& stagingPath) noexcept override;

private:
  std::vector<std::shared_ptr<IMeshExporter>> exporters_;
};
}
