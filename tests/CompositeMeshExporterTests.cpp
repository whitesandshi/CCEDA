#include "application/CompositeMeshExporter.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

cceda::domain::MeshModel makeCommittedMesh()
{
  using namespace cceda::domain;

  MeshModel mesh;
  mesh.meshRevision = 2;
  mesh.sourceGeometryRevision = 1;
  mesh.creationTimeUtc = "2026-11-30T00:00:00.000Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15.2";
  mesh.conformity = MeshConformity::NonConformal;
  mesh.nodes = {
    {1, 0.0, 0.0, 0.0, mesh.internGeometryId("solid-1/v1")},
    {2, 1.0, 0.0, 0.0, mesh.internGeometryId("solid-1/v2")},
    {3, 0.0, 1.0, 0.0, mesh.internGeometryId("solid-1/v3")},
    {4, 0.0, 0.0, 1.0, mesh.internGeometryId("solid-1/v4")},
  };
  mesh.elements = {
    {101, MeshElementType::Triangle3, mesh.internGeometryId("solid-1/f1"), {1, 2, 3, 0}, 1},
    {102, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-1"), {1, 2, 3, 4}, 1},
  };
  mesh.regions = {{1, {"solid-1"}}};
  return mesh;
}

class FakeFormatExporter final : public cceda::application::IMeshExporter
{
public:
  FakeFormatExporter(
    std::string acceptedFormat,
    cceda::application::MeshExportStageResult response)
    : acceptedFormat_(std::move(acceptedFormat))
    , response_(std::move(response))
  {
  }

  cceda::application::MeshExportStageResult writeStagedMesh(
    const cceda::domain::MeshModel&,
    const cceda::domain::MeshExportSettings& settings,
    const std::filesystem::path&) noexcept override
  {
    ++calls;
    if (settings.formatId != acceptedFormat_)
    {
      return {
        cceda::application::MeshExportStageStatus::UnsupportedSettings,
        "format mismatch",
      };
    }
    return response_;
  }

  int calls = 0;

private:
  std::string acceptedFormat_;
  cceda::application::MeshExportStageResult response_;
};
}

int main()
{
  using namespace cceda;
  using application::CompositeMeshExporter;
  using application::MeshExportStageResult;
  using application::MeshExportStageStatus;

  const domain::MeshModel mesh = makeCommittedMesh();
  const std::filesystem::path stagingPath = "D:/exports/mesh.stage";

  auto first = std::make_shared<FakeFormatExporter>(
    "gmsh-msh", MeshExportStageResult{MeshExportStageStatus::Succeeded, {}, true});
  auto second = std::make_shared<FakeFormatExporter>(
    "vtk-vtu", MeshExportStageResult{MeshExportStageStatus::Succeeded, {}, true});
  auto failing = std::make_shared<FakeFormatExporter>(
    "abaqus-inp",
    MeshExportStageResult{MeshExportStageStatus::WriteFailed, "disk full", false});

  CompositeMeshExporter composite({nullptr, first, second, failing});

  domain::MeshExportSettings invalidSettings;
  expect(composite.writeStagedMesh(mesh, invalidSettings, stagingPath).status
      == MeshExportStageStatus::InvalidRequest
      && first->calls == 0 && second->calls == 0,
    "invalid requests are rejected before invoking any registered exporter");

  domain::MeshExportSettings vtuSettings{
    "vtk-vtu",
    domain::MeshExportFormatVersion{1, 0},
    domain::MeshExportEncoding::Ascii,
    "cell-data",
  };
  const auto vtuResult = composite.writeStagedMesh(mesh, vtuSettings, stagingPath);
  expect(vtuResult.succeeded() && first->calls == 1 && second->calls == 1 && failing->calls == 0,
    "composite exporter skips unsupported adapters and returns the first match");

  domain::MeshExportSettings inpSettings{
    "abaqus-inp",
    domain::MeshExportFormatVersion{1, 0},
    domain::MeshExportEncoding::Ascii,
    "elsets",
  };
  const auto inpResult = composite.writeStagedMesh(mesh, inpSettings, stagingPath);
  expect(inpResult.status == MeshExportStageStatus::WriteFailed
      && inpResult.diagnostic == "disk full",
    "write failures stop dispatch and propagate cleanly");

  domain::MeshExportSettings unknownSettings{
    "ansys-cdb",
    domain::MeshExportFormatVersion{1, 0},
    domain::MeshExportEncoding::Ascii,
    "elsets",
  };
  const auto unknownResult =
    composite.writeStagedMesh(mesh, unknownSettings, stagingPath);
  expect(unknownResult.status == MeshExportStageStatus::UnsupportedSettings
      && !unknownResult.stagingFileOwned,
    "unmatched formats return UnsupportedSettings without file ownership");

  if (failures == 0)
  {
    std::cout << "All composite mesh exporter tests passed.\n";
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
