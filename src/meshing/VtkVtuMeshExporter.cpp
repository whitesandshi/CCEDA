#include "VtkVtuMeshExporter.h"

#include "MeshExportHelpers.h"

#include <QByteArray>
#include <QFile>
#include <QLocale>
#include <QStringConverter>
#include <QTextStream>
#include <QtEndian>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::meshing
{
namespace
{
constexpr std::uint8_t VtkTriangleCellType = 5;
constexpr std::uint8_t VtkTetraCellType = 10;
constexpr std::size_t BinaryChunkBytes = 64 * 1024;

[[nodiscard]] constexpr std::size_t elementNodeCount(
  domain::MeshElementType type) noexcept
{
  return type == domain::MeshElementType::Triangle3 ? 3U : 4U;
}

struct NamedGroupMembership
{
  std::string arrayName;
  std::vector<std::uint8_t> cellFlags;
};

struct VtuExportPlan
{
  std::vector<const domain::MeshNode*> nodes;
  std::vector<const domain::MeshElement*> elements;
  std::unordered_map<domain::MeshNodeId, std::int64_t> nodeIndexById;
  std::unordered_map<const domain::MeshElement*, detail::RegionPair>
    conformalInterfaceByTri;
  std::vector<NamedGroupMembership> namedGroupArrays;
  std::uint64_t totalConnectivityEntries = 0;
  bool hasConformalInterfaces = false;
};

[[nodiscard]] bool supports(const domain::MeshExportSettings& settings) noexcept
{
  return settings.formatId == "vtk-vtu"
    && settings.formatVersion.has_value()
    && settings.formatVersion->major == 1
    && settings.formatVersion->minor == 0
    && (settings.encoding == domain::MeshExportEncoding::Ascii
      || settings.encoding == domain::MeshExportEncoding::Binary)
    && settings.regionPolicyId == "cell-data";
}

[[nodiscard]] std::string sanitizeVtkArrayName(
  std::string_view prefix,
  std::string_view rawName,
  std::unordered_set<std::string>& usedNames)
{
  std::string base(prefix);
  base.reserve(prefix.size() + rawName.size());
  for (const unsigned char ch : rawName)
  {
    if ((ch >= 'A' && ch <= 'Z')
      || (ch >= 'a' && ch <= 'z')
      || (ch >= '0' && ch <= '9')
      || ch == '_' || ch == '-')
    {
      base.push_back(static_cast<char>(ch));
    }
    else
    {
      base.push_back('_');
    }
  }
  if (usedNames.insert(base).second)
  {
    return base;
  }
  for (std::size_t suffix = 2;; ++suffix)
  {
    std::string candidate = base + "_" + std::to_string(suffix);
    if (usedNames.insert(candidate).second)
    {
      return candidate;
    }
  }
}

[[nodiscard]] VtuExportPlan makePlan(
  const domain::MeshModel& mesh,
  const std::vector<domain::MeshNamedGroup>& namedGroups)
{
  VtuExportPlan plan;

  if (mesh.nodes.size()
    > static_cast<std::size_t>((std::numeric_limits<std::int64_t>::max)()))
  {
    throw std::range_error("node count exceeds VTU Int64 index range");
  }

  plan.nodes.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    plan.nodes.push_back(&node);
  }
  std::sort(plan.nodes.begin(), plan.nodes.end(),
    [](const domain::MeshNode* left, const domain::MeshNode* right)
    {
      return left->id < right->id;
    });

  plan.nodeIndexById.reserve(plan.nodes.size());
  for (std::size_t index = 0; index < plan.nodes.size(); ++index)
  {
    plan.nodeIndexById.emplace(
      plan.nodes[index]->id, static_cast<std::int64_t>(index));
  }

  plan.elements.reserve(mesh.elements.size());
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type != domain::MeshElementType::Triangle3
      && element.type != domain::MeshElementType::Tetrahedron4)
    {
      throw std::invalid_argument("unsupported element type for VTU export");
    }
    if (element.regionId > (std::numeric_limits<std::uint32_t>::max)())
    {
      throw std::range_error("region ID exceeds VTU UInt32 range");
    }
    const std::size_t nodeCount = elementNodeCount(element.type);
    if (plan.totalConnectivityEntries
      > (std::numeric_limits<std::uint64_t>::max)() - nodeCount)
    {
      throw std::overflow_error("VTU connectivity count overflow");
    }
    plan.totalConnectivityEntries += nodeCount;
    plan.elements.push_back(&element);
  }
  std::sort(plan.elements.begin(), plan.elements.end(),
    [](const domain::MeshElement* left, const domain::MeshElement* right)
    {
      return left->id < right->id;
    });

  plan.conformalInterfaceByTri = detail::detectConformalInterfaces(mesh);
  plan.hasConformalInterfaces = !plan.conformalInterfaceByTri.empty();
  for (const auto& [element, pair] : plan.conformalInterfaceByTri)
  {
    (void)element;
    if (pair.first > (std::numeric_limits<std::uint32_t>::max)()
      || pair.second > (std::numeric_limits<std::uint32_t>::max)())
    {
      throw std::range_error("conformal interface region ID exceeds VTU UInt32 range");
    }
  }

  if (!namedGroups.empty())
  {
    std::unordered_set<std::string> usedNames{
      "ElementId",
      "RegionId",
      "GeometryIdIndex",
      "InterfaceRegionA",
      "InterfaceRegionB",
    };
    const auto canonicalGroups = domain::canonicalizeMeshNamedGroups(namedGroups);
    for (const domain::MeshNamedGroup& group : canonicalGroups)
    {
      std::unordered_set<std::string_view> targetSet;
      targetSet.reserve(group.targetGeometryIds.size());
      for (const std::string& id : group.targetGeometryIds)
      {
        targetSet.insert(id);
      }

      const domain::MeshElementType expectedType =
        group.kind == domain::MeshNamedGroupKind::Material
        ? domain::MeshElementType::Tetrahedron4
        : domain::MeshElementType::Triangle3;

      std::vector<std::uint8_t> flags(plan.elements.size(), 0);
      bool matchedAny = false;
      for (std::size_t idx = 0; idx < plan.elements.size(); ++idx)
      {
        const domain::MeshElement* element = plan.elements[idx];
        if (element->type != expectedType)
        {
          continue;
        }
        const std::string_view geomId = mesh.elementGeometryId(*element);
        if (!geomId.empty() && targetSet.count(geomId) != 0)
        {
          flags[idx] = 1;
          matchedAny = true;
        }
      }
      if (!matchedAny)
      {
        continue;
      }

      const std::string_view prefix =
        group.kind == domain::MeshNamedGroupKind::Material
        ? "MaterialGroup_"
        : "BoundaryGroup_";
      plan.namedGroupArrays.push_back({
        sanitizeVtkArrayName(prefix, group.name, usedNames),
        std::move(flags),
      });
    }
  }

  return plan;
}

void writeFieldData(QTextStream& output, const domain::MeshModel& mesh)
{
  const std::uint8_t conformalFlag =
    mesh.conformity == domain::MeshConformity::Conformal ? 1 : 0;
  output << "    <FieldData>\n";
  output << "      <DataArray type=\"UInt64\" Name=\"MeshRevision\" "
            "NumberOfTuples=\"1\" format=\"ascii\">"
         << static_cast<qulonglong>(mesh.meshRevision) << "</DataArray>\n";
  output << "      <DataArray type=\"UInt64\" Name=\"SourceGeometryRevision\" "
            "NumberOfTuples=\"1\" format=\"ascii\">"
         << static_cast<qulonglong>(mesh.sourceGeometryRevision)
         << "</DataArray>\n";
  output << "      <DataArray type=\"UInt8\" Name=\"Conformal\" "
            "NumberOfTuples=\"1\" format=\"ascii\">"
         << static_cast<unsigned int>(conformalFlag) << "</DataArray>\n";
  output << "    </FieldData>\n";
}

void writeVtuAscii(
  QTextStream& output,
  const domain::MeshModel& mesh,
  const VtuExportPlan& plan)
{
  output.setEncoding(QStringConverter::Utf8);
  output.setLocale(QLocale::c());
  output.setRealNumberNotation(QTextStream::SmartNotation);
  output.setRealNumberPrecision(17);

  output << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  output << "<VTKFile type=\"UnstructuredGrid\" version=\"1.0\" "
            "byte_order=\"LittleEndian\" header_type=\"UInt64\">\n";
  output << "  <UnstructuredGrid>\n";
  writeFieldData(output, mesh);
  output << "    <Piece NumberOfPoints=\"" << plan.nodes.size()
         << "\" NumberOfCells=\"" << plan.elements.size() << "\">\n";

  output << "      <PointData>\n";
  output << "        <DataArray type=\"UInt64\" Name=\"NodeId\" format=\"ascii\">\n";
  for (const domain::MeshNode* node : plan.nodes)
  {
    output << "          " << static_cast<qulonglong>(node->id) << '\n';
  }
  output << "        </DataArray>\n";
  output << "      </PointData>\n";

  output << "      <CellData>\n";
  output << "        <DataArray type=\"UInt64\" Name=\"ElementId\" format=\"ascii\">\n";
  for (const domain::MeshElement* element : plan.elements)
  {
    output << "          " << static_cast<qulonglong>(element->id) << '\n';
  }
  output << "        </DataArray>\n";

  output << "        <DataArray type=\"UInt32\" Name=\"RegionId\" format=\"ascii\">\n";
  for (const domain::MeshElement* element : plan.elements)
  {
    output << "          " << static_cast<quint32>(element->regionId) << '\n';
  }
  output << "        </DataArray>\n";

  output << "        <DataArray type=\"UInt32\" Name=\"GeometryIdIndex\" format=\"ascii\">\n";
  for (const domain::MeshElement* element : plan.elements)
  {
    output << "          " << static_cast<quint32>(element->geometryIdIndex)
           << '\n';
  }
  output << "        </DataArray>\n";

  if (plan.hasConformalInterfaces)
  {
    output << "        <DataArray type=\"UInt32\" Name=\"InterfaceRegionA\" format=\"ascii\">\n";
    for (const domain::MeshElement* element : plan.elements)
    {
      const auto found = plan.conformalInterfaceByTri.find(element);
      const std::uint32_t value = found != plan.conformalInterfaceByTri.end()
        ? static_cast<std::uint32_t>(found->second.first)
        : 0U;
      output << "          " << value << '\n';
    }
    output << "        </DataArray>\n";

    output << "        <DataArray type=\"UInt32\" Name=\"InterfaceRegionB\" format=\"ascii\">\n";
    for (const domain::MeshElement* element : plan.elements)
    {
      const auto found = plan.conformalInterfaceByTri.find(element);
      const std::uint32_t value = found != plan.conformalInterfaceByTri.end()
        ? static_cast<std::uint32_t>(found->second.second)
        : 0U;
      output << "          " << value << '\n';
    }
    output << "        </DataArray>\n";
  }

  for (const NamedGroupMembership& group : plan.namedGroupArrays)
  {
    output << "        <DataArray type=\"UInt8\" Name=\""
           << QString::fromStdString(group.arrayName)
           << "\" format=\"ascii\">\n";
    for (const std::uint8_t flag : group.cellFlags)
    {
      output << "          " << static_cast<unsigned int>(flag) << '\n';
    }
    output << "        </DataArray>\n";
  }
  output << "      </CellData>\n";

  output << "      <Points>\n";
  output << "        <DataArray type=\"Float64\" Name=\"Points\" "
            "NumberOfComponents=\"3\" format=\"ascii\">\n";
  for (const domain::MeshNode* node : plan.nodes)
  {
    output << "          " << node->x << ' ' << node->y << ' ' << node->z
           << '\n';
  }
  output << "        </DataArray>\n";
  output << "      </Points>\n";

  output << "      <Cells>\n";
  output << "        <DataArray type=\"Int64\" Name=\"connectivity\" format=\"ascii\">\n";
  for (const domain::MeshElement* element : plan.elements)
  {
    const std::size_t nodeCount = elementNodeCount(element->type);
    output << "         ";
    for (std::size_t idx = 0; idx < nodeCount; ++idx)
    {
      const std::int64_t ptIdx = plan.nodeIndexById.at(element->nodeIds[idx]);
      output << ' ' << static_cast<qlonglong>(ptIdx);
    }
    output << '\n';
  }
  output << "        </DataArray>\n";

  output << "        <DataArray type=\"Int64\" Name=\"offsets\" format=\"ascii\">\n";
  std::int64_t runningOffset = 0;
  for (const domain::MeshElement* element : plan.elements)
  {
    runningOffset +=
      static_cast<std::int64_t>(elementNodeCount(element->type));
    output << "          " << static_cast<qlonglong>(runningOffset) << '\n';
  }
  output << "        </DataArray>\n";

  output << "        <DataArray type=\"UInt8\" Name=\"types\" format=\"ascii\">\n";
  for (const domain::MeshElement* element : plan.elements)
  {
    const std::uint8_t vtkType =
      element->type == domain::MeshElementType::Triangle3
      ? VtkTriangleCellType
      : VtkTetraCellType;
    output << "          " << static_cast<unsigned int>(vtkType) << '\n';
  }
  output << "        </DataArray>\n";
  output << "      </Cells>\n";

  output << "    </Piece>\n";
  output << "  </UnstructuredGrid>\n";
  output << "</VTKFile>\n";
}

[[nodiscard]] bool writeBytes(QFile& file, const void* data, std::size_t size)
{
  const auto* cursor = static_cast<const char*>(data);
  std::size_t remaining = size;
  while (remaining > 0)
  {
    const qint64 written = file.write(
      cursor, static_cast<qint64>((std::min)(remaining, std::size_t{1} << 24)));
    if (written <= 0)
    {
      return false;
    }
    cursor += written;
    remaining -= static_cast<std::size_t>(written);
  }
  return true;
}

[[nodiscard]] bool writeText(QFile& file, std::string_view text)
{
  return writeBytes(file, text.data(), text.size());
}

[[nodiscard]] bool writeLeUInt64(QFile& file, std::uint64_t value)
{
  const quint64 le = qToLittleEndian(static_cast<quint64>(value));
  return writeBytes(file, &le, sizeof(le));
}

template <typename T, typename EmitFn>
[[nodiscard]] bool writeRawBlock(
  QFile& file,
  std::uint64_t elementCount,
  EmitFn&& emitter)
{
  const std::uint64_t payloadBytes = elementCount * sizeof(T);
  if (!writeLeUInt64(file, payloadBytes))
  {
    return false;
  }

  std::vector<char> buffer;
  buffer.reserve((std::min)(
    static_cast<std::size_t>(payloadBytes), BinaryChunkBytes));
  const auto flush = [&]() -> bool {
    if (buffer.empty())
    {
      return true;
    }
    if (!writeBytes(file, buffer.data(), buffer.size()))
    {
      return false;
    }
    buffer.clear();
    return true;
  };

  const auto pushValue = [&](T value) -> bool {
    if constexpr (sizeof(T) > 1)
    {
      value = qToLittleEndian(value);
    }
    const char* raw = reinterpret_cast<const char*>(&value);
    buffer.insert(buffer.end(), raw, raw + sizeof(T));
    if (buffer.size() >= BinaryChunkBytes)
    {
      return flush();
    }
    return true;
  };

  if (!emitter(pushValue))
  {
    return false;
  }
  return flush();
}

[[nodiscard]] bool writeVtuBinary(
  QFile& file,
  const domain::MeshModel& mesh,
  const VtuExportPlan& plan)
{
  const auto advanceOffset = [](std::uint64_t& current, std::uint64_t payloadBytes)
    -> std::uint64_t
  {
    const std::uint64_t start = current;
    const std::uint64_t blockTotal = sizeof(std::uint64_t) + payloadBytes;
    if (blockTotal < payloadBytes
      || current > (std::numeric_limits<std::uint64_t>::max)() - blockTotal)
    {
      throw std::overflow_error("VTU appended binary offset overflow");
    }
    current += blockTotal;
    return start;
  };

  const std::uint64_t nodeCount = plan.nodes.size();
  const std::uint64_t cellCount = plan.elements.size();
  if (nodeCount > (std::numeric_limits<std::uint64_t>::max)() / (3 * sizeof(double))
    || plan.totalConnectivityEntries
      > (std::numeric_limits<std::uint64_t>::max)() / sizeof(std::int64_t))
  {
    throw std::overflow_error("VTU binary array byte length overflow");
  }

  std::uint64_t nextOffset = 0;
  const std::uint64_t nodeIdOffset =
    advanceOffset(nextOffset, nodeCount * sizeof(std::uint64_t));
  const std::uint64_t elementIdOffset =
    advanceOffset(nextOffset, cellCount * sizeof(std::uint64_t));
  const std::uint64_t regionIdOffset =
    advanceOffset(nextOffset, cellCount * sizeof(std::uint32_t));
  const std::uint64_t geometryIdIndexOffset =
    advanceOffset(nextOffset, cellCount * sizeof(std::uint32_t));
  std::uint64_t interfaceAOffset = 0;
  std::uint64_t interfaceBOffset = 0;
  if (plan.hasConformalInterfaces)
  {
    interfaceAOffset =
      advanceOffset(nextOffset, cellCount * sizeof(std::uint32_t));
    interfaceBOffset =
      advanceOffset(nextOffset, cellCount * sizeof(std::uint32_t));
  }
  std::vector<std::uint64_t> namedGroupOffsets;
  namedGroupOffsets.reserve(plan.namedGroupArrays.size());
  for (std::size_t idx = 0; idx < plan.namedGroupArrays.size(); ++idx)
  {
    namedGroupOffsets.push_back(
      advanceOffset(nextOffset, cellCount * sizeof(std::uint8_t)));
  }
  const std::uint64_t pointsOffset =
    advanceOffset(nextOffset, nodeCount * 3 * sizeof(double));
  const std::uint64_t connectivityOffset =
    advanceOffset(nextOffset, plan.totalConnectivityEntries * sizeof(std::int64_t));
  const std::uint64_t offsetsOffset =
    advanceOffset(nextOffset, cellCount * sizeof(std::int64_t));
  const std::uint64_t typesOffset =
    advanceOffset(nextOffset, cellCount * sizeof(std::uint8_t));

  QString headerXml;
  QTextStream header(&headerXml);
  header.setLocale(QLocale::c());
  header << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  header << "<VTKFile type=\"UnstructuredGrid\" version=\"1.0\" "
            "byte_order=\"LittleEndian\" header_type=\"UInt64\">\n";
  header << "  <UnstructuredGrid>\n";
  writeFieldData(header, mesh);
  header << "    <Piece NumberOfPoints=\"" << nodeCount
         << "\" NumberOfCells=\"" << cellCount << "\">\n";

  header << "      <PointData>\n";
  header << "        <DataArray type=\"UInt64\" Name=\"NodeId\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(nodeIdOffset) << "\"/>\n";
  header << "      </PointData>\n";

  header << "      <CellData>\n";
  header << "        <DataArray type=\"UInt64\" Name=\"ElementId\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(elementIdOffset) << "\"/>\n";
  header << "        <DataArray type=\"UInt32\" Name=\"RegionId\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(regionIdOffset) << "\"/>\n";
  header << "        <DataArray type=\"UInt32\" Name=\"GeometryIdIndex\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(geometryIdIndexOffset) << "\"/>\n";
  if (plan.hasConformalInterfaces)
  {
    header << "        <DataArray type=\"UInt32\" Name=\"InterfaceRegionA\" "
              "format=\"appended\" offset=\""
           << static_cast<qulonglong>(interfaceAOffset) << "\"/>\n";
    header << "        <DataArray type=\"UInt32\" Name=\"InterfaceRegionB\" "
              "format=\"appended\" offset=\""
           << static_cast<qulonglong>(interfaceBOffset) << "\"/>\n";
  }
  for (std::size_t idx = 0; idx < plan.namedGroupArrays.size(); ++idx)
  {
    header << "        <DataArray type=\"UInt8\" Name=\""
           << QString::fromStdString(plan.namedGroupArrays[idx].arrayName)
           << "\" format=\"appended\" offset=\""
           << static_cast<qulonglong>(namedGroupOffsets[idx]) << "\"/>\n";
  }
  header << "      </CellData>\n";

  header << "      <Points>\n";
  header << "        <DataArray type=\"Float64\" Name=\"Points\" "
            "NumberOfComponents=\"3\" format=\"appended\" offset=\""
         << static_cast<qulonglong>(pointsOffset) << "\"/>\n";
  header << "      </Points>\n";

  header << "      <Cells>\n";
  header << "        <DataArray type=\"Int64\" Name=\"connectivity\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(connectivityOffset) << "\"/>\n";
  header << "        <DataArray type=\"Int64\" Name=\"offsets\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(offsetsOffset) << "\"/>\n";
  header << "        <DataArray type=\"UInt8\" Name=\"types\" "
            "format=\"appended\" offset=\""
         << static_cast<qulonglong>(typesOffset) << "\"/>\n";
  header << "      </Cells>\n";

  header << "    </Piece>\n";
  header << "  </UnstructuredGrid>\n";
  header << "  <AppendedData encoding=\"raw\">\n_";
  header.flush();

  const QByteArray utf8Header = headerXml.toUtf8();
  if (!writeBytes(file, utf8Header.constData(),
      static_cast<std::size_t>(utf8Header.size())))
  {
    return false;
  }

  if (!writeRawBlock<std::uint64_t>(file, nodeCount, [&](auto& push) {
        for (const domain::MeshNode* node : plan.nodes)
        {
          if (!push(node->id)) { return false; }
        }
        return true;
      }))
  {
    return false;
  }

  if (!writeRawBlock<std::uint64_t>(file, cellCount, [&](auto& push) {
        for (const domain::MeshElement* element : plan.elements)
        {
          if (!push(element->id)) { return false; }
        }
        return true;
      }))
  {
    return false;
  }

  if (!writeRawBlock<std::uint32_t>(file, cellCount, [&](auto& push) {
        for (const domain::MeshElement* element : plan.elements)
        {
          if (!push(static_cast<std::uint32_t>(element->regionId))) { return false; }
        }
        return true;
      }))
  {
    return false;
  }

  if (!writeRawBlock<std::uint32_t>(file, cellCount, [&](auto& push) {
        for (const domain::MeshElement* element : plan.elements)
        {
          if (!push(element->geometryIdIndex)) { return false; }
        }
        return true;
      }))
  {
    return false;
  }

  if (plan.hasConformalInterfaces)
  {
    if (!writeRawBlock<std::uint32_t>(file, cellCount, [&](auto& push) {
          for (const domain::MeshElement* element : plan.elements)
          {
            const auto found = plan.conformalInterfaceByTri.find(element);
            const std::uint32_t val = found != plan.conformalInterfaceByTri.end()
              ? static_cast<std::uint32_t>(found->second.first)
              : 0U;
            if (!push(val)) { return false; }
          }
          return true;
        }))
    {
      return false;
    }
    if (!writeRawBlock<std::uint32_t>(file, cellCount, [&](auto& push) {
          for (const domain::MeshElement* element : plan.elements)
          {
            const auto found = plan.conformalInterfaceByTri.find(element);
            const std::uint32_t val = found != plan.conformalInterfaceByTri.end()
              ? static_cast<std::uint32_t>(found->second.second)
              : 0U;
            if (!push(val)) { return false; }
          }
          return true;
        }))
    {
      return false;
    }
  }

  for (const NamedGroupMembership& group : plan.namedGroupArrays)
  {
    if (!writeLeUInt64(file, cellCount)
      || !writeBytes(file, group.cellFlags.data(), group.cellFlags.size()))
    {
      return false;
    }
  }

  if (!writeRawBlock<std::uint64_t>(file, nodeCount * 3, [&](auto& push) {
        const auto doubleBits = [](double value) noexcept {
          std::uint64_t bits = 0;
          static_assert(sizeof(bits) == sizeof(value));
          std::memcpy(&bits, &value, sizeof(bits));
          return bits;
        };
        for (const domain::MeshNode* node : plan.nodes)
        {
          if (!push(doubleBits(node->x))
            || !push(doubleBits(node->y))
            || !push(doubleBits(node->z)))
          {
            return false;
          }
        }
        return true;
      }))
  {
    return false;
  }

  if (!writeRawBlock<std::int64_t>(file, plan.totalConnectivityEntries,
      [&](auto& push) {
        for (const domain::MeshElement* element : plan.elements)
        {
          const std::size_t count =
            elementNodeCount(element->type);
          for (std::size_t idx = 0; idx < count; ++idx)
          {
            if (!push(plan.nodeIndexById.at(element->nodeIds[idx])))
            {
              return false;
            }
          }
        }
        return true;
      }))
  {
    return false;
  }

  if (!writeRawBlock<std::int64_t>(file, cellCount, [&](auto& push) {
        std::int64_t runningOffset = 0;
        for (const domain::MeshElement* element : plan.elements)
        {
          runningOffset += static_cast<std::int64_t>(
            elementNodeCount(element->type));
          if (!push(runningOffset)) { return false; }
        }
        return true;
      }))
  {
    return false;
  }

  if (!writeRawBlock<std::uint8_t>(file, cellCount, [&](auto& push) {
        for (const domain::MeshElement* element : plan.elements)
        {
          const std::uint8_t vtkType =
            element->type == domain::MeshElementType::Triangle3
            ? VtkTriangleCellType
            : VtkTetraCellType;
          if (!push(vtkType)) { return false; }
        }
        return true;
      }))
  {
    return false;
  }

  return writeText(file, "\n  </AppendedData>\n</VTKFile>\n");
}
}

application::MeshExportStageResult VtkVtuMeshExporter::writeStagedMesh(
  const domain::MeshModel& mesh,
  const domain::MeshExportSettings& settings,
  const std::filesystem::path& stagingPath) noexcept
{
  using application::MeshExportStageResult;
  using application::MeshExportStageStatus;

  QFile file(stagingPath);
  bool stagingFileOwned = false;
  const auto removeCreatedFile = [&file, &stagingFileOwned]() noexcept {
    if (!stagingFileOwned)
    {
      return true;
    }
    file.close();
    if (!file.remove())
    {
      return false;
    }
    stagingFileOwned = false;
    return true;
  };

  try
  {
    if (!application::isValidMeshExportStageRequest(mesh, settings, stagingPath))
    {
      return {MeshExportStageStatus::InvalidRequest, "invalid export request"};
    }
    if (!supports(settings))
    {
      return {
        MeshExportStageStatus::UnsupportedSettings,
        "unsupported VTU export settings",
      };
    }

    const VtuExportPlan plan = makePlan(mesh, settings.namedGroups);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
      return {
        MeshExportStageStatus::WriteFailed,
        "staging file cannot be created exclusively",
      };
    }
    stagingFileOwned = true;

    bool writeOk = false;
    if (settings.encoding == domain::MeshExportEncoding::Binary)
    {
      writeOk = writeVtuBinary(file, mesh, plan) && file.flush();
    }
    else
    {
      QTextStream output(&file);
      writeVtuAscii(output, mesh, plan);
      output.flush();
      writeOk = output.status() == QTextStream::Ok && file.flush();
    }

    if (!writeOk)
    {
      const bool removed = removeCreatedFile();
      return {
        MeshExportStageStatus::WriteFailed,
        "staging VTU file write failed",
        !removed,
      };
    }
    file.close();
    return {MeshExportStageStatus::Succeeded, {}, true};
  }
  catch (const std::bad_alloc&)
  {
    const bool removed = removeCreatedFile();
    return {
      MeshExportStageStatus::WriteFailed,
      "insufficient memory while preparing VTU output",
      !removed,
    };
  }
  catch (const std::exception& exception)
  {
    const bool removed = removeCreatedFile();
    return {MeshExportStageStatus::InvalidRequest, exception.what(), !removed};
  }
  catch (...)
  {
    const bool removed = removeCreatedFile();
    return {
      MeshExportStageStatus::WriteFailed,
      "unexpected VTU export failure",
      !removed,
    };
  }
}
}
