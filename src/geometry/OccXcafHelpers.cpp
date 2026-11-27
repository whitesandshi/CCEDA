#include "geometry/OccXcafHelpers.h"

#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BinXCAFDrivers_DocumentRetrievalDriver.hxx>
#include <BinXCAFDrivers_DocumentStorageDriver.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <NCollection_IndexedMap.hxx>
#include <PCDM_ReadWriter.hxx>
#include <Standard_Failure.hxx>
#include <TCollection_AsciiString.hxx>
#include <TDF_Tool.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Application.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <UnitsMethods.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <XCAFPrs_DocumentExplorer.hxx>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

namespace cceda::geometry
{
namespace
{
using ShapeAncestors = NCollection_IndexedDataMap<TopoDS_Shape,
  NCollection_List<TopoDS_Shape>, TopTools_ShapeMapHasher>;
using ShapeMap = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;

std::size_t uniqueSubshapeCount(const TopoDS_Shape& shape, TopAbs_ShapeEnum kind)
{
  ShapeMap shapes;
  TopExp::MapShapes(shape, kind, shapes);
  return static_cast<std::size_t>(shapes.Extent());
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

domain::GeometryEntity makeEntity(const XCAFPrs_DocumentNode& node,
                                  const TopoDS_Shape& shape,
                                  const std::string& parentId,
                                  std::size_t index)
{
  domain::GeometryEntity entity;
  entity.id = node.Id.ToCString();
  entity.parentId = parentId;
  entity.name = nodeName(node, index);
  entity.solidCount = uniqueSubshapeCount(shape, TopAbs_SOLID);
  entity.faceCount = uniqueSubshapeCount(shape, TopAbs_FACE);
  entity.edgeCount = uniqueSubshapeCount(shape, TopAbs_EDGE);
  entity.vertexCount = uniqueSubshapeCount(shape, TopAbs_VERTEX);
  entity.kind = node.IsAssembly ? domain::GeometryKind::Assembly : domain::GeometryKind::Part;
  entity.valid = !shape.IsNull() && BRepCheck_Analyzer(shape).IsValid();
  entity.meshable = false;

  if (entity.solidCount > 0)
  {
    GProp_GProps properties;
    BRepGProp::VolumeProperties(shape, properties);
    entity.volume = std::abs(properties.Mass());
  }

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
  return "geometry/" + std::to_string(revision) + "/" + ownerId + "/"
    + kind + "/" + std::to_string(index);
}

domain::GeometryEntity makeTopologyEntity(const TopoDS_Shape& shape,
                                          domain::GeometryKind kind,
                                          std::string id,
                                          std::string parentId,
                                          std::string name,
                                          const domain::GeometryColor& color)
{
  domain::GeometryEntity entity;
  entity.id = std::move(id);
  entity.parentId = std::move(parentId);
  entity.name = std::move(name);
  entity.kind = kind;
  entity.color = color;
  entity.solidCount = uniqueSubshapeCount(shape, TopAbs_SOLID);
  entity.faceCount = uniqueSubshapeCount(shape, TopAbs_FACE);
  entity.edgeCount = uniqueSubshapeCount(shape, TopAbs_EDGE);
  entity.vertexCount = uniqueSubshapeCount(shape, TopAbs_VERTEX);
  entity.valid = BRepCheck_Analyzer(shape).IsValid();
  entity.meshable = kind == domain::GeometryKind::Solid && entity.valid;
  if (kind == domain::GeometryKind::Solid)
  {
    GProp_GProps properties;
    BRepGProp::VolumeProperties(shape, properties);
    entity.volume = std::abs(properties.Mass());
  }
  return entity;
}

std::string firstAncestorId(const TopoDS_Shape& shape,
                            const ShapeAncestors& ancestors,
                            const ShapeMap& parentShapes,
                            const std::vector<std::string>& parentIds,
                            const std::string& fallback)
{
  if (!ancestors.Contains(shape))
  {
    return fallback;
  }
  const NCollection_List<TopoDS_Shape>& candidates = ancestors.FindFromKey(shape);
  if (candidates.IsEmpty())
  {
    return fallback;
  }
  const int parentIndex = parentShapes.FindIndex(candidates.First());
  return parentIndex > 0 ? parentIds[static_cast<std::size_t>(parentIndex)] : fallback;
}

void appendTopologyEntities(domain::GeometryDocument& document,
                            const domain::GeometryEntity& owner,
                            const TopoDS_Shape& shape,
                            std::unordered_map<std::string, TopoDS_Shape>& topologyShapes)
{
  ShapeMap solids;
  ShapeMap shells;
  ShapeMap faces;
  ShapeMap wires;
  ShapeMap edges;
  ShapeMap vertices;
  TopExp::MapShapes(shape, TopAbs_SOLID, solids);
  TopExp::MapShapes(shape, TopAbs_SHELL, shells);
  TopExp::MapShapes(shape, TopAbs_FACE, faces);
  TopExp::MapShapes(shape, TopAbs_WIRE, wires);
  TopExp::MapShapes(shape, TopAbs_EDGE, edges);
  TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);

  std::vector<std::string> solidIds(static_cast<std::size_t>(solids.Extent()) + 1);
  for (int index = 1; index <= solids.Extent(); ++index)
  {
    const TopoDS_Shape& solid = solids.FindKey(index);
    solidIds[static_cast<std::size_t>(index)] =
      topologyId(document.revision, owner.id, "solid", index);
    topologyShapes.emplace(solidIds[static_cast<std::size_t>(index)], solid);
    document.entities.push_back(makeTopologyEntity(
      solid,
      domain::GeometryKind::Solid,
      solidIds[static_cast<std::size_t>(index)],
      owner.id,
      "Solid " + std::to_string(index),
      owner.color));
  }

  ShapeAncestors shellAncestors;
  TopExp::MapShapesAndAncestors(shape, TopAbs_SHELL, TopAbs_SOLID, shellAncestors);
  for (int index = 1; index <= shells.Extent(); ++index)
  {
    const TopoDS_Shape& shell = shells.FindKey(index);
    const std::string id = topologyId(document.revision, owner.id, "shell", index);
    document.entities.push_back(makeTopologyEntity(
      shell,
      domain::GeometryKind::Shell,
      id,
      firstAncestorId(shell, shellAncestors, solids, solidIds, owner.id),
      "Shell " + std::to_string(index),
      owner.color));
    topologyShapes.emplace(id, shell);
  }

  ShapeAncestors faceAncestors;
  TopExp::MapShapesAndAncestors(shape, TopAbs_FACE, TopAbs_SOLID, faceAncestors);
  std::vector<std::string> faceIds(static_cast<std::size_t>(faces.Extent()) + 1);
  for (int index = 1; index <= faces.Extent(); ++index)
  {
    const TopoDS_Shape& face = faces.FindKey(index);
    std::string parentId = firstAncestorId(
      face, faceAncestors, solids, solidIds, owner.id);
    faceIds[static_cast<std::size_t>(index)] =
      topologyId(document.revision, owner.id, "face", index);
    document.entities.push_back(makeTopologyEntity(
      face,
      domain::GeometryKind::Face,
      faceIds[static_cast<std::size_t>(index)],
      std::move(parentId),
      "Face " + std::to_string(index),
      owner.color));
    topologyShapes.emplace(document.entities.back().id, face);
  }

  ShapeAncestors wireAncestors;
  TopExp::MapShapesAndAncestors(shape, TopAbs_WIRE, TopAbs_FACE, wireAncestors);
  for (int index = 1; index <= wires.Extent(); ++index)
  {
    const TopoDS_Shape& wire = wires.FindKey(index);
    const std::string id = topologyId(document.revision, owner.id, "wire", index);
    document.entities.push_back(makeTopologyEntity(
      wire,
      domain::GeometryKind::Wire,
      id,
      firstAncestorId(wire, wireAncestors, faces, faceIds, owner.id),
      "Wire " + std::to_string(index),
      owner.color));
    topologyShapes.emplace(id, wire);
  }

  ShapeAncestors edgeAncestors;
  TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, edgeAncestors);
  std::vector<std::string> edgeIds(static_cast<std::size_t>(edges.Extent()) + 1);
  for (int index = 1; index <= edges.Extent(); ++index)
  {
    const TopoDS_Shape& edge = edges.FindKey(index);
    edgeIds[static_cast<std::size_t>(index)] =
      topologyId(document.revision, owner.id, "edge", index);
    document.entities.push_back(makeTopologyEntity(
      edge,
      domain::GeometryKind::Edge,
      edgeIds[static_cast<std::size_t>(index)],
      firstAncestorId(edge, edgeAncestors, faces, faceIds, owner.id),
      "Edge " + std::to_string(index),
      owner.color));
    topologyShapes.emplace(document.entities.back().id, edge);
  }

  ShapeAncestors vertexAncestors;
  TopExp::MapShapesAndAncestors(shape, TopAbs_VERTEX, TopAbs_EDGE, vertexAncestors);
  for (int index = 1; index <= vertices.Extent(); ++index)
  {
    const TopoDS_Shape& vertex = vertices.FindKey(index);
    const std::string id = topologyId(document.revision, owner.id, "vertex", index);
    document.entities.push_back(makeTopologyEntity(
      vertex,
      domain::GeometryKind::Vertex,
      id,
      firstAncestorId(vertex, vertexAncestors, edges, edgeIds, owner.id),
      "Vertex " + std::to_string(index),
      owner.color));
    topologyShapes.emplace(id, vertex);
  }
}

void computeModelBoundsAndWarnings(domain::GeometryDocument& document,
                                   const std::vector<OccShapeRecord>& records,
                                   bool checkSourceUnits)
{
  Bnd_Box modelBox;
  for (const auto& record : records)
  {
    if (!record.shape.IsNull())
    {
      BRepBndLib::AddOptimal(record.shape, modelBox, false, false);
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
  bool checkSourceUnits)
{
  auto prepared = std::make_shared<OccPreparedGeometry>();
  prepared->xcaf = document;
  auto& domainDocument = prepared->document;
  domainDocument.revision = revision;
  domainDocument.sourceName = sourceName;
  domainDocument.sourceLengthUnits = std::move(sourceLengthUnits);

  std::vector<std::string> idsByDepth;
  std::size_t nodeIndex = 0;
  for (XCAFPrs_DocumentExplorer explorer(document, XCAFPrs_DocumentExplorerFlags_None);
       explorer.More(); explorer.Next(), ++nodeIndex)
  {
    const XCAFPrs_DocumentNode& node = explorer.Current();
    const int depth = std::max(0, explorer.CurrentDepth());
    if (idsByDepth.size() <= static_cast<std::size_t>(depth))
    {
      idsByDepth.resize(static_cast<std::size_t>(depth) + 1);
    }
    const std::string parentId = depth > 0 ? idsByDepth[static_cast<std::size_t>(depth - 1)]
                                           : std::string();
    idsByDepth[static_cast<std::size_t>(depth)] = node.Id.ToCString();

    TopoDS_Shape shape = XCAFDoc_ShapeTool::GetShape(node.RefLabel);
    if (!shape.IsNull())
    {
      shape.Location(node.Location);
    }

    domain::GeometryEntity entity = makeEntity(node, shape, parentId, nodeIndex);
    domainDocument.entities.push_back(entity);
    TCollection_AsciiString definitionLabel;
    TDF_Tool::Entry(node.RefLabel, definitionLabel);
    domain::GeometryDocument::LabelBinding binding{entity.id, node.Id.ToCString(),
      definitionLabel.ToCString(), parentId, entity.name, entity.color, node.Style.IsVisible()};
    const gp_Trsf transform = node.LocalTrsf.Transformation();
    for (int row = 1; row <= 3; ++row)
    {
      for (int column = 1; column <= 4; ++column)
      {
        binding.localTransform[static_cast<std::size_t>((row - 1) * 4 + (column - 1))] =
          transform.Value(row, column);
      }
    }
    domainDocument.xcafLabels.push_back(std::move(binding));

    if (!node.IsAssembly && !shape.IsNull())
    {
      domainDocument.solidCount += entity.solidCount;
      domainDocument.shellCount += uniqueSubshapeCount(shape, TopAbs_SHELL);
      domainDocument.faceCount += entity.faceCount;
      domainDocument.wireCount += uniqueSubshapeCount(shape, TopAbs_WIRE);
      domainDocument.edgeCount += entity.edgeCount;
      domainDocument.vertexCount += entity.vertexCount;
      appendTopologyEntities(domainDocument, entity, shape, prepared->topologyShapes);

      OccShapeRecord record;
      record.id = entity.id;
      record.shape = shape;
      record.color = Quantity_Color(
        entity.color.red, entity.color.green, entity.color.blue, Quantity_TOC_sRGB);
      prepared->records.push_back(std::move(record));
    }
  }

  if (prepared->records.empty())
  {
    return nullptr;
  }
  computeModelBoundsAndWarnings(domainDocument, prepared->records, checkSourceUnits);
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
