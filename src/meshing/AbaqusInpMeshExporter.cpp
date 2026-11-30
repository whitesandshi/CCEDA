#include "AbaqusInpMeshExporter.h"

#include "MeshExportHelpers.h"

#include <QFile>
#include <QLocale>
#include <QStringConverter>
#include <QTextStream>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::meshing
{
namespace
{
constexpr std::size_t MaximumAbaqusSetNameLength = 80;
constexpr std::size_t AbaqusIdsPerLine = 16;

struct NamedElementSet
{
  std::string setName;
  std::string comment;
  std::vector<domain::MeshElementId> elementIds;
};

struct NamedNodeSet
{
  std::string setName;
  std::vector<domain::MeshNodeId> nodeIds;
};

struct InpExportPlan
{
  std::vector<const domain::MeshNode*> nodes;
  std::map<domain::MeshRegionId, std::vector<const domain::MeshElement*>>
    surfaceByRegion;
  std::map<domain::MeshRegionId, std::vector<const domain::MeshElement*>>
    volumeByRegion;
  std::vector<NamedElementSet> extraElementSets;
  std::vector<NamedNodeSet> extraNodeSets;
};

[[nodiscard]] bool supports(const domain::MeshExportSettings& settings) noexcept
{
  return settings.formatId == "abaqus-inp"
    && settings.formatVersion.has_value()
    && settings.formatVersion->major == 1
    && settings.formatVersion->minor == 0
    && settings.encoding == domain::MeshExportEncoding::Ascii
    && settings.regionPolicyId == "elsets";
}

[[nodiscard]] std::string toUpperAscii(std::string_view input)
{
  std::string out;
  out.reserve(input.size());
  for (const unsigned char ch : input)
  {
    out.push_back(static_cast<char>(std::toupper(ch)));
  }
  return out;
}

[[nodiscard]] std::string sanitizeAbaqusSetName(
  std::string_view prefix,
  std::string_view raw,
  std::unordered_set<std::string>& usedUpperNames)
{
  std::string base;
  base.reserve(prefix.size() + raw.size() + 2);
  base.append(prefix);
  for (const unsigned char ch : raw)
  {
    if ((ch >= 'A' && ch <= 'Z')
      || (ch >= 'a' && ch <= 'z')
      || (ch >= '0' && ch <= '9')
      || ch == '_')
    {
      base.push_back(static_cast<char>(ch));
    }
    else
    {
      base.push_back('_');
    }
  }
  if (base.empty()
    || !((base[0] >= 'A' && base[0] <= 'Z')
      || (base[0] >= 'a' && base[0] <= 'z')))
  {
    base.insert(0, "G_");
  }
  if (base.size() > MaximumAbaqusSetNameLength)
  {
    base.resize(MaximumAbaqusSetNameLength);
  }

  std::string upper = toUpperAscii(base);
  if (usedUpperNames.insert(upper).second)
  {
    return base;
  }

  for (std::size_t suffix = 2;; ++suffix)
  {
    const std::string tag = "_" + std::to_string(suffix);
    std::string candidate = base;
    if (candidate.size() + tag.size() > MaximumAbaqusSetNameLength)
    {
      candidate.resize(MaximumAbaqusSetNameLength - tag.size());
    }
    candidate.append(tag);
    if (usedUpperNames.insert(toUpperAscii(candidate)).second)
    {
      return candidate;
    }
  }
}

[[nodiscard]] InpExportPlan makePlan(
  const domain::MeshModel& mesh,
  const std::vector<domain::MeshNamedGroup>& namedGroups)
{
  InpExportPlan plan;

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

  const auto regionSolidIds = detail::collectRegionSolidIds(mesh);
  const auto conformalInterfaces = detail::detectConformalInterfaces(mesh);

  std::map<std::string_view, std::vector<domain::MeshElementId>> faceElementIds;
  std::map<detail::RegionPair, std::vector<domain::MeshElementId>>
    interfaceElementIds;

  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3)
    {
      plan.surfaceByRegion[element.regionId].push_back(&element);

      const std::string_view geomId = mesh.elementGeometryId(element);
      const auto solidIt = regionSolidIds.find(element.regionId);
      const bool isSolidAssociation = solidIt != regionSolidIds.end()
        && solidIt->second.count(geomId) != 0;
      if (!geomId.empty() && !isSolidAssociation)
      {
        faceElementIds[geomId].push_back(element.id);
      }

      const auto ifaceIt = conformalInterfaces.find(&element);
      if (ifaceIt != conformalInterfaces.end())
      {
        interfaceElementIds[ifaceIt->second].push_back(element.id);
      }
    }
    else if (element.type == domain::MeshElementType::Tetrahedron4)
    {
      plan.volumeByRegion[element.regionId].push_back(&element);
    }
    else
    {
      throw std::invalid_argument("unsupported element type for Abaqus INP export");
    }
  }

  std::unordered_set<std::string> usedElsetUpperNames;
  std::unordered_set<std::string> usedNsetUpperNames{"NALL"};

  for (auto& [regionId, elements] : plan.surfaceByRegion)
  {
    std::sort(elements.begin(), elements.end(),
      [](const domain::MeshElement* left, const domain::MeshElement* right)
      {
        return left->id < right->id;
      });
    usedElsetUpperNames.insert(
      "REGION_" + std::to_string(regionId) + "_SURFACE");
  }
  for (auto& [regionId, elements] : plan.volumeByRegion)
  {
    std::sort(elements.begin(), elements.end(),
      [](const domain::MeshElement* left, const domain::MeshElement* right)
      {
        return left->id < right->id;
      });
    usedElsetUpperNames.insert(
      "REGION_" + std::to_string(regionId) + "_VOLUME");
  }

  for (auto& [faceId, ids] : faceElementIds)
  {
    std::sort(ids.begin(), ids.end());
    plan.extraElementSets.push_back({
      sanitizeAbaqusSetName("SURFACE_", faceId, usedElsetUpperNames),
      {},
      std::move(ids),
    });
  }

  for (auto& [pair, ids] : interfaceElementIds)
  {
    std::sort(ids.begin(), ids.end());
    const std::string raw = std::to_string(pair.first) + "_"
      + std::to_string(pair.second);
    plan.extraElementSets.push_back({
      sanitizeAbaqusSetName("INTERFACE_", raw, usedElsetUpperNames),
      {},
      std::move(ids),
    });
  }

  if (!namedGroups.empty())
  {
    const auto canonicalGroups = domain::canonicalizeMeshNamedGroups(namedGroups);
    for (const domain::MeshNamedGroup& group : canonicalGroups)
    {
      std::unordered_set<std::string_view> targetSet;
      targetSet.reserve(group.targetGeometryIds.size());
      for (const std::string& id : group.targetGeometryIds)
      {
        targetSet.insert(id);
      }

      if (group.kind == domain::MeshNamedGroupKind::Material)
      {
        std::vector<domain::MeshElementId> matchedIds;
        for (const auto& [regionId, elements] : plan.volumeByRegion)
        {
          (void)regionId;
          for (const domain::MeshElement* element : elements)
          {
            const std::string_view geomId = mesh.elementGeometryId(*element);
            if (!geomId.empty() && targetSet.count(geomId) != 0)
            {
              matchedIds.push_back(element->id);
            }
          }
        }
        if (matchedIds.empty())
        {
          continue;
        }
        std::sort(matchedIds.begin(), matchedIds.end());
        plan.extraElementSets.push_back({
          sanitizeAbaqusSetName("", group.name, usedElsetUpperNames),
          "Named Material Group: " + group.name,
          std::move(matchedIds),
        });
      }
      else
      {
        std::vector<domain::MeshElementId> matchedIds;
        std::set<domain::MeshNodeId> matchedNodeIds;
        for (const auto& [regionId, elements] : plan.surfaceByRegion)
        {
          (void)regionId;
          for (const domain::MeshElement* element : elements)
          {
            const std::string_view geomId = mesh.elementGeometryId(*element);
            if (!geomId.empty() && targetSet.count(geomId) != 0)
            {
              matchedIds.push_back(element->id);
              matchedNodeIds.insert(element->nodeIds[0]);
              matchedNodeIds.insert(element->nodeIds[1]);
              matchedNodeIds.insert(element->nodeIds[2]);
            }
          }
        }
        if (matchedIds.empty())
        {
          continue;
        }
        std::sort(matchedIds.begin(), matchedIds.end());
        const std::string elsetName =
          sanitizeAbaqusSetName("", group.name, usedElsetUpperNames);
        plan.extraElementSets.push_back({
          elsetName,
          "Named Boundary Group: " + group.name,
          std::move(matchedIds),
        });
        std::string nsetBase = elsetName;
        if (nsetBase.size() + 6 > MaximumAbaqusSetNameLength)
        {
          nsetBase.resize(MaximumAbaqusSetNameLength - 6);
        }
        nsetBase.append("_NODES");
        const std::string nsetName = sanitizeAbaqusSetName(
          "", nsetBase, usedNsetUpperNames);
        plan.extraNodeSets.push_back({
          nsetName,
          std::vector<domain::MeshNodeId>(
            matchedNodeIds.begin(), matchedNodeIds.end()),
        });
      }
    }
  }

  return plan;
}

template <typename IdType>
void writeIdList(QTextStream& output, const std::vector<IdType>& ids)
{
  for (std::size_t idx = 0; idx < ids.size(); ++idx)
  {
    if (idx % AbaqusIdsPerLine != 0)
    {
      output << ", ";
    }
    output << static_cast<qulonglong>(ids[idx]);
    if ((idx + 1) % AbaqusIdsPerLine == 0 || idx + 1 == ids.size())
    {
      output << '\n';
    }
  }
}

void writeAbaqusInp(
  QTextStream& output,
  const domain::MeshModel& mesh,
  const InpExportPlan& plan)
{
  output.setEncoding(QStringConverter::Utf8);
  output.setLocale(QLocale::c());
  output.setRealNumberNotation(QTextStream::SmartNotation);
  output.setRealNumberPrecision(17);

  output << "*HEADING\n";
  output << "CCEDA Neutral Mesh Export (MeshRevision="
         << static_cast<qulonglong>(mesh.meshRevision)
         << ", GeometryRevision="
         << static_cast<qulonglong>(mesh.sourceGeometryRevision)
         << ", Conformity="
         << (mesh.conformity == domain::MeshConformity::Conformal
               ? "Conformal"
               : "NonConformal")
         << ")\n";
  output << "** Units: millimeter\n";

  output << "*NODE, NSET=NALL\n";
  for (const domain::MeshNode* node : plan.nodes)
  {
    output << static_cast<qulonglong>(node->id) << ", "
           << node->x << ", " << node->y << ", " << node->z << '\n';
  }

  for (const auto& [regionId, elements] : plan.surfaceByRegion)
  {
    output << "*ELEMENT, TYPE=S3, ELSET=REGION_"
           << static_cast<qulonglong>(regionId) << "_SURFACE\n";
    for (const domain::MeshElement* element : elements)
    {
      output << static_cast<qulonglong>(element->id) << ", "
             << static_cast<qulonglong>(element->nodeIds[0]) << ", "
             << static_cast<qulonglong>(element->nodeIds[1]) << ", "
             << static_cast<qulonglong>(element->nodeIds[2]) << '\n';
    }
  }

  for (const auto& [regionId, elements] : plan.volumeByRegion)
  {
    output << "*ELEMENT, TYPE=C3D4, ELSET=REGION_"
           << static_cast<qulonglong>(regionId) << "_VOLUME\n";
    for (const domain::MeshElement* element : elements)
    {
      output << static_cast<qulonglong>(element->id) << ", "
             << static_cast<qulonglong>(element->nodeIds[0]) << ", "
             << static_cast<qulonglong>(element->nodeIds[1]) << ", "
             << static_cast<qulonglong>(element->nodeIds[2]) << ", "
             << static_cast<qulonglong>(element->nodeIds[3]) << '\n';
    }
  }

  for (const NamedElementSet& elset : plan.extraElementSets)
  {
    if (!elset.comment.empty())
    {
      output << "** " << QString::fromStdString(elset.comment) << '\n';
    }
    output << "*ELSET, ELSET=" << QString::fromStdString(elset.setName) << '\n';
    writeIdList(output, elset.elementIds);
  }

  for (const NamedNodeSet& nset : plan.extraNodeSets)
  {
    output << "*NSET, NSET=" << QString::fromStdString(nset.setName) << '\n';
    writeIdList(output, nset.nodeIds);
  }
}
}

application::MeshExportStageResult AbaqusInpMeshExporter::writeStagedMesh(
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
        "unsupported Abaqus INP export settings",
      };
    }

    const InpExportPlan plan = makePlan(mesh, settings.namedGroups);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
      return {
        MeshExportStageStatus::WriteFailed,
        "staging file cannot be created exclusively",
      };
    }
    stagingFileOwned = true;

    QTextStream output(&file);
    writeAbaqusInp(output, mesh, plan);
    output.flush();
    const bool writeOk = output.status() == QTextStream::Ok && file.flush();
    if (!writeOk)
    {
      const bool removed = removeCreatedFile();
      return {
        MeshExportStageStatus::WriteFailed,
        "staging Abaqus INP file write failed",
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
      "insufficient memory while preparing Abaqus INP output",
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
      "unexpected Abaqus INP export failure",
      !removed,
    };
  }
}
}
