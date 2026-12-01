#include "geometry/OccXcafHelpers.h"

#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BinXCAFDrivers_DocumentRetrievalDriver.hxx>
#include <BinXCAFDrivers_DocumentStorageDriver.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_IndexedMap.hxx>
#include <OSD_Parallel.hxx>
#include <PCDM_ReadWriter.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TCollection_AsciiString.hxx>
#include <TDF_Tool.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Application.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS_Iterator.hxx>
#include <UnitsMethods.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <XCAFPrs_DocumentExplorer.hxx>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::geometry
{
namespace
{
using ShapeMap = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;

struct PartTopologyIndex
{
  ShapeMap solids;
  ShapeMap shells;
  ShapeMap faces;
  ShapeMap wires;
  ShapeMap edges;
  ShapeMap vertices;

  // 1-based indices into parent ShapeMaps (0 means fallback to owning Part).
  std::vector<int> shellParentSolid{0};
  std::vector<int> faceParentSolid{0};
  std::vector<int> wireParentFace{0};
  std::vector<int> edgeParentFace{0};
  std::vector<int> vertexParentEdge{0};

  // Direct child adjacency lists (1-based) for single-pass unique subshape counting.
  std::vector<std::vector<int>> solidShells{{}};
  std::vector<std::vector<int>> solidDirectFaces{{}};
  std::vector<std::vector<int>> solidDirectEdges{{}};
  std::vector<std::vector<int>> solidDirectVertices{{}};

  std::vector<std::vector<int>> shellFaces{{}};
  std::vector<std::vector<int>> shellDirectEdges{{}};
  std::vector<std::vector<int>> shellDirectVertices{{}};

  std::vector<std::vector<int>> faceWires{{}};
  std::vector<std::vector<int>> faceDirectEdges{{}};
  std::vector<std::vector<int>> faceDirectVertices{{}};

  std::vector<std::vector<int>> wireEdges{{}};
  std::vector<std::vector<int>> wireDirectVertices{{}};

  std::vector<std::vector<int>> edgeVertices{{}};
};

void collectTopologyRecursive(const TopoDS_Shape& shape,
                              int curSolid,
                              int curShell,
                              int curFace,
                              int curWire,
                              int curEdge,
                              PartTopologyIndex& out)
{
  if (shape.IsNull())
  {
    return;
  }

  switch (shape.ShapeType())
  {
  case TopAbs_COMPOUND:
  case TopAbs_COMPSOLID:
    for (TopoDS_Iterator it(shape); it.More(); it.Next())
    {
      collectTopologyRecursive(it.Value(), curSolid, curShell, curFace, curWire, curEdge, out);
    }
    return;

  case TopAbs_SOLID:
  {
    int idx = out.solids.FindIndex(shape);
    const bool isNew = (idx == 0);
    if (isNew)
    {
      idx = out.solids.Add(shape);
      out.solidShells.emplace_back();
      out.solidDirectFaces.emplace_back();
      out.solidDirectEdges.emplace_back();
      out.solidDirectVertices.emplace_back();
      for (TopoDS_Iterator it(shape); it.More(); it.Next())
      {
        collectTopologyRecursive(it.Value(), idx, 0, 0, 0, 0, out);
      }
    }
    return;
  }

  case TopAbs_SHELL:
  {
    int idx = out.shells.FindIndex(shape);
    const bool isNew = (idx == 0);
    if (isNew)
    {
      idx = out.shells.Add(shape);
      out.shellParentSolid.push_back(0);
      out.shellFaces.emplace_back();
      out.shellDirectEdges.emplace_back();
      out.shellDirectVertices.emplace_back();
    }
    if (curSolid > 0)
    {
      if (out.shellParentSolid[static_cast<std::size_t>(idx)] == 0)
      {
        out.shellParentSolid[static_cast<std::size_t>(idx)] = curSolid;
      }
      out.solidShells[static_cast<std::size_t>(curSolid)].push_back(idx);
      if (!isNew)
      {
        for (int faceIdx : out.shellFaces[static_cast<std::size_t>(idx)])
        {
          if (out.faceParentSolid[static_cast<std::size_t>(faceIdx)] == 0)
          {
            out.faceParentSolid[static_cast<std::size_t>(faceIdx)] = curSolid;
          }
        }
      }
    }
    if (isNew)
    {
      for (TopoDS_Iterator it(shape); it.More(); it.Next())
      {
        collectTopologyRecursive(it.Value(), curSolid, idx, 0, 0, 0, out);
      }
    }
    return;
  }

  case TopAbs_FACE:
  {
    int idx = out.faces.FindIndex(shape);
    const bool isNew = (idx == 0);
    if (isNew)
    {
      idx = out.faces.Add(shape);
      out.faceParentSolid.push_back(0);
      out.faceWires.emplace_back();
      out.faceDirectEdges.emplace_back();
      out.faceDirectVertices.emplace_back();
    }
    if (curSolid > 0 && out.faceParentSolid[static_cast<std::size_t>(idx)] == 0)
    {
      out.faceParentSolid[static_cast<std::size_t>(idx)] = curSolid;
    }
    if (curShell > 0)
    {
      out.shellFaces[static_cast<std::size_t>(curShell)].push_back(idx);
    }
    else if (curSolid > 0)
    {
      out.solidDirectFaces[static_cast<std::size_t>(curSolid)].push_back(idx);
    }
    if (isNew)
    {
      for (TopoDS_Iterator it(shape); it.More(); it.Next())
      {
        collectTopologyRecursive(it.Value(), curSolid, curShell, idx, 0, 0, out);
      }
    }
    return;
  }

  case TopAbs_WIRE:
  {
    int idx = out.wires.FindIndex(shape);
    const bool isNew = (idx == 0);
    if (isNew)
    {
      idx = out.wires.Add(shape);
      out.wireParentFace.push_back(0);
      out.wireEdges.emplace_back();
      out.wireDirectVertices.emplace_back();
    }
    if (curFace > 0)
    {
      if (out.wireParentFace[static_cast<std::size_t>(idx)] == 0)
      {
        out.wireParentFace[static_cast<std::size_t>(idx)] = curFace;
      }
      out.faceWires[static_cast<std::size_t>(curFace)].push_back(idx);
      if (!isNew)
      {
        for (int edgeIdx : out.wireEdges[static_cast<std::size_t>(idx)])
        {
          if (out.edgeParentFace[static_cast<std::size_t>(edgeIdx)] == 0)
          {
            out.edgeParentFace[static_cast<std::size_t>(edgeIdx)] = curFace;
          }
        }
      }
    }
    if (isNew)
    {
      for (TopoDS_Iterator it(shape); it.More(); it.Next())
      {
        collectTopologyRecursive(it.Value(), curSolid, curShell, curFace, idx, 0, out);
      }
    }
    return;
  }

  case TopAbs_EDGE:
  {
    int idx = out.edges.FindIndex(shape);
    const bool isNew = (idx == 0);
    if (isNew)
    {
      idx = out.edges.Add(shape);
      out.edgeParentFace.push_back(0);
      out.edgeVertices.emplace_back();
    }
    if (curFace > 0 && out.edgeParentFace[static_cast<std::size_t>(idx)] == 0)
    {
      out.edgeParentFace[static_cast<std::size_t>(idx)] = curFace;
    }
    if (curWire > 0)
    {
      out.wireEdges[static_cast<std::size_t>(curWire)].push_back(idx);
    }
    else if (curFace > 0)
    {
      out.faceDirectEdges[static_cast<std::size_t>(curFace)].push_back(idx);
    }
    else if (curShell > 0)
    {
      out.shellDirectEdges[static_cast<std::size_t>(curShell)].push_back(idx);
    }
    else if (curSolid > 0)
    {
      out.solidDirectEdges[static_cast<std::size_t>(curSolid)].push_back(idx);
    }
    if (isNew)
    {
      for (TopoDS_Iterator it(shape); it.More(); it.Next())
      {
        collectTopologyRecursive(it.Value(), curSolid, curShell, curFace, curWire, idx, out);
      }
    }
    return;
  }

  case TopAbs_VERTEX:
  {
    int idx = out.vertices.FindIndex(shape);
    if (idx == 0)
    {
      idx = out.vertices.Add(shape);
      out.vertexParentEdge.push_back(0);
    }
    if (curEdge > 0)
    {
      if (out.vertexParentEdge[static_cast<std::size_t>(idx)] == 0)
      {
        out.vertexParentEdge[static_cast<std::size_t>(idx)] = curEdge;
      }
      out.edgeVertices[static_cast<std::size_t>(curEdge)].push_back(idx);
    }
    else if (curWire > 0)
    {
      out.wireDirectVertices[static_cast<std::size_t>(curWire)].push_back(idx);
    }
    else if (curFace > 0)
    {
      out.faceDirectVertices[static_cast<std::size_t>(curFace)].push_back(idx);
    }
    else if (curShell > 0)
    {
      out.shellDirectVertices[static_cast<std::size_t>(curShell)].push_back(idx);
    }
    else if (curSolid > 0)
    {
      out.solidDirectVertices[static_cast<std::size_t>(curSolid)].push_back(idx);
    }
    return;
  }

  default:
    return;
  }
}

struct PartAnalysisSummary
{
  bool partValid = false;
  double partVolume = 0.0;
  std::vector<double> solidVolumes;
  // Populated only when !partValid (1-based indexing matching PartTopologyIndex).
  std::vector<std::uint8_t> solidValid;
  std::vector<std::uint8_t> shellValid;
  std::vector<std::uint8_t> faceValid;
  std::vector<std::uint8_t> wireValid;
  std::vector<std::uint8_t> edgeValid;
  std::vector<std::uint8_t> vertexValid;
};

PartAnalysisSummary analyzePartShape(const TopoDS_Shape& shape,
                                     const PartTopologyIndex& topo)
{
  PartAnalysisSummary summary;
  BRepCheck_Analyzer analyzer(shape, true, true);
  summary.partValid = analyzer.IsValid();

  if (!summary.partValid)
  {
    auto fillValid = [&analyzer](const ShapeMap& map, std::vector<std::uint8_t>& flags) {
      flags.resize(static_cast<std::size_t>(map.Extent()) + 1, 1);
      for (int i = 1; i <= map.Extent(); ++i)
      {
        flags[static_cast<std::size_t>(i)] = analyzer.IsValid(map.FindKey(i)) ? 1 : 0;
      }
    };
    fillValid(topo.solids, summary.solidValid);
    fillValid(topo.shells, summary.shellValid);
    fillValid(topo.faces, summary.faceValid);
    fillValid(topo.wires, summary.wireValid);
    fillValid(topo.edges, summary.edgeValid);
    fillValid(topo.vertices, summary.vertexValid);
  }

  const int nSolids = topo.solids.Extent();
  summary.solidVolumes.resize(static_cast<std::size_t>(nSolids) + 1, 0.0);
  std::vector<double> signedMasses(static_cast<std::size_t>(nSolids) + 1, 0.0);
  if (nSolids > 1)
  {
    OSD_Parallel::For(1, nSolids + 1, [&](int i) {
      GProp_GProps properties;
      BRepGProp::VolumeProperties(topo.solids.FindKey(i), properties);
      signedMasses[static_cast<std::size_t>(i)] = properties.Mass();
    });
  }
  else if (nSolids == 1)
  {
    GProp_GProps properties;
    BRepGProp::VolumeProperties(topo.solids.FindKey(1), properties);
    signedMasses[1] = properties.Mass();
  }

  double signedTotalVolume = 0.0;
  for (int i = 1; i <= nSolids; ++i)
  {
    const double mass = signedMasses[static_cast<std::size_t>(i)];
    signedTotalVolume += mass;
    summary.solidVolumes[static_cast<std::size_t>(i)] = std::abs(mass);
  }
  summary.partVolume = std::abs(signedTotalVolume);
  return summary;
}

void preTessellateShape(const TopoDS_Shape& shape)
{
  if (shape.IsNull())
  {
    return;
  }
  try
  {
    constexpr double kDefaultDeviationCoefficient = 0.001;
    constexpr double kDefaultDeviationAngleRad = 20.0 * 3.14159265358979323846 / 180.0;
    Bnd_Box quickBox;
    BRepBndLib::Add(shape, quickBox, false);
    if (quickBox.IsVoid())
    {
      return;
    }
    if (quickBox.IsOpen())
    {
      if (!quickBox.HasFinitePart())
      {
        return;
      }
      quickBox = quickBox.FinitePart();
    }
    double x0 = 0.0, y0 = 0.0, z0 = 0.0, x1 = 0.0, y1 = 0.0, z1 = 0.0;
    quickBox.Get(x0, y0, z0, x1, y1, z1);
    const double maxDim = std::max({x1 - x0, y1 - y0, z1 - z0});
    if (!std::isfinite(maxDim) || maxDim <= 0.0)
    {
      return;
    }
    // Match Prs3d::GetDeflection with a 0.7x safety factor so rotated/B-Spline parts
    // also satisfy AIS_Shape::IsTessellated and skip UI-thread re-tessellation.
    const double deflection = std::max(
      maxDim * kDefaultDeviationCoefficient * 2.8, Precision::Confusion());
    BRepMesh_IncrementalMesh mesher(shape, deflection, false, kDefaultDeviationAngleRad, true);
    (void)mesher;
  }
  catch (const Standard_Failure&)
  {
  }
}

bool isRigidDirectLocation(const TopLoc_Location& loc)
{
  if (loc.IsIdentity())
  {
    return true;
  }
  const gp_Trsf& trsf = loc.Transformation();
  return !trsf.IsNegative() && std::abs(trsf.ScaleFactor() - 1.0) <= 1.0e-12;
}

std::string labelName(const TDF_Label& label)
{
  occ::handle<TDataStd_Name> nameAttribute;
  if (!label.FindAttribute(TDataStd_Name::GetID(), nameAttribute) || nameAttribute.IsNull()
      || nameAttribute->Get().IsEmpty())
  {
    return {};
  }

  const TCollection_AsciiString utf8(nameAttribute->Get());
  return utf8.ToCString();
}

std::string nodeName(const XCAFPrs_DocumentNode& node, std::size_t index)
{
  std::string name = labelName(node.Label);
  if (name.empty())
  {
    name = labelName(node.RefLabel);
  }
  if (name.empty())
  {
    name = node.IsAssembly ? "Assembly " : "Part ";
    name += std::to_string(index + 1);
  }
  return name;
}

domain::GeometryEntity makeNodeEntity(const XCAFPrs_DocumentNode& node,
                                      const std::string& parentId,
                                      std::size_t index)
{
  domain::GeometryEntity entity;
  entity.id = node.Id.ToCString();
  entity.parentId = parentId;
  entity.name = nodeName(node, index);
  entity.kind = node.IsAssembly ? domain::GeometryKind::Assembly : domain::GeometryKind::Part;
  entity.valid = false;
  entity.meshable = false;

  if (node.Style.IsSetColorSurf())
  {
    const Quantity_Color& color = node.Style.GetColorSurf();
    color.Values(entity.color.red, entity.color.green, entity.color.blue, Quantity_TOC_sRGB);
    entity.color.explicitColor = true;
  }
  return entity;
}

std::string topologyId(domain::GeometryRevision revision,
                       const std::string& ownerId,
                       const char* kind,
                       int index)
{
  std::string id;
  id.reserve(ownerId.size() + 32);
  id.append("geometry/");
  id.append(std::to_string(revision));
  id.push_back('/');
  id.append(ownerId);
  id.push_back('/');
  id.append(kind);
  id.push_back('/');
  id.append(std::to_string(index));
  return id;
}

void appendTopologyEntities(domain::GeometryDocument& document,
                            const domain::GeometryEntity& owner,
                            const PartTopologyIndex& topo,
                            const PartAnalysisSummary& analysis,
                            std::unordered_map<std::string, TopoDS_Shape>& topologyShapes)
{
  const std::size_t nSolids = static_cast<std::size_t>(topo.solids.Extent());
  const std::size_t nShells = static_cast<std::size_t>(topo.shells.Extent());
  const std::size_t nFaces = static_cast<std::size_t>(topo.faces.Extent());
  const std::size_t nWires = static_cast<std::size_t>(topo.wires.Extent());
  const std::size_t nEdges = static_cast<std::size_t>(topo.edges.Extent());
  const std::size_t nVertices = static_cast<std::size_t>(topo.vertices.Extent());

  const std::size_t totalNew = nSolids + nShells + nFaces + nWires + nEdges + nVertices;
  document.entities.reserve(document.entities.size() + totalNew);
  topologyShapes.reserve(topologyShapes.size() + totalNew);

  // Generation-stamped scratch arrays for O(subshapes) exact unique counts without hash maps.
  std::vector<std::uint32_t> faceStamp(nFaces + 1, 0);
  std::vector<std::uint32_t> edgeStamp(nEdges + 1, 0);
  std::vector<std::uint32_t> vertexStamp(nVertices + 1, 0);
  std::uint32_t fGen = 0;
  std::uint32_t eGen = 0;
  std::uint32_t vGen = 0;

  auto nextGen = [](std::uint32_t& gen, std::vector<std::uint32_t>& stamps) {
    if (++gen == 0)
    {
      std::fill(stamps.begin(), stamps.end(), 0);
      gen = 1;
    }
  };

  auto markEdge = [&](int edgeIdx, std::size_t& eCount, std::size_t& vCount) {
    if (edgeStamp[static_cast<std::size_t>(edgeIdx)] != eGen)
    {
      edgeStamp[static_cast<std::size_t>(edgeIdx)] = eGen;
      ++eCount;
      for (int vIdx : topo.edgeVertices[static_cast<std::size_t>(edgeIdx)])
      {
        if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
        {
          vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
          ++vCount;
        }
      }
    }
  };

  auto markWire = [&](int wireIdx, std::size_t& eCount, std::size_t& vCount) {
    for (int edgeIdx : topo.wireEdges[static_cast<std::size_t>(wireIdx)])
    {
      markEdge(edgeIdx, eCount, vCount);
    }
    for (int vIdx : topo.wireDirectVertices[static_cast<std::size_t>(wireIdx)])
    {
      if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
      {
        vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
        ++vCount;
      }
    }
  };

  auto markFace = [&](int faceIdx, std::size_t& fCount, std::size_t& eCount, std::size_t& vCount) {
    if (faceStamp[static_cast<std::size_t>(faceIdx)] != fGen)
    {
      faceStamp[static_cast<std::size_t>(faceIdx)] = fGen;
      ++fCount;
      for (int wireIdx : topo.faceWires[static_cast<std::size_t>(faceIdx)])
      {
        markWire(wireIdx, eCount, vCount);
      }
      for (int edgeIdx : topo.faceDirectEdges[static_cast<std::size_t>(faceIdx)])
      {
        markEdge(edgeIdx, eCount, vCount);
      }
      for (int vIdx : topo.faceDirectVertices[static_cast<std::size_t>(faceIdx)])
      {
        if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
        {
          vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
          ++vCount;
        }
      }
    }
  };

  auto isSubshapeValid = [&](const std::vector<std::uint8_t>& flags, int index) -> bool {
    return analysis.partValid
      || (static_cast<std::size_t>(index) < flags.size()
          && flags[static_cast<std::size_t>(index)] != 0);
  };

  std::vector<std::string> solidIds(nSolids + 1);
  for (int index = 1; index <= topo.solids.Extent(); ++index)
  {
    const std::size_t idx = static_cast<std::size_t>(index);
    const TopoDS_Shape& solid = topo.solids.FindKey(index);
    solidIds[idx] = topologyId(document.revision, owner.id, "solid", index);
    topologyShapes.emplace(solidIds[idx], solid);

    nextGen(fGen, faceStamp);
    nextGen(eGen, edgeStamp);
    nextGen(vGen, vertexStamp);
    std::size_t fCount = 0;
    std::size_t eCount = 0;
    std::size_t vCount = 0;
    for (int shellIdx : topo.solidShells[idx])
    {
      for (int faceIdx : topo.shellFaces[static_cast<std::size_t>(shellIdx)])
      {
        markFace(faceIdx, fCount, eCount, vCount);
      }
      for (int edgeIdx : topo.shellDirectEdges[static_cast<std::size_t>(shellIdx)])
      {
        markEdge(edgeIdx, eCount, vCount);
      }
      for (int vIdx : topo.shellDirectVertices[static_cast<std::size_t>(shellIdx)])
      {
        if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
        {
          vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
          ++vCount;
        }
      }
    }
    for (int faceIdx : topo.solidDirectFaces[idx])
    {
      markFace(faceIdx, fCount, eCount, vCount);
    }
    for (int edgeIdx : topo.solidDirectEdges[idx])
    {
      markEdge(edgeIdx, eCount, vCount);
    }
    for (int vIdx : topo.solidDirectVertices[idx])
    {
      if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
      {
        vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
        ++vCount;
      }
    }

    domain::GeometryEntity entity;
    entity.id = solidIds[idx];
    entity.parentId = owner.id;
    entity.name = "Solid " + std::to_string(index);
    entity.kind = domain::GeometryKind::Solid;
    entity.color = owner.color;
    entity.solidCount = 1;
    entity.faceCount = fCount;
    entity.edgeCount = eCount;
    entity.vertexCount = vCount;
    entity.volume = analysis.solidVolumes[idx];
    entity.valid = isSubshapeValid(analysis.solidValid, index);
    entity.meshable = entity.valid;
    document.entities.push_back(std::move(entity));
  }

  for (int index = 1; index <= topo.shells.Extent(); ++index)
  {
    const std::size_t idx = static_cast<std::size_t>(index);
    const TopoDS_Shape& shell = topo.shells.FindKey(index);
    const std::string id = topologyId(document.revision, owner.id, "shell", index);
    const int parentSolid = topo.shellParentSolid[idx];

    nextGen(fGen, faceStamp);
    nextGen(eGen, edgeStamp);
    nextGen(vGen, vertexStamp);
    std::size_t fCount = 0;
    std::size_t eCount = 0;
    std::size_t vCount = 0;
    for (int faceIdx : topo.shellFaces[idx])
    {
      markFace(faceIdx, fCount, eCount, vCount);
    }
    for (int edgeIdx : topo.shellDirectEdges[idx])
    {
      markEdge(edgeIdx, eCount, vCount);
    }
    for (int vIdx : topo.shellDirectVertices[idx])
    {
      if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
      {
        vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
        ++vCount;
      }
    }

    domain::GeometryEntity entity;
    entity.id = id;
    entity.parentId = parentSolid > 0 ? solidIds[static_cast<std::size_t>(parentSolid)] : owner.id;
    entity.name = "Shell " + std::to_string(index);
    entity.kind = domain::GeometryKind::Shell;
    entity.color = owner.color;
    entity.faceCount = fCount;
    entity.edgeCount = eCount;
    entity.vertexCount = vCount;
    entity.valid = isSubshapeValid(analysis.shellValid, index);
    document.entities.push_back(std::move(entity));
    topologyShapes.emplace(id, shell);
  }

  std::vector<std::string> faceIds(nFaces + 1);
  for (int index = 1; index <= topo.faces.Extent(); ++index)
  {
    const std::size_t idx = static_cast<std::size_t>(index);
    const TopoDS_Shape& face = topo.faces.FindKey(index);
    faceIds[idx] = topologyId(document.revision, owner.id, "face", index);
    const int parentSolid = topo.faceParentSolid[idx];

    nextGen(eGen, edgeStamp);
    nextGen(vGen, vertexStamp);
    std::size_t eCount = 0;
    std::size_t vCount = 0;
    for (int wireIdx : topo.faceWires[idx])
    {
      markWire(wireIdx, eCount, vCount);
    }
    for (int edgeIdx : topo.faceDirectEdges[idx])
    {
      markEdge(edgeIdx, eCount, vCount);
    }
    for (int vIdx : topo.faceDirectVertices[idx])
    {
      if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
      {
        vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
        ++vCount;
      }
    }

    domain::GeometryEntity entity;
    entity.id = faceIds[idx];
    entity.parentId = parentSolid > 0 ? solidIds[static_cast<std::size_t>(parentSolid)] : owner.id;
    entity.name = "Face " + std::to_string(index);
    entity.kind = domain::GeometryKind::Face;
    entity.color = owner.color;
    entity.faceCount = 1;
    entity.edgeCount = eCount;
    entity.vertexCount = vCount;
    entity.valid = isSubshapeValid(analysis.faceValid, index);
    document.entities.push_back(std::move(entity));
    topologyShapes.emplace(faceIds[idx], face);
  }

  for (int index = 1; index <= topo.wires.Extent(); ++index)
  {
    const std::size_t idx = static_cast<std::size_t>(index);
    const TopoDS_Shape& wire = topo.wires.FindKey(index);
    const std::string id = topologyId(document.revision, owner.id, "wire", index);
    const int parentFace = topo.wireParentFace[idx];

    nextGen(eGen, edgeStamp);
    nextGen(vGen, vertexStamp);
    std::size_t eCount = 0;
    std::size_t vCount = 0;
    markWire(index, eCount, vCount);

    domain::GeometryEntity entity;
    entity.id = id;
    entity.parentId = parentFace > 0 ? faceIds[static_cast<std::size_t>(parentFace)] : owner.id;
    entity.name = "Wire " + std::to_string(index);
    entity.kind = domain::GeometryKind::Wire;
    entity.color = owner.color;
    entity.edgeCount = eCount;
    entity.vertexCount = vCount;
    entity.valid = isSubshapeValid(analysis.wireValid, index);
    document.entities.push_back(std::move(entity));
    topologyShapes.emplace(id, wire);
  }

  std::vector<std::string> edgeIds(nEdges + 1);
  for (int index = 1; index <= topo.edges.Extent(); ++index)
  {
    const std::size_t idx = static_cast<std::size_t>(index);
    const TopoDS_Shape& edge = topo.edges.FindKey(index);
    edgeIds[idx] = topologyId(document.revision, owner.id, "edge", index);
    const int parentFace = topo.edgeParentFace[idx];

    nextGen(vGen, vertexStamp);
    std::size_t vCount = 0;
    for (int vIdx : topo.edgeVertices[idx])
    {
      if (vertexStamp[static_cast<std::size_t>(vIdx)] != vGen)
      {
        vertexStamp[static_cast<std::size_t>(vIdx)] = vGen;
        ++vCount;
      }
    }

    domain::GeometryEntity entity;
    entity.id = edgeIds[idx];
    entity.parentId = parentFace > 0 ? faceIds[static_cast<std::size_t>(parentFace)] : owner.id;
    entity.name = "Edge " + std::to_string(index);
    entity.kind = domain::GeometryKind::Edge;
    entity.color = owner.color;
    entity.edgeCount = 1;
    entity.vertexCount = vCount;
    entity.valid = isSubshapeValid(analysis.edgeValid, index);
    document.entities.push_back(std::move(entity));
    topologyShapes.emplace(edgeIds[idx], edge);
  }

  for (int index = 1; index <= topo.vertices.Extent(); ++index)
  {
    const std::size_t idx = static_cast<std::size_t>(index);
    const TopoDS_Shape& vertex = topo.vertices.FindKey(index);
    const std::string id = topologyId(document.revision, owner.id, "vertex", index);
    const int parentEdge = topo.vertexParentEdge[idx];

    domain::GeometryEntity entity;
    entity.id = id;
    entity.parentId = parentEdge > 0 ? edgeIds[static_cast<std::size_t>(parentEdge)] : owner.id;
    entity.name = "Vertex " + std::to_string(index);
    entity.kind = domain::GeometryKind::Vertex;
    entity.color = owner.color;
    entity.vertexCount = 1;
    entity.valid = isSubshapeValid(analysis.vertexValid, index);
    document.entities.push_back(std::move(entity));
    topologyShapes.emplace(id, vertex);
  }
}

void computeModelBoundsAndWarnings(domain::GeometryDocument& document,
                                   const std::vector<OccShapeRecord>& records,
                                   bool checkSourceUnits)
{
  Bnd_Box modelBox;
  if (records.size() > 1)
  {
    std::vector<Bnd_Box> perRecordBoxes(records.size());
    OSD_Parallel::For(0, static_cast<int>(records.size()), [&](int idx) {
      const auto& record = records[static_cast<std::size_t>(idx)];
      if (!record.shape.IsNull())
      {
        BRepBndLib::AddOptimal(record.shape, perRecordBoxes[static_cast<std::size_t>(idx)],
                               true, false);
      }
    });
    for (const auto& box : perRecordBoxes)
    {
      if (!box.IsVoid())
      {
        modelBox.Add(box);
      }
    }
  }
  else
  {
    for (const auto& record : records)
    {
      if (!record.shape.IsNull())
      {
        BRepBndLib::AddOptimal(record.shape, modelBox, true, false);
      }
    }
  }
  if (!modelBox.IsVoid())
  {
    double minX = 0.0;
    double minY = 0.0;
    double minZ = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    double maxZ = 0.0;
    modelBox.Get(minX, minY, minZ, maxX, maxY, maxZ);
    if (std::isfinite(minX) && std::isfinite(minY) && std::isfinite(minZ)
        && std::isfinite(maxX) && std::isfinite(maxY) && std::isfinite(maxZ))
    {
      document.modelBoundsMm = {minX, minY, minZ, maxX, maxY, maxZ, true};
      const double maxExtent = std::max({maxX - minX, maxY - minY, maxZ - minZ});
      if (maxExtent > 1.0e6)
      {
        document.scaleWarnings.emplace_back("ABNORMAL_SCALE_LARGE");
      }
      else if (maxExtent > 0.0 && maxExtent < 1.0e-3)
      {
        document.scaleWarnings.emplace_back("ABNORMAL_SCALE_SMALL");
      }
    }
  }
  if (checkSourceUnits)
  {
    if (document.sourceLengthUnits.empty())
    {
      document.scaleWarnings.emplace_back("SOURCE_UNIT_UNKNOWN");
    }
    else
    {
      for (const auto& unit : document.sourceLengthUnits)
      {
        if (!std::isfinite(unit.millimetersPerUnit) || unit.millimetersPerUnit <= 0.0)
        {
          document.scaleWarnings.emplace_back("ABNORMAL_UNIT_SCALE");
          break;
        }
      }
    }
  }
}
}

std::shared_ptr<OccPreparedGeometry> describeOccXcafDocument(
  const occ::handle<TDocStd_Document>& document,
  domain::GeometryRevision revision,
  const std::string& sourceName,
  std::vector<domain::GeometryDocument::SourceLengthUnit> sourceLengthUnits,
  bool checkSourceUnits,
  domain::GeometryImportTimings* timings)
{
  const auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  };
  auto prepared = std::make_shared<OccPreparedGeometry>();
  prepared->xcaf = document;
  auto& domainDocument = prepared->document;
  domainDocument.revision = revision;
  domainDocument.sourceName = sourceName;
  domainDocument.sourceLengthUnits = std::move(sourceLengthUnits);

  struct CollectedNode
  {
    domain::GeometryEntity entity;
    domain::GeometryDocument::LabelBinding binding;
    std::size_t parentRecIdx = static_cast<std::size_t>(-1);
    bool isAssembly = false;
    bool shapeNotNull = false;
    TopoDS_Shape shape;
    PartTopologyIndex topo;
    std::size_t analysisTaskIndex = static_cast<std::size_t>(-1);
  };

  struct AnalysisTask
  {
    std::size_t nodeIndex = 0;
  };

  struct XcafNodeRecord
  {
    std::size_t entityIndex = 0;
    std::size_t parentRecordIndex = static_cast<std::size_t>(-1);
    bool isAssembly = false;
    bool shapeNotNull = false;
    bool hasChildNode = false;
    bool allChildrenValid = true;
    TopoDS_Shape shape;
  };

  std::vector<std::string> idsByDepth;
  std::vector<std::size_t> recordIdxByDepth;
  std::vector<CollectedNode> collectedNodes;
  std::vector<AnalysisTask> analysisTasks;
  std::unordered_map<std::string, std::pair<std::size_t, std::size_t>> rigidDefTaskByLabel;

  std::vector<TopoDS_Shape> uniqueTessellationDefs;
  std::unordered_set<std::string> seenTessellationLabels;
  std::unordered_set<const TopoDS_TShape*> seenFaceTShapes;
  bool hasSharedFacesAcrossDefs = false;

  // Phase 1: Traverse XCAF hierarchy and collect per-part topology & deduplicated analysis tasks.
  const auto phase1Start = std::chrono::steady_clock::now();
  std::size_t nodeIndex = 0;
  for (XCAFPrs_DocumentExplorer explorer(document, XCAFPrs_DocumentExplorerFlags_None);
       explorer.More(); explorer.Next(), ++nodeIndex)
  {
    const XCAFPrs_DocumentNode& node = explorer.Current();
    const int depth = std::max(0, explorer.CurrentDepth());
    if (idsByDepth.size() <= static_cast<std::size_t>(depth))
    {
      idsByDepth.resize(static_cast<std::size_t>(depth) + 1);
      recordIdxByDepth.resize(static_cast<std::size_t>(depth) + 1, static_cast<std::size_t>(-1));
    }
    const std::string parentId = depth > 0 ? idsByDepth[static_cast<std::size_t>(depth - 1)]
                                           : std::string();
    const std::size_t parentRecIdx = depth > 0
      ? recordIdxByDepth[static_cast<std::size_t>(depth - 1)]
      : static_cast<std::size_t>(-1);
    idsByDepth[static_cast<std::size_t>(depth)] = node.Id.ToCString();

    const TopoDS_Shape defShape = XCAFDoc_ShapeTool::GetShape(node.RefLabel);
    TopoDS_Shape shape = defShape;
    if (!shape.IsNull())
    {
      shape.Location(node.Location);
    }

    TCollection_AsciiString definitionLabelAscii;
    TDF_Tool::Entry(node.RefLabel, definitionLabelAscii);
    const std::string definitionLabel = definitionLabelAscii.ToCString();

    CollectedNode collected;
    collected.entity = makeNodeEntity(node, parentId, nodeIndex);
    collected.parentRecIdx = parentRecIdx;
    collected.isAssembly = node.IsAssembly;
    collected.shapeNotNull = !shape.IsNull();
    collected.shape = shape;

    collected.binding = {collected.entity.id, node.Id.ToCString(),
      definitionLabel, parentId, collected.entity.name, collected.entity.color,
      node.Style.IsVisible()};
    const gp_Trsf transform = node.LocalTrsf.Transformation();
    for (int row = 1; row <= 3; ++row)
    {
      for (int column = 1; column <= 4; ++column)
      {
        collected.binding.localTransform[static_cast<std::size_t>((row - 1) * 4 + (column - 1))] =
          transform.Value(row, column);
      }
    }

    const std::size_t recIdx = collectedNodes.size();
    recordIdxByDepth[static_cast<std::size_t>(depth)] = recIdx;

    if (!node.IsAssembly && !shape.IsNull())
    {
      collectTopologyRecursive(shape, 0, 0, 0, 0, 0, collected.topo);
      collected.entity.solidCount = static_cast<std::size_t>(collected.topo.solids.Extent());
      collected.entity.faceCount = static_cast<std::size_t>(collected.topo.faces.Extent());
      collected.entity.edgeCount = static_cast<std::size_t>(collected.topo.edges.Extent());
      collected.entity.vertexCount = static_cast<std::size_t>(collected.topo.vertices.Extent());

      const bool rigid = isRigidDirectLocation(node.Location);
      if (rigid)
      {
        const auto cachedIt = rigidDefTaskByLabel.find(definitionLabel);
        if (cachedIt != rigidDefTaskByLabel.end()
            && cachedIt->second.second == collected.entity.solidCount)
        {
          collected.analysisTaskIndex = cachedIt->second.first;
        }
        else
        {
          const std::size_t taskIdx = analysisTasks.size();
          analysisTasks.push_back({recIdx});
          rigidDefTaskByLabel[definitionLabel] = {taskIdx, collected.entity.solidCount};
          collected.analysisTaskIndex = taskIdx;
        }
      }
      else
      {
        const std::size_t taskIdx = analysisTasks.size();
        analysisTasks.push_back({recIdx});
        collected.analysisTaskIndex = taskIdx;
      }

      if (seenTessellationLabels.insert(definitionLabel).second)
      {
        uniqueTessellationDefs.push_back(defShape);
        if (!hasSharedFacesAcrossDefs)
        {
          for (int fi = 1; fi <= collected.topo.faces.Extent(); ++fi)
          {
            const TopoDS_TShape* facePtr = collected.topo.faces.FindKey(fi).TShape().get();
            if (!seenFaceTShapes.insert(facePtr).second)
            {
              hasSharedFacesAcrossDefs = true;
              break;
            }
          }
        }
      }
    }

    collectedNodes.push_back(std::move(collected));
  }
  if (timings)
  {
    timings->xcafTraversalMs = elapsedMs(phase1Start);
  }

  // Phase 2a: Run BRepCheck_Analyzer (parallel) and VolumeProperties across unique Part tasks.
  const auto phase2aStart = std::chrono::steady_clock::now();
  std::vector<PartAnalysisSummary> taskResults(analysisTasks.size());
  if (analysisTasks.size() > 1)
  {
    OSD_Parallel::For(0, static_cast<int>(analysisTasks.size()), [&](int tIdx) {
      const auto& cn = collectedNodes[analysisTasks[static_cast<std::size_t>(tIdx)].nodeIndex];
      taskResults[static_cast<std::size_t>(tIdx)] = analyzePartShape(cn.shape, cn.topo);
    });
  }
  else if (analysisTasks.size() == 1)
  {
    const auto& cn = collectedNodes[analysisTasks[0].nodeIndex];
    taskResults[0] = analyzePartShape(cn.shape, cn.topo);
  }
  if (timings)
  {
    timings->partAnalysisMs = elapsedMs(phase2aStart);
  }

  // Phase 2b: Pre-tessellate unique Part definitions in parallel off the UI thread.
  const auto phase2bStart = std::chrono::steady_clock::now();
  BRepMesh_IncrementalMesh::SetParallelDefault(true);
  if (!hasSharedFacesAcrossDefs && uniqueTessellationDefs.size() > 1)
  {
    OSD_Parallel::For(0, static_cast<int>(uniqueTessellationDefs.size()), [&](int idx) {
      preTessellateShape(uniqueTessellationDefs[static_cast<std::size_t>(idx)]);
    });
  }
  else
  {
    for (const auto& defShape : uniqueTessellationDefs)
    {
      preTessellateShape(defShape);
    }
  }
  if (timings)
  {
    timings->preTessellationMs = elapsedMs(phase2bStart);
  }

  // Phase 3: Materialize domain entities and topology index in deterministic traversal order.
  const auto phase3Start = std::chrono::steady_clock::now();
  std::vector<XcafNodeRecord> xcafNodes;
  xcafNodes.reserve(collectedNodes.size());
  domainDocument.xcafLabels.reserve(collectedNodes.size());

  for (auto& cn : collectedNodes)
  {
    const PartAnalysisSummary* analysisPtr = nullptr;
    if (!cn.isAssembly && cn.shapeNotNull && cn.analysisTaskIndex < taskResults.size())
    {
      analysisPtr = &taskResults[cn.analysisTaskIndex];
      cn.entity.valid = analysisPtr->partValid;
      cn.entity.volume = analysisPtr->partVolume;
    }

    const std::size_t entityIdx = domainDocument.entities.size();
    domainDocument.entities.push_back(cn.entity);

    xcafNodes.push_back({entityIdx, cn.parentRecIdx, cn.isAssembly, cn.shapeNotNull, false, true,
      cn.isAssembly ? cn.shape : TopoDS_Shape{}});

    domainDocument.xcafLabels.push_back(std::move(cn.binding));

    if (!cn.isAssembly && cn.shapeNotNull && analysisPtr != nullptr)
    {
      domainDocument.solidCount += cn.entity.solidCount;
      domainDocument.shellCount += static_cast<std::size_t>(cn.topo.shells.Extent());
      domainDocument.faceCount += cn.entity.faceCount;
      domainDocument.wireCount += static_cast<std::size_t>(cn.topo.wires.Extent());
      domainDocument.edgeCount += cn.entity.edgeCount;
      domainDocument.vertexCount += cn.entity.vertexCount;
      appendTopologyEntities(
        domainDocument, cn.entity, cn.topo, *analysisPtr, prepared->topologyShapes);

      OccShapeRecord record;
      record.id = cn.entity.id;
      record.shape = cn.shape;
      record.color = Quantity_Color(
        cn.entity.color.red, cn.entity.color.green, cn.entity.color.blue, Quantity_TOC_sRGB);
      prepared->records.push_back(std::move(record));
    }
  }

  // Roll up counts, volume, and validity bottom-up from Parts into parent Assemblies
  // without re-running BRepCheck_Analyzer or TopExp::MapShapes on Assembly compounds.
  for (std::size_t i = xcafNodes.size(); i > 0; --i)
  {
    auto& rec = xcafNodes[i - 1];
    auto& entity = domainDocument.entities[rec.entityIndex];
    if (rec.isAssembly)
    {
      if (rec.hasChildNode)
      {
        entity.valid = rec.shapeNotNull && rec.allChildrenValid;
      }
      else if (rec.shapeNotNull)
      {
        PartTopologyIndex emptyAsmTopo;
        collectTopologyRecursive(rec.shape, 0, 0, 0, 0, 0, emptyAsmTopo);
        const PartAnalysisSummary summary = analyzePartShape(rec.shape, emptyAsmTopo);
        entity.solidCount = static_cast<std::size_t>(emptyAsmTopo.solids.Extent());
        entity.faceCount = static_cast<std::size_t>(emptyAsmTopo.faces.Extent());
        entity.edgeCount = static_cast<std::size_t>(emptyAsmTopo.edges.Extent());
        entity.vertexCount = static_cast<std::size_t>(emptyAsmTopo.vertices.Extent());
        entity.volume = summary.partVolume;
        entity.valid = summary.partValid;
      }
    }
    if (rec.parentRecordIndex < xcafNodes.size())
    {
      auto& parentRec = xcafNodes[rec.parentRecordIndex];
      auto& parentEntity = domainDocument.entities[parentRec.entityIndex];
      parentRec.hasChildNode = true;
      parentRec.allChildrenValid = parentRec.allChildrenValid && entity.valid;
      parentEntity.solidCount += entity.solidCount;
      parentEntity.faceCount += entity.faceCount;
      parentEntity.edgeCount += entity.edgeCount;
      parentEntity.vertexCount += entity.vertexCount;
      parentEntity.volume += entity.volume;
    }
  }

  if (prepared->records.empty())
  {
    if (timings)
    {
      timings->domainMaterializationMs = elapsedMs(phase3Start);
    }
    return nullptr;
  }
  computeModelBoundsAndWarnings(domainDocument, prepared->records, checkSourceUnits);
  if (timings)
  {
    timings->domainMaterializationMs = elapsedMs(phase3Start);
  }
  return prepared;
}

bool serializeOccXcafToBytes(
  const occ::handle<TDocStd_Document>& document,
  std::vector<std::uint8_t>& outBytes)
{
  outBytes.clear();
  if (document.IsNull())
  {
    return false;
  }
  try
  {
    std::ostringstream stream(std::ios::binary);
    BinXCAFDrivers_DocumentStorageDriver writer;
    writer.SetFormat("BinXCAF");
    writer.SetIsError(false);
    writer.SetStoreStatus(PCDM_SS_OK);
    writer.Write(document, stream, Message_ProgressRange());
    if (writer.GetStoreStatus() != PCDM_SS_OK || !stream.good())
    {
      return false;
    }
    const std::string data = stream.str();
    outBytes.assign(reinterpret_cast<const std::uint8_t*>(data.data()),
                    reinterpret_cast<const std::uint8_t*>(data.data()) + data.size());
    return !outBytes.empty();
  }
  catch (const Standard_Failure&)
  {
    outBytes.clear();
    return false;
  }
}

occ::handle<TDocStd_Document> deserializeOccXcafFromBytes(
  const std::vector<std::uint8_t>& bytes)
{
  if (bytes.empty())
  {
    return {};
  }
  try
  {
    std::istringstream stream(
      std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
      std::ios::binary);
    occ::handle<Storage_Data> storage;
    if (PCDM_ReadWriter::FileFormat(stream, storage) != "BinXCAF")
    {
      return {};
    }
    const occ::handle<TDocStd_Document> document = new TDocStd_Document("BinXCAF");
    const occ::handle<TDocStd_Application> application = new TDocStd_Application();
    document->Open(application);
    BinXCAFDrivers_DocumentRetrievalDriver reader;
    reader.Read(stream, storage, document, application);
    double lengthUnit = 0.0;
    if (reader.GetStatus() != PCDM_RS_OK || stream.bad()
        || !XCAFDoc_DocumentTool::GetLengthUnit(document, lengthUnit, UnitsMethods_LengthUnit_Millimeter)
        || lengthUnit != 1.0)
    {
      return {};
    }
    return document;
  }
  catch (const Standard_Failure&)
  {
    return {};
  }
}
}
