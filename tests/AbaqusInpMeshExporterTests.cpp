#include "meshing/AbaqusInpMeshExporter.h"

#include <QFile>
#include <QTemporaryDir>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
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

cceda::domain::MeshModel makeConformalMesh()
{
  using namespace cceda::domain;

  MeshModel mesh;
  mesh.meshRevision = 4;
  mesh.sourceGeometryRevision = 2;
  mesh.creationTimeUtc = "2026-11-30T00:00:00.000Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15.2";
  mesh.conformity = MeshConformity::Conformal;
  mesh.nodes = {
    {1, 0.0, 0.0, 0.0, mesh.internGeometryId("solid-a/v1")},
    {2, 1.0, 0.0, 0.0, mesh.internGeometryId("solid-a/v2")},
    {3, 0.0, 1.0, 0.0, mesh.internGeometryId("solid-a/v3")},
    {4, 0.0, 0.0, 1.0, mesh.internGeometryId("solid-a/v4")},
    {5, 0.0, 0.0, -1.0, mesh.internGeometryId("solid-b/v5")},
  };
  mesh.elements = {
    {101, MeshElementType::Triangle3, mesh.internGeometryId("shared/iface"), {1, 2, 3, 0}, 10},
    {102, MeshElementType::Triangle3, mesh.internGeometryId("solid-a/top"), {1, 2, 4, 0}, 10},
    {105, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-a"), {1, 2, 3, 4}, 10},
    {205, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-b"), {1, 3, 2, 5}, 20},
  };
  mesh.regions = {{10, {"solid-a"}}, {20, {"solid-b"}}};
  return mesh;
}

cceda::domain::MeshExportSettings supportedSettings()
{
  using namespace cceda::domain;

  MeshExportSettings settings;
  settings.formatId = "abaqus-inp";
  settings.formatVersion = MeshExportFormatVersion{1, 0};
  settings.encoding = MeshExportEncoding::Ascii;
  settings.regionPolicyId = "elsets";
  settings.namedGroups = {
    {"Silicon Die", MeshNamedGroupKind::Material, {"solid-a"}},
    {"1st Copper Pad", MeshNamedGroupKind::Boundary, {"solid-a/top"}},
    {"silicon-die", MeshNamedGroupKind::Material, {"solid-b"}},
  };
  return settings;
}

std::filesystem::path pathFromQString(const QString& path)
{
  return std::filesystem::path(path.toStdWString());
}

std::string readFile(const QString& path)
{
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
  {
    return {};
  }
  return file.readAll().toStdString();
}
}

int main()
{
  using namespace cceda;
  using application::MeshExportStageStatus;

  QTemporaryDir temporaryDirectory;
  expect(temporaryDirectory.isValid(), "a temporary export directory is available");

  const domain::MeshModel mesh = makeConformalMesh();
  const domain::MeshExportSettings settings = supportedSettings();
  meshing::AbaqusInpMeshExporter exporter;

  const QString stagingFile = temporaryDirectory.filePath("mesh.stage.inp");
  const auto result = exporter.writeStagedMesh(
    mesh, settings, pathFromQString(stagingFile));
  expect(result.succeeded(), "supported settings write a staged Abaqus INP deck");

  const std::string contents = readFile(stagingFile);
  expect(contents.find("*HEADING\n") == 0,
    "INP deck starts with *HEADING");
  expect(contents.find("*NODE, NSET=NALL\n1, 0, 0, 0\n") != std::string::npos
      && contents.find("5, 0, 0, -1\n") != std::string::npos,
    "nodes are emitted in deterministic ascending ID order");
  expect(contents.find("*ELEMENT, TYPE=S3, ELSET=REGION_10_SURFACE\n101, 1, 2, 3\n102, 1, 2, 4\n")
      != std::string::npos,
    "Triangle3 elements emit as S3 elements under REGION_<id>_SURFACE");
  expect(contents.find("*ELEMENT, TYPE=C3D4, ELSET=REGION_10_VOLUME\n105, 1, 2, 3, 4\n")
      != std::string::npos
      && contents.find("*ELEMENT, TYPE=C3D4, ELSET=REGION_20_VOLUME\n205, 1, 3, 2, 5\n")
      != std::string::npos,
    "Tetrahedron4 elements emit as C3D4 elements under REGION_<id>_VOLUME");
  expect(contents.find("*ELSET, ELSET=SURFACE_solid_a_top\n102\n") != std::string::npos,
    "distinct CAD Face associations emit deterministic SURFACE_* ELSETs");
  expect(contents.find("*ELSET, ELSET=INTERFACE_10_20\n101\n") != std::string::npos,
    "conformal multi-region interfaces emit INTERFACE_<A>_<B> ELSETs");
  expect(contents.find("*ELSET, ELSET=Silicon_Die\n105\n") != std::string::npos,
    "Material named group emits a sanitized ELSET");
  expect(contents.find("*ELSET, ELSET=silicon_die_2\n205\n") != std::string::npos,
    "case-insensitive sanitized ELSET collisions are deduplicated deterministically");
  expect(contents.find("*ELSET, ELSET=G_1st_Copper_Pad\n102\n") != std::string::npos
      && contents.find("*NSET, NSET=G_1st_Copper_Pad_NODES\n1, 2, 4\n") != std::string::npos,
    "Boundary named group prefixes leading digits and emits both ELSET and *_NODES NSET");

  // Determinism check
  const QString repeatFile = temporaryDirectory.filePath("repeat.stage.inp");
  expect(exporter.writeStagedMesh(mesh, settings, pathFromQString(repeatFile)).succeeded()
      && readFile(repeatFile) == contents,
    "Abaqus INP export is byte-for-byte deterministic");

  // Verify 16-ID line wrapping in *ELSET / *NSET
  domain::MeshModel manyElemMesh = mesh;
  for (int i = 0; i < 20; ++i)
  {
    manyElemMesh.elements.push_back({
      static_cast<domain::MeshElementId>(300 + i),
      domain::MeshElementType::Triangle3,
      manyElemMesh.internGeometryId("solid-a/top"),
      {1, 2, 4, 0},
      10,
    });
  }
  const QString wrapFile = temporaryDirectory.filePath("wrap.stage.inp");
  expect(exporter.writeStagedMesh(manyElemMesh, settings, pathFromQString(wrapFile)).succeeded(),
    "INP export handles >16 elements in an ELSET");
  const std::string wrapContents = readFile(wrapFile);
  std::istringstream wrapLines(wrapContents);
  std::string line;
  bool foundElset = false;
  bool checkedLines = false;
  while (std::getline(wrapLines, line))
  {
    if (line == "*ELSET, ELSET=G_1st_Copper_Pad")
    {
      foundElset = true;
      std::string firstRow;
      std::string secondRow;
      if (std::getline(wrapLines, firstRow) && std::getline(wrapLines, secondRow))
      {
        const auto commasFirst =
          std::count(firstRow.begin(), firstRow.end(), ',');
        const auto commasSecond =
          std::count(secondRow.begin(), secondRow.end(), ',');
        checkedLines = (commasFirst == 15) && (commasSecond == 4);
      }
      break;
    }
  }
  expect(foundElset && checkedLines,
    "ELSET IDs wrap strictly at 16 entries per line");

  // Pre-existing staging file protection
  const auto collision = exporter.writeStagedMesh(
    mesh, settings, pathFromQString(stagingFile));
  expect(collision.status == MeshExportStageStatus::WriteFailed
      && !collision.stagingFileOwned
      && readFile(stagingFile) == contents,
    "pre-existing staging path is never overwritten or claimed");

  // Unsupported settings checks
  auto unsupported = settings;
  unsupported.encoding = domain::MeshExportEncoding::Binary;
  const QString binPath = temporaryDirectory.filePath("binary.stage.inp");
  expect(exporter.writeStagedMesh(mesh, unsupported, pathFromQString(binPath)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(binPath),
    "Binary encoding is rejected for Abaqus INP without creating a file");

  unsupported = settings;
  unsupported.formatId = "gmsh-msh";
  const QString badFmt = temporaryDirectory.filePath("badfmt.stage.inp");
  expect(exporter.writeStagedMesh(mesh, unsupported, pathFromQString(badFmt)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(badFmt),
    "wrong formatId returns UnsupportedSettings");

  unsupported = settings;
  unsupported.regionPolicyId = "physical-groups";
  const QString badPolicy = temporaryDirectory.filePath("badpolicy.stage.inp");
  expect(exporter.writeStagedMesh(mesh, unsupported, pathFromQString(badPolicy)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(badPolicy),
    "wrong regionPolicyId returns UnsupportedSettings");

  if (failures == 0)
  {
    std::cout << "All Abaqus INP mesh exporter tests passed.\n";
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
