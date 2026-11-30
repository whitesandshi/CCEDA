#include "application/CompositeMeshExporter.h"

#include <utility>

namespace cceda::application
{
CompositeMeshExporter::CompositeMeshExporter(
  std::vector<std::shared_ptr<IMeshExporter>> exporters)
  : exporters_(std::move(exporters))
{
}

MeshExportStageResult CompositeMeshExporter::writeStagedMesh(
  const domain::MeshModel& mesh,
  const domain::MeshExportSettings& settings,
  const std::filesystem::path& stagingPath) noexcept
{
  try
  {
    if (!isValidMeshExportStageRequest(mesh, settings, stagingPath))
    {
      return {MeshExportStageStatus::InvalidRequest, "invalid export request"};
    }

    for (const auto& exporter : exporters_)
    {
      if (!exporter)
      {
        continue;
      }

      MeshExportStageResult result =
        exporter->writeStagedMesh(mesh, settings, stagingPath);
      if (result.status == MeshExportStageStatus::UnsupportedSettings
        && !result.stagingFileOwned)
      {
        continue;
      }
      return result;
    }

    return {
      MeshExportStageStatus::UnsupportedSettings,
      "no registered mesh exporter supports the requested format settings",
    };
  }
  catch (...)
  {
    return {
      MeshExportStageStatus::WriteFailed,
      "unexpected mesh export dispatch failure",
    };
  }
}
}
