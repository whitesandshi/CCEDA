#include "meshing/VtkVtuMeshExporter.h"

#include <QByteArray>
#include <QFile>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtEndian>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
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
  mesh.meshRevision = 7;
  mesh.sourceGeometryRevision = 3;
  mesh.creationTimeUtc = "2026-11-30T00:00:00.000Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15.2";
  mesh.conformity = MeshConformity::Conformal;
  mesh.nodes = {
    {5, 0.0, 0.0, -1.0, mesh.internGeometryId("solid-b/v5")},
    {1, 0.0, 0.0, 0.0, mesh.internGeometryId("solid-a/v1")},
    {2, 1.0, 0.0, 0.0, mesh.internGeometryId("solid-a/v2")},
    {3, 0.0, 1.0, 0.0, mesh.internGeometryId("solid-a/v3")},
    {4, 0.0, 0.0, 1.0, mesh.internGeometryId("solid-a/v4")},
  };
  mesh.elements = {
    {205, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-b"), {1, 3, 2, 5}, 20},
    {101, MeshElementType::Triangle3, mesh.internGeometryId("shared/iface"), {1, 2, 3, 0}, 10},
    {102, MeshElementType::Triangle3, mesh.internGeometryId("solid-a/top"), {1, 2, 4, 0}, 10},
    {105, MeshElementType::Tetrahedron4, mesh.internGeometryId("solid-a"), {1, 2, 3, 4}, 10},
  };
  mesh.regions = {{10, {"solid-a"}}, {20, {"solid-b"}}};
  return mesh;
}

cceda::domain::MeshExportSettings supportedSettings(
  cceda::domain::MeshExportEncoding encoding)
{
  using namespace cceda::domain;

  MeshExportSettings settings;
  settings.formatId = "vtk-vtu";
  settings.formatVersion = MeshExportFormatVersion{1, 0};
  settings.encoding = encoding;
  settings.regionPolicyId = "cell-data";
  settings.namedGroups = {
    {"Silicon Die", MeshNamedGroupKind::Material, {"solid-a"}},
    {"Top Heat Sink", MeshNamedGroupKind::Boundary, {"solid-a/top"}},
    {"Unmatched Group", MeshNamedGroupKind::Material, {"solid-missing"}},
  };
  return settings;
}

std::filesystem::path pathFromQString(const QString& path)
{
  return std::filesystem::path(path.toStdWString());
}

QByteArray readBytes(const QString& path)
{
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
  {
    return {};
  }
  return file.readAll();
}

template <typename T>
std::vector<T> parseAsciiNumbers(const QString& text)
{
  std::vector<T> values;
  std::istringstream stream(text.toStdString());
  if constexpr (std::is_same_v<T, std::uint8_t>)
  {
    unsigned int v = 0;
    while (stream >> v)
    {
      values.push_back(static_cast<std::uint8_t>(v));
    }
  }
  else
  {
    T v{};
    while (stream >> v)
    {
      values.push_back(v);
    }
  }
  return values;
}

template <typename T>
std::vector<T> decodeRawAppendedBlock(
  const QByteArray& rawAppended,
  std::uint64_t offset)
{
  std::vector<T> result;
  if (offset + sizeof(std::uint64_t) > static_cast<std::uint64_t>(rawAppended.size()))
  {
    return result;
  }
  quint64 leByteLen = 0;
  std::memcpy(&leByteLen, rawAppended.constData() + offset, sizeof(leByteLen));
  const std::uint64_t byteLen = qFromLittleEndian(leByteLen);
  if (byteLen % sizeof(T) != 0
    || offset + sizeof(std::uint64_t) + byteLen
      > static_cast<std::uint64_t>(rawAppended.size()))
  {
    return result;
  }
  const std::size_t count = static_cast<std::size_t>(byteLen / sizeof(T));
  result.resize(count);
  const char* payload = rawAppended.constData() + offset + sizeof(std::uint64_t);
  for (std::size_t i = 0; i < count; ++i)
  {
    if constexpr (std::is_same_v<T, double>)
    {
      quint64 leBits = 0;
      std::memcpy(&leBits, payload + i * sizeof(double), sizeof(leBits));
      const std::uint64_t hostBits = qFromLittleEndian(leBits);
      double val = 0.0;
      std::memcpy(&val, &hostBits, sizeof(val));
      result[i] = val;
    }
    else if constexpr (sizeof(T) == 1)
    {
      result[i] = static_cast<T>(payload[i]);
    }
    else
    {
      T raw{};
      std::memcpy(&raw, payload + i * sizeof(T), sizeof(T));
      result[i] = qFromLittleEndian(raw);
    }
  }
  return result;
}
}

int main()
{
  using namespace cceda;
  using application::MeshExportStageStatus;

  QTemporaryDir temporaryDirectory;
  expect(temporaryDirectory.isValid(), "a temporary export directory is available");

  const domain::MeshModel mesh = makeConformalMesh();
  meshing::VtkVtuMeshExporter exporter;

  // 1. ASCII VTU verification via strict XML parsing
  const QString asciiPath = temporaryDirectory.filePath("mesh_ascii.vtu");
  const auto asciiSettings = supportedSettings(domain::MeshExportEncoding::Ascii);
  const auto asciiResult = exporter.writeStagedMesh(
    mesh, asciiSettings, pathFromQString(asciiPath));
  expect(asciiResult.succeeded(), "ASCII VTU export succeeds");

  const QByteArray asciiBytes = readBytes(asciiPath);
  QXmlStreamReader xml(asciiBytes);
  int numPoints = -1;
  int numCells = -1;
  std::map<QString, QString> arrayText;
  while (!xml.atEnd())
  {
    const auto token = xml.readNext();
    if (token == QXmlStreamReader::StartElement)
    {
      if (xml.name() == QLatin1String("Piece"))
      {
        numPoints = xml.attributes().value("NumberOfPoints").toInt();
        numCells = xml.attributes().value("NumberOfCells").toInt();
      }
      else if (xml.name() == QLatin1String("DataArray"))
      {
        const QString name = xml.attributes().value("Name").toString();
        arrayText[name] = xml.readElementText();
      }
    }
  }
  expect(!xml.hasError(), "ASCII VTU is well-formed XML");
  expect(numPoints == 5 && numCells == 4,
    "ASCII VTU reports exact point and cell counts");

  const auto nodeIds = parseAsciiNumbers<std::uint64_t>(arrayText["NodeId"]);
  expect(nodeIds == std::vector<std::uint64_t>({1, 2, 3, 4, 5}),
    "ASCII VTU sorts nodes by ascending MeshNodeId");

  const auto elemIds = parseAsciiNumbers<std::uint64_t>(arrayText["ElementId"]);
  expect(elemIds == std::vector<std::uint64_t>({101, 102, 105, 205}),
    "ASCII VTU sorts cells by ascending MeshElementId");

  const auto regionIds = parseAsciiNumbers<std::uint32_t>(arrayText["RegionId"]);
  expect(regionIds == std::vector<std::uint32_t>({10, 10, 10, 20}),
    "ASCII VTU preserves per-cell RegionId");

  const auto ifaceA = parseAsciiNumbers<std::uint32_t>(arrayText["InterfaceRegionA"]);
  const auto ifaceB = parseAsciiNumbers<std::uint32_t>(arrayText["InterfaceRegionB"]);
  expect(ifaceA == std::vector<std::uint32_t>({10, 0, 0, 0})
      && ifaceB == std::vector<std::uint32_t>({20, 0, 0, 0}),
    "ASCII VTU flags conformal multi-region interface Triangle3 cells");

  const auto matFlags =
    parseAsciiNumbers<std::uint8_t>(arrayText["MaterialGroup_Silicon_Die"]);
  const auto bndFlags =
    parseAsciiNumbers<std::uint8_t>(arrayText["BoundaryGroup_Top_Heat_Sink"]);
  expect(matFlags == std::vector<std::uint8_t>({0, 0, 1, 0}),
    "Material named group flags only matching Tetrahedron4 cells");
  expect(bndFlags == std::vector<std::uint8_t>({0, 1, 0, 0}),
    "Boundary named group flags only matching Triangle3 cells");
  expect(arrayText.count("MaterialGroup_Unmatched_Group") == 0,
    "unmatched named groups are omitted cleanly");

  const auto types = parseAsciiNumbers<std::uint8_t>(arrayText["types"]);
  const auto offsets = parseAsciiNumbers<std::int64_t>(arrayText["offsets"]);
  const auto conn = parseAsciiNumbers<std::int64_t>(arrayText["connectivity"]);
  expect(types == std::vector<std::uint8_t>({5, 5, 10, 10}),
    "VTK cell types map Triangle3->5 and Tetrahedron4->10");
  expect(offsets == std::vector<std::int64_t>({3, 6, 10, 14}),
    "VTK cell offsets accumulate node counts accurately");
  expect(conn == std::vector<std::int64_t>({0, 1, 2, 0, 1, 3, 0, 1, 2, 3, 0, 2, 1, 4}),
    "VTK connectivity maps neutral node IDs to 0-based sorted point indices");

  // Determinism check
  const QString asciiRepeat = temporaryDirectory.filePath("mesh_ascii_repeat.vtu");
  expect(exporter.writeStagedMesh(mesh, asciiSettings, pathFromQString(asciiRepeat)).succeeded()
      && readBytes(asciiRepeat) == asciiBytes,
    "ASCII VTU export is byte-for-byte deterministic");

  // 2. Binary Raw Appended VTU verification
  const QString binPath = temporaryDirectory.filePath("mesh_binary.vtu");
  const auto binSettings = supportedSettings(domain::MeshExportEncoding::Binary);
  const auto binResult = exporter.writeStagedMesh(
    mesh, binSettings, pathFromQString(binPath));
  expect(binResult.succeeded(), "Binary VTU export succeeds");

  const QByteArray binBytes = readBytes(binPath);
  const QByteArray appendedMarker = "<AppendedData encoding=\"raw\">\n_";
  const int markerPos = binBytes.indexOf(appendedMarker);
  const int endAppendedPos = binBytes.indexOf("\n  </AppendedData>");
  expect(markerPos > 0 && endAppendedPos > markerPos,
    "Binary VTU contains raw AppendedData section");

  if (markerPos > 0 && endAppendedPos > markerPos)
  {
    const QByteArray xmlPrefix = binBytes.left(markerPos) + "</VTKFile>";
    QXmlStreamReader binXml(xmlPrefix);
    std::map<QString, std::uint64_t> offsetsByName;
    while (!binXml.atEnd())
    {
      if (binXml.readNext() == QXmlStreamReader::StartElement
        && binXml.name() == QLatin1String("DataArray")
        && binXml.attributes().value("format") == QLatin1String("appended"))
      {
        offsetsByName[binXml.attributes().value("Name").toString()] =
          binXml.attributes().value("offset").toULongLong();
      }
    }
    expect(!binXml.hasError(), "Binary VTU XML header is well-formed");

    const QByteArray rawData = binBytes.mid(
      markerPos + appendedMarker.size(),
      endAppendedPos - (markerPos + appendedMarker.size()));

    expect(decodeRawAppendedBlock<std::uint64_t>(rawData, offsetsByName["NodeId"])
        == nodeIds,
      "Binary VTU NodeId block matches ASCII");
    expect(decodeRawAppendedBlock<std::uint64_t>(rawData, offsetsByName["ElementId"])
        == elemIds,
      "Binary VTU ElementId block matches ASCII");
    expect(decodeRawAppendedBlock<std::uint32_t>(rawData, offsetsByName["RegionId"])
        == regionIds,
      "Binary VTU RegionId block matches ASCII");
    expect(decodeRawAppendedBlock<std::uint8_t>(
        rawData, offsetsByName["MaterialGroup_Silicon_Die"]) == matFlags,
      "Binary VTU Material named group block matches ASCII");
    expect(decodeRawAppendedBlock<std::uint8_t>(
        rawData, offsetsByName["BoundaryGroup_Top_Heat_Sink"]) == bndFlags,
      "Binary VTU Boundary named group block matches ASCII");
    expect(decodeRawAppendedBlock<std::int64_t>(rawData, offsetsByName["connectivity"])
        == conn,
      "Binary VTU connectivity block matches ASCII");
    expect(decodeRawAppendedBlock<std::int64_t>(rawData, offsetsByName["offsets"])
        == offsets,
      "Binary VTU offsets block matches ASCII");
    expect(decodeRawAppendedBlock<std::uint8_t>(rawData, offsetsByName["types"])
        == types,
      "Binary VTU types block matches ASCII");

    const auto decodedPts =
      decodeRawAppendedBlock<double>(rawData, offsetsByName["Points"]);
    expect(decodedPts.size() == 15
        && std::fabs(decodedPts[3] - 1.0) < 1e-12
        && std::fabs(decodedPts[14] - (-1.0)) < 1e-12,
      "Binary VTU Float64 Points coordinates decode accurately");
  }

  // Determinism check for binary
  const QString binRepeat = temporaryDirectory.filePath("mesh_binary_repeat.vtu");
  expect(exporter.writeStagedMesh(mesh, binSettings, pathFromQString(binRepeat)).succeeded()
      && readBytes(binRepeat) == binBytes,
    "Binary VTU export is byte-for-byte deterministic");

  // 3. Exclusive create & unsupported settings checks
  const auto collisionResult = exporter.writeStagedMesh(
    mesh, asciiSettings, pathFromQString(asciiPath));
  expect(collisionResult.status == MeshExportStageStatus::WriteFailed
      && !collisionResult.stagingFileOwned
      && readBytes(asciiPath) == asciiBytes,
    "pre-existing staging path is rejected without truncating or claiming ownership");

  auto unsupported = asciiSettings;
  unsupported.formatId = "gmsh-msh";
  const QString badFmtPath = temporaryDirectory.filePath("bad_fmt.vtu");
  expect(exporter.writeStagedMesh(mesh, unsupported, pathFromQString(badFmtPath)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(badFmtPath),
    "unsupported formatId returns UnsupportedSettings without creating a file");

  unsupported = asciiSettings;
  unsupported.regionPolicyId = "physical-groups";
  const QString badPolicyPath = temporaryDirectory.filePath("bad_policy.vtu");
  expect(exporter.writeStagedMesh(mesh, unsupported, pathFromQString(badPolicyPath)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(badPolicyPath),
    "unsupported regionPolicyId returns UnsupportedSettings without creating a file");

  unsupported = asciiSettings;
  unsupported.formatVersion = domain::MeshExportFormatVersion{2, 0};
  const QString badVerPath = temporaryDirectory.filePath("bad_ver.vtu");
  expect(exporter.writeStagedMesh(mesh, unsupported, pathFromQString(badVerPath)).status
      == MeshExportStageStatus::UnsupportedSettings
      && !QFile::exists(badVerPath),
    "unsupported version returns UnsupportedSettings without creating a file");

  if (failures == 0)
  {
    std::cout << "All VTK VTU mesh exporter tests passed.\n";
  }
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
