#include "meshing/GmshMsh41MeshExporter.h"
#include "meshing/GmshMsh41Reader.h"

#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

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
  mesh.meshRevision = 9;
  mesh.sourceGeometryRevision = 5;
  mesh.creationTimeUtc = "2026-07-28T00:00:00.000Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15.2";
  mesh.conformity = MeshConformity::NonConformal;
  mesh.nodes = {
    {1, 0.0, 0.0, 0.0, mesh.internGeometryId("solid-a/vertex-1")},
    {2, 1.0, 0.0, 0.0, mesh.internGeometryId("solid-a/vertex-2")},
    {3, 0.0, 1.0, 0.0, mesh.internGeometryId("solid-a/vertex-3")},
    {4, 0.0, 0.0, 1.0, mesh.internGeometryId("solid-a/vertex-4")},
    {11, 2.0, 0.0, 0.0, mesh.internGeometryId("solid-b/vertex-1")},
    {12, 3.0, 0.0, 0.0, mesh.internGeometryId("solid-b/vertex-2")},
    {13, 2.0, 1.0, 0.0, mesh.internGeometryId("solid-b/vertex-3")},
    {14, 2.0, 0.0, 1.0, mesh.internGeometryId("solid-b/vertex-4")},
  };
  mesh.elements = {
    {101, MeshElementType::Triangle3, mesh.internGeometryId("solid-a/face-1"), {1, 3, 2, 0}, 10},
    {102, MeshElementType::Triangle3, mesh.internGeometryId("solid-a/face-2"), {1, 2, 4, 0}, 10},
    {103, MeshElementType::Triangle3, mesh.internGeometryId("solid-a/face-3"), {2, 3, 4, 0}, 10},
    {104, MeshElementType::Triangle3, mesh.internGeometryId("solid-a/face-4"), {3, 1, 4, 0}, 10},
    {105, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-a"), {1, 2, 3, 4}, 10},
    {201, MeshElementType::Triangle3, mesh.internGeometryId("solid-b/face-1"), {11, 13, 12, 0}, 20},
    {202, MeshElementType::Triangle3, mesh.internGeometryId("solid-b/face-2"), {11, 12, 14, 0}, 20},
    {203, MeshElementType::Triangle3, mesh.internGeometryId("solid-b/face-3"), {12, 13, 14, 0}, 20},
    {204, MeshElementType::Triangle3, mesh.internGeometryId("solid-b/face-4"), {13, 11, 14, 0}, 20},
    {205, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-b"), {11, 12, 13, 14}, 20},
  };
  mesh.regions = {{10, {"solid-a"}}, {20, {"solid-b"}}};
  return mesh;
}

cceda::domain::MeshExportSettings supportedSettings()
{
  using namespace cceda::domain;

  MeshExportSettings settings;
  settings.formatId = "gmsh-msh";
  settings.formatVersion = MeshExportFormatVersion{4, 1};
  settings.encoding = MeshExportEncoding::Ascii;
  settings.regionPolicyId = "physical-groups";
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

cceda::meshing::GmshMeshMapping expectedMapping()
{
  using namespace cceda;

  meshing::GmshMeshMapping mapping;
  mapping.entities = {
    {2, 1, 10, "solid-a/face-1"},
    {2, 2, 10, "solid-a/face-2"},
    {2, 3, 10, "solid-a/face-3"},
    {2, 4, 10, "solid-a/face-4"},
    {2, 5, 20, "solid-b/face-1"},
    {2, 6, 20, "solid-b/face-2"},
    {2, 7, 20, "solid-b/face-3"},
    {2, 8, 20, "solid-b/face-4"},
    {3, 1, 10, "solid-a"},
    {3, 2, 20, "solid-b"},
  };
  mapping.regions = {{10, {"solid-a"}}, {20, {"solid-b"}}};
  return mapping;
}
}

int main(int argc, char* argv[])
{
  using namespace cceda;
  using application::MeshExportStageStatus;

  if (argc != 2)
  {
    std::cerr << "Expected the configured Gmsh executable path.\n";
    return EXIT_FAILURE;
  }

  QTemporaryDir temporaryDirectory;
  expect(temporaryDirectory.isValid(), "a temporary export directory is available");

  const domain::MeshModel mesh = makeCommittedMesh();
  const domain::MeshExportSettings settings = supportedSettings();
  meshing::GmshMsh41MeshExporter exporter;
  const QString stagingFile = temporaryDirectory.filePath("mesh.stage.msh");
  const auto result = exporter.writeStagedMesh(
    mesh, settings, pathFromQString(stagingFile));
  expect(result.succeeded(), "supported settings write a staged MSH file");

  const std::string contents = readFile(stagingFile);
  expect(contents.find("$MeshFormat\n4.1 0 8\n") != std::string::npos,
    "the staged file declares ASCII MSH 4.1");
  expect(contents.find("2 10 \"region-10-surface\"") != std::string::npos
      && contents.find("3 20 \"region-20-volume\"") != std::string::npos,
    "stable region IDs become dimensioned Physical Groups");
  expect(contents.find("2 21 \"surface-solid-a/face-1\"") != std::string::npos
      && contents.find("2 24 \"surface-solid-a/face-4\"") != std::string::npos
      && contents.find("2 25 \"surface-solid-b/face-1\"") != std::string::npos
      && contents.find("2 28 \"surface-solid-b/face-4\"") != std::string::npos,
    "source CAD Face associations become deterministic 2D Surface Physical Groups");
  expect(contents.find("101 1 3 2") != std::string::npos
      && contents.find("205 11 12 13 14") != std::string::npos,
    "neutral element and node IDs are preserved as MSH tags");
  expect(contents.find("$Nodes\n2 8 1 14\n3 1 0 4\n1\n2\n3\n4\n")
      != std::string::npos
      && contents.find("3 2 0 4\n11\n12\n13\n14\n") != std::string::npos,
    "nodes are classified by their actual volume entity");

  const QString repeatFile = temporaryDirectory.filePath("repeat.stage.msh");
  expect(exporter.writeStagedMesh(
      mesh, settings, pathFromQString(repeatFile)).succeeded()
      && readFile(repeatFile) == contents,
    "the same neutral mesh produces deterministic staged bytes");

  std::istringstream input(contents);
  const meshing::GmshMsh41ReadResult decoded = meshing::readGmshMsh41(
    input,
    {mesh.sourceGeometryRevision, mesh.creationTimeUtc, mesh.backendVersion,
      mesh.conformity},
    expectedMapping(),
    {1024 * 1024, 4096, 100, 100, 100});
  expect(decoded.succeeded()
      && decoded.mesh->nodes.size() == mesh.nodes.size()
      && decoded.mesh->elements.size() == mesh.elements.size()
      && decoded.mesh->regions.size() == mesh.regions.size(),
    "the existing bounded reader recovers all exported neutral mesh counts");

  QProcess gmsh;
  gmsh.start(QString::fromLocal8Bit(argv[1]), {stagingFile, "-check"});
  expect(gmsh.waitForStarted(5000) && gmsh.waitForFinished(15000)
      && gmsh.exitStatus() == QProcess::NormalExit && gmsh.exitCode() == 0,
    "the configured Gmsh executable accepts the staged file");

  const QString existingFile = temporaryDirectory.filePath("existing.stage.msh");
  QFile existing(existingFile);
  expect(existing.open(QIODevice::WriteOnly) && existing.write("sentinel") == 8,
    "the overwrite sentinel is created");
  existing.close();
  expect(exporter.writeStagedMesh(
      mesh, settings, pathFromQString(existingFile)).status
      == MeshExportStageStatus::WriteFailed
      && readFile(existingFile) == "sentinel",
    "an existing staging file is rejected without truncation");

  // Binary MSH 4.1 export and Gmsh readback verification
  {
    domain::MeshExportSettings binarySettings = settings;
    binarySettings.encoding = domain::MeshExportEncoding::Binary;
    const QString binaryFile = temporaryDirectory.filePath("binary.stage.msh");
    const auto binaryResult = exporter.writeStagedMesh(
      mesh, binarySettings, pathFromQString(binaryFile));
    expect(binaryResult.succeeded() && binaryResult.stagingFileOwned,
      "binary MSH 4.1 settings write a staged file");

    const std::string binaryBytes = readFile(binaryFile);
    expect(binaryBytes.find("$MeshFormat\n4.1 1 8\n") == 0
        && binaryBytes.find("2 10 \"region-10-surface\"") != std::string::npos
        && binaryBytes.find("3 20 \"region-20-volume\"") != std::string::npos,
      "binary MSH 4.1 header and ASCII physical names are present");

    const QString repeatBinaryFile = temporaryDirectory.filePath("binary.repeat.msh");
    expect(exporter.writeStagedMesh(
        mesh, binarySettings, pathFromQString(repeatBinaryFile)).succeeded()
        && readFile(repeatBinaryFile) == binaryBytes,
      "binary MSH 4.1 output is byte-for-byte deterministic");

    QProcess gmshBinaryCheck;
    gmshBinaryCheck.start(QString::fromLocal8Bit(argv[1]), {binaryFile, "-check"});
    expect(gmshBinaryCheck.waitForStarted(5000) && gmshBinaryCheck.waitForFinished(15000)
        && gmshBinaryCheck.exitStatus() == QProcess::NormalExit
        && gmshBinaryCheck.exitCode() == 0,
      "the configured Gmsh executable validates the binary MSH 4.1 file");

    const QString convertedAscii = temporaryDirectory.filePath("binary_roundtrip.msh");
    QProcess gmshConvert;
    gmshConvert.start(QString::fromLocal8Bit(argv[1]),
      {binaryFile, "-format", "msh41", "-string", "Mesh.Binary=0;", "-o", convertedAscii, "-save"});
    expect(gmshConvert.waitForStarted(5000) && gmshConvert.waitForFinished(15000)
        && gmshConvert.exitStatus() == QProcess::NormalExit
        && gmshConvert.exitCode() == 0,
      "Gmsh converts the binary MSH 4.1 file back to ASCII MSH 4.1");
    const std::string convertedContents = readFile(convertedAscii);
    std::istringstream binaryRoundtripStream(convertedContents);
    const meshing::GmshMsh41ReadResult binaryDecoded = meshing::readGmshMsh41(
      binaryRoundtripStream,
      {mesh.sourceGeometryRevision, mesh.creationTimeUtc, mesh.backendVersion,
        mesh.conformity},
      expectedMapping(),
      {1024 * 1024, 4096, 100, 100, 100});
    expect(binaryDecoded.succeeded()
        && binaryDecoded.mesh->nodes.size() == mesh.nodes.size()
        && binaryDecoded.mesh->elements.size() == mesh.elements.size()
        && binaryDecoded.mesh->regions.size() == mesh.regions.size()
        && convertedContents.find("2 10 \"region-10-surface\"") != std::string::npos
        && convertedContents.find("3 20 \"region-20-volume\"") != std::string::npos
        && convertedContents.find("2 21 \"surface-solid-a/face-1\"") != std::string::npos
        && convertedContents.find("2 28 \"surface-solid-b/face-4\"") != std::string::npos,
      "Gmsh roundtrip preserves nodes, elements, region and face surface physical groups from binary MSH 4.1");
  }

  // Conformal multi-region mesh emits both Face-level and interface 2D Physical Groups.
  {
    using namespace cceda::domain;
    MeshModel conformal;
    conformal.meshRevision = 3;
    conformal.sourceGeometryRevision = 2;
    conformal.creationTimeUtc = "2026-11-28T00:00:00.000Z";
    conformal.backendId = "gmsh";
    conformal.backendVersion = "4.15.2";
    conformal.conformity = MeshConformity::Conformal;
    // Two tetrahedra sharing the interface triangle (1, 2, 3) on z = 0.
    conformal.nodes = {
      {1, 0.0, 0.0, 0.0, NoMeshGeometryId},
      {2, 1.0, 0.0, 0.0, NoMeshGeometryId},
      {3, 0.0, 1.0, 0.0, NoMeshGeometryId},
      {4, 0.0, 0.0, 1.0, NoMeshGeometryId},
      {5, 0.0, 0.0, -1.0, NoMeshGeometryId},
    };
    conformal.elements = {
      {101, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-1/face-iface"), {1, 2, 3, 0}, 1},
      {102, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-1/face-top-1"), {1, 2, 4, 0}, 1},
      {103, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-1/face-top-2"), {2, 3, 4, 0}, 1},
      {104, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-1/face-top-3"), {3, 1, 4, 0}, 1},
      {201, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-2/face-bot-1"), {1, 3, 5, 0}, 2},
      {202, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-2/face-bot-2"), {3, 2, 5, 0}, 2},
      {203, MeshElementType::Triangle3, conformal.internGeometryId("r2/solid-2/face-bot-3"), {2, 1, 5, 0}, 2},
      {301, MeshElementType::Tetrahedron4, conformal.internGeometryId("r2/solid-1"), {1, 2, 3, 4}, 1},
      {302, MeshElementType::Tetrahedron4, conformal.internGeometryId("r2/solid-2"), {1, 3, 2, 5}, 2},
    };
    conformal.regions = {{1, {"r2/solid-1"}}, {2, {"r2/solid-2"}}};

    const QString conformalAscii = temporaryDirectory.filePath("conformal.stage.msh");
    expect(exporter.writeStagedMesh(
        conformal, settings, pathFromQString(conformalAscii)).succeeded(),
      "conformal multi-region mesh exports to ASCII MSH 4.1");
    const std::string confText = readFile(conformalAscii);
    expect(confText.find("\"surface-r2/solid-1/face-iface\"") != std::string::npos
        && confText.find("\"surface-r2/solid-2/face-bot-1\"") != std::string::npos
        && confText.find("\"interface-1-2\"") != std::string::npos,
      "conformal ASCII MSH 4.1 emits deterministic Face and interface-1-2 2D Physical Groups");

    QProcess gmshConfAscii;
    gmshConfAscii.start(QString::fromLocal8Bit(argv[1]), {conformalAscii, "-check"});
    expect(gmshConfAscii.waitForStarted(5000) && gmshConfAscii.waitForFinished(15000)
        && gmshConfAscii.exitStatus() == QProcess::NormalExit
        && gmshConfAscii.exitCode() == 0,
      "Gmsh accepts the conformal ASCII MSH 4.1 file with face and interface Physical Groups");

    domain::MeshExportSettings binarySettings = settings;
    binarySettings.encoding = domain::MeshExportEncoding::Binary;
    const QString conformalBinary = temporaryDirectory.filePath("conformal.binary.msh");
    expect(exporter.writeStagedMesh(
        conformal, binarySettings, pathFromQString(conformalBinary)).succeeded(),
      "conformal multi-region mesh exports to Binary MSH 4.1");
    QProcess gmshConfBinary;
    gmshConfBinary.start(QString::fromLocal8Bit(argv[1]), {conformalBinary, "-check"});
    expect(gmshConfBinary.waitForStarted(5000) && gmshConfBinary.waitForFinished(15000)
        && gmshConfBinary.exitStatus() == QProcess::NormalExit
        && gmshConfBinary.exitCode() == 0,
      "Gmsh accepts the conformal Binary MSH 4.1 file with face and interface Physical Groups");

    // User-named Material (3D) and Boundary (2D) Physical Groups.
    domain::MeshExportSettings namedSettings = settings;
    namedSettings.namedGroups = {
      {"Copper_Die", MeshNamedGroupKind::Material, {"r2/solid-1"}},
      {"Heater_Top", MeshNamedGroupKind::Boundary, {"r2/solid-1/face-top-1", "r2/solid-1/face-top-2"}},
    };
    const QString namedAscii = temporaryDirectory.filePath("named.stage.msh");
    expect(exporter.writeStagedMesh(
        conformal, namedSettings, pathFromQString(namedAscii)).succeeded(),
      "named material and boundary groups export to ASCII MSH 4.1");
    const std::string namedText = readFile(namedAscii);
    expect(namedText.find("\"Copper_Die\"") != std::string::npos
        && namedText.find("\"Heater_Top\"") != std::string::npos,
      "ASCII MSH 4.1 emits user-named Material and Boundary PhysicalNames");

    QProcess gmshNamedAscii;
    gmshNamedAscii.start(QString::fromLocal8Bit(argv[1]), {namedAscii, "-check"});
    expect(gmshNamedAscii.waitForStarted(5000) && gmshNamedAscii.waitForFinished(15000)
        && gmshNamedAscii.exitStatus() == QProcess::NormalExit
        && gmshNamedAscii.exitCode() == 0,
      "Gmsh accepts ASCII MSH 4.1 with user-named Material and Boundary Physical Groups");

    domain::MeshExportSettings namedBinarySettings = namedSettings;
    namedBinarySettings.encoding = domain::MeshExportEncoding::Binary;
    const QString namedBinary = temporaryDirectory.filePath("named.binary.msh");
    expect(exporter.writeStagedMesh(
        conformal, namedBinarySettings, pathFromQString(namedBinary)).succeeded(),
      "named material and boundary groups export to Binary MSH 4.1");
    QProcess gmshNamedBinary;
    gmshNamedBinary.start(QString::fromLocal8Bit(argv[1]), {namedBinary, "-check"});
    expect(gmshNamedBinary.waitForStarted(5000) && gmshNamedBinary.waitForFinished(15000)
        && gmshNamedBinary.exitStatus() == QProcess::NormalExit
        && gmshNamedBinary.exitCode() == 0,
      "Gmsh accepts Binary MSH 4.1 with user-named Material and Boundary Physical Groups");
  }

  domain::MeshExportSettings unsupported = settings;
  unsupported.formatId = "vtk-vtu";
  const QString wrongFormatFile = temporaryDirectory.filePath("wrong-format.stage");
  expect(exporter.writeStagedMesh(
      mesh, unsupported, pathFromQString(wrongFormatFile)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(wrongFormatFile),
    "a non-gmsh-msh format ID is rejected without creating a staging file");

  unsupported = settings;
  unsupported.formatVersion = domain::MeshExportFormatVersion{4, 0};
  expect(exporter.writeStagedMesh(
      mesh, unsupported,
      pathFromQString(temporaryDirectory.filePath("msh40.stage"))).status
      == MeshExportStageStatus::UnsupportedSettings,
    "a non-4.1 version is not silently upgraded");

  unsupported = settings;
  unsupported.regionPolicyId = "element-data";
  expect(exporter.writeStagedMesh(
      mesh, unsupported,
      pathFromQString(temporaryDirectory.filePath("policy.stage"))).status
      == MeshExportStageStatus::UnsupportedSettings,
    "an unknown region policy is not interpreted by the adapter");

  domain::MeshModel workerMesh = mesh;
  workerMesh.meshRevision = 0;
  const QString invalidFile = temporaryDirectory.filePath("worker.stage");
  expect(exporter.writeStagedMesh(
      workerMesh, settings, pathFromQString(invalidFile)).status
      == MeshExportStageStatus::InvalidRequest
      && !QFile::exists(invalidFile),
    "an uncommitted Worker mesh cannot create an export file");

  domain::MeshModel oversizedRegion = mesh;
  const domain::MeshRegionId unrepresentableRegion =
    static_cast<domain::MeshRegionId>(std::numeric_limits<int>::max()) + 1;
  oversizedRegion.regions.front().id = unrepresentableRegion;
  for (domain::MeshElement& element : oversizedRegion.elements)
  {
    if (element.regionId == 10)
    {
      element.regionId = unrepresentableRegion;
    }
  }
  const QString oversizedRegionFile =
    temporaryDirectory.filePath("oversized-region.stage");
  expect(exporter.writeStagedMesh(
      oversizedRegion, settings, pathFromQString(oversizedRegionFile)).status
      == MeshExportStageStatus::InvalidRequest
      && !QFile::exists(oversizedRegionFile),
    "an unrepresentable Physical Group tag is rejected before file creation");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
