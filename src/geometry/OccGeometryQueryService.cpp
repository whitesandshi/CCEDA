#include "geometry/OccGeometryQueryService.h"

#include "geometry/OccGeometryRepository.h"

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>
#include <GeomAbs_CurveType.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <NCollection_IndexedDataMap.hxx>
#include <NCollection_IndexedMap.hxx>
#include <Standard_Failure.hxx>
#include <TopAbs_Orientation.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <gp_Pnt.hxx>

#include <cmath>
#include <utility>

namespace cceda::geometry
{
namespace
{
using ShapeMap = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;
using ShapeAncestors = NCollection_IndexedDataMap<TopoDS_Shape,
  NCollection_List<TopoDS_Shape>, TopTools_ShapeMapHasher>;

constexpr const char* kPropertyError = "GEOMETRY_PROPERTY_COMPUTATION_FAILED";

std::size_t uniqueCount(const TopoDS_Shape& shape, TopAbs_ShapeEnum kind)
{
  ShapeMap map;
  TopExp::MapShapes(shape, kind, map);
  return static_cast<std::size_t>(map.Extent());
}

std::size_t usageCount(const TopoDS_Shape& shape, TopAbs_ShapeEnum kind)
{
  std::size_t count = 0;
  for (TopExp_Explorer explorer(shape, kind); explorer.More(); explorer.Next())
  {
    ++count;
  }
  return count;
}

domain::PropertyField<domain::GeometryBounds> computeBounds(const TopoDS_Shape& shape)
{
  domain::PropertyField<domain::GeometryBounds> field;
  try
  {
    Bnd_Box box;
    BRepBndLib::AddOptimal(shape, box, false, false);
    if (box.IsVoid())
    {
      field.errorCode = kPropertyError;
      return field;
    }
    double minX = 0.0;
    double minY = 0.0;
    double minZ = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    double maxZ = 0.0;
    box.Get(minX, minY, minZ, maxX, maxY, maxZ);
    if (!std::isfinite(minX) || !std::isfinite(minY) || !std::isfinite(minZ)
        || !std::isfinite(maxX) || !std::isfinite(maxY) || !std::isfinite(maxZ))
    {
      field.errorCode = kPropertyError;
      return field;
    }
    field.available = true;
    field.value = {minX, minY, minZ, maxX, maxY, maxZ, true};
  }
  catch (const Standard_Failure&)
  {
    field.available = false;
    field.errorCode = kPropertyError;
  }
  return field;
}

std::size_t countShellOpenEdges(const TopoDS_Shape& shell)
{
  ShapeAncestors edgeFaces;
  TopExp::MapShapesAndAncestors(shell, TopAbs_EDGE, TopAbs_FACE, edgeFaces);
  std::size_t openEdges = 0;
  for (int index = 1; index <= edgeFaces.Extent(); ++index)
  {
    const TopoDS_Edge edge = TopoDS::Edge(edgeFaces.FindKey(index));
    if (BRep_Tool::Degenerated(edge))
    {
      continue;
    }
    if (edgeFaces.FindFromIndex(index).Extent() == 1)
    {
      ++openEdges;
    }
  }
  return openEdges;
}

domain::GeometrySurfaceType mapSurfaceType(GeomAbs_SurfaceType type) noexcept
{
  using domain::GeometrySurfaceType;
  switch (type)
  {
  case GeomAbs_Plane: return GeometrySurfaceType::Plane;
  case GeomAbs_Cylinder: return GeometrySurfaceType::Cylinder;
  case GeomAbs_Cone: return GeometrySurfaceType::Cone;
  case GeomAbs_Sphere: return GeometrySurfaceType::Sphere;
  case GeomAbs_Torus: return GeometrySurfaceType::Torus;
  case GeomAbs_BezierSurface: return GeometrySurfaceType::BezierSurface;
  case GeomAbs_BSplineSurface: return GeometrySurfaceType::BSplineSurface;
  case GeomAbs_SurfaceOfRevolution: return GeometrySurfaceType::SurfaceOfRevolution;
  case GeomAbs_SurfaceOfExtrusion: return GeometrySurfaceType::SurfaceOfExtrusion;
  case GeomAbs_OffsetSurface: return GeometrySurfaceType::OffsetSurface;
  default: return GeometrySurfaceType::OtherSurface;
  }
}

domain::GeometryCurveType mapCurveType(GeomAbs_CurveType type) noexcept
{
  using domain::GeometryCurveType;
  switch (type)
  {
  case GeomAbs_Line: return GeometryCurveType::Line;
  case GeomAbs_Circle: return GeometryCurveType::Circle;
  case GeomAbs_Ellipse: return GeometryCurveType::Ellipse;
  case GeomAbs_Hyperbola: return GeometryCurveType::Hyperbola;
  case GeomAbs_Parabola: return GeometryCurveType::Parabola;
  case GeomAbs_BezierCurve: return GeometryCurveType::BezierCurve;
  case GeomAbs_BSplineCurve: return GeometryCurveType::BSplineCurve;
  case GeomAbs_OffsetCurve: return GeometryCurveType::OffsetCurve;
  default: return GeometryCurveType::OtherCurve;
  }
}

domain::GeometryOrientation mapOrientation(TopAbs_Orientation orientation) noexcept
{
  using domain::GeometryOrientation;
  switch (orientation)
  {
  case TopAbs_REVERSED: return GeometryOrientation::Reversed;
  case TopAbs_INTERNAL: return GeometryOrientation::Internal;
  case TopAbs_EXTERNAL: return GeometryOrientation::External;
  case TopAbs_FORWARD:
  default: return GeometryOrientation::Forward;
  }
}

domain::SolidProperties inspectSolid(const TopoDS_Shape& shape)
{
  domain::SolidProperties props;
  props.uniqueFaceCount = uniqueCount(shape, TopAbs_FACE);
  props.uniqueEdgeCount = uniqueCount(shape, TopAbs_EDGE);
  props.uniqueVertexCount = uniqueCount(shape, TopAbs_VERTEX);
  props.boundsMm = computeBounds(shape);

  try
  {
    GProp_GProps gprops;
    BRepGProp::VolumeProperties(shape, gprops);
    const double volume = std::abs(gprops.Mass());
    if (std::isfinite(volume))
    {
      props.volumeMm3.available = true;
      props.volumeMm3.value = volume;
    }
    else
    {
      props.volumeMm3.errorCode = kPropertyError;
    }
  }
  catch (const Standard_Failure&)
  {
    props.volumeMm3.errorCode = kPropertyError;
  }

  try
  {
    std::size_t shellCount = 0;
    std::size_t openEdges = 0;
    for (TopExp_Explorer shells(shape, TopAbs_SHELL); shells.More(); shells.Next())
    {
      ++shellCount;
      openEdges += countShellOpenEdges(shells.Current());
    }
    props.closed.available = true;
    props.closed.value = shellCount > 0 && openEdges == 0;
  }
  catch (const Standard_Failure&)
  {
    props.closed.errorCode = kPropertyError;
  }

  try
  {
    props.valid = BRepCheck_Analyzer(shape).IsValid();
  }
  catch (const Standard_Failure&)
  {
    props.valid = false;
  }
  return props;
}

domain::ShellProperties inspectShell(const TopoDS_Shape& shape)
{
  domain::ShellProperties props;
  props.faceCount = uniqueCount(shape, TopAbs_FACE);
  props.edgeCount = uniqueCount(shape, TopAbs_EDGE);
  props.vertexCount = uniqueCount(shape, TopAbs_VERTEX);
  props.boundsMm = computeBounds(shape);

  try
  {
    GProp_GProps gprops;
    BRepGProp::SurfaceProperties(shape, gprops);
    const double area = std::abs(gprops.Mass());
    if (std::isfinite(area))
    {
      props.areaMm2.available = true;
      props.areaMm2.value = area;
    }
    else
    {
      props.areaMm2.errorCode = kPropertyError;
    }
  }
  catch (const Standard_Failure&)
  {
    props.areaMm2.errorCode = kPropertyError;
  }

  try
  {
    const std::size_t openEdges = countShellOpenEdges(shape);
    props.openEdgeCount.available = true;
    props.openEdgeCount.value = openEdges;
    props.closed.available = true;
    props.closed.value = props.faceCount > 0 && openEdges == 0;
  }
  catch (const Standard_Failure&)
  {
    props.openEdgeCount.errorCode = kPropertyError;
    props.closed.errorCode = kPropertyError;
  }
  return props;
}

domain::FaceProperties inspectFace(const TopoDS_Shape& shape)
{
  domain::FaceProperties props;
  props.uniqueEdgeCount = uniqueCount(shape, TopAbs_EDGE);
  props.usageEdgeCount = usageCount(shape, TopAbs_EDGE);
  props.uniqueVertexCount = uniqueCount(shape, TopAbs_VERTEX);
  props.usageVertexCount = usageCount(shape, TopAbs_VERTEX);
  props.orientation = mapOrientation(shape.Orientation());
  props.boundsMm = computeBounds(shape);

  try
  {
    GProp_GProps gprops;
    BRepGProp::SurfaceProperties(shape, gprops);
    const double area = std::abs(gprops.Mass());
    if (std::isfinite(area))
    {
      props.areaMm2.available = true;
      props.areaMm2.value = area;
    }
    else
    {
      props.areaMm2.errorCode = kPropertyError;
    }
  }
  catch (const Standard_Failure&)
  {
    props.areaMm2.errorCode = kPropertyError;
  }

  try
  {
    const BRepAdaptor_Surface surface(TopoDS::Face(shape), false);
    props.surfaceType.available = true;
    props.surfaceType.value = mapSurfaceType(surface.GetType());
  }
  catch (const Standard_Failure&)
  {
    props.surfaceType.errorCode = kPropertyError;
  }
  return props;
}

domain::WireProperties inspectWire(const TopoDS_Shape& shape)
{
  domain::WireProperties props;
  props.edgeCount = uniqueCount(shape, TopAbs_EDGE);
  props.vertexCount = uniqueCount(shape, TopAbs_VERTEX);

  try
  {
    GProp_GProps gprops;
    BRepGProp::LinearProperties(shape, gprops);
    const double length = std::abs(gprops.Mass());
    if (std::isfinite(length))
    {
      props.totalLengthMm.available = true;
      props.totalLengthMm.value = length;
    }
    else
    {
      props.totalLengthMm.errorCode = kPropertyError;
    }
  }
  catch (const Standard_Failure&)
  {
    props.totalLengthMm.errorCode = kPropertyError;
  }

  try
  {
    ShapeAncestors vertexEdges;
    TopExp::MapShapesAndAncestors(shape, TopAbs_VERTEX, TopAbs_EDGE, vertexEdges);
    bool hasOddVertex = false;
    for (int index = 1; index <= vertexEdges.Extent(); ++index)
    {
      if ((vertexEdges.FindFromIndex(index).Extent() % 2) != 0)
      {
        hasOddVertex = true;
        break;
      }
    }
    props.closed.available = true;
    props.closed.value = props.edgeCount > 0 && (shape.Closed() || !hasOddVertex);
  }
  catch (const Standard_Failure&)
  {
    props.closed.errorCode = kPropertyError;
  }
  return props;
}

domain::EdgeProperties inspectEdge(const TopoDS_Shape& shape)
{
  domain::EdgeProperties props;
  const TopoDS_Edge edge = TopoDS::Edge(shape);
  props.endpointCount = uniqueCount(shape, TopAbs_VERTEX);
  props.degenerated = BRep_Tool::Degenerated(edge);

  try
  {
    if (props.degenerated)
    {
      props.lengthMm.available = true;
      props.lengthMm.value = 0.0;
    }
    else
    {
      GProp_GProps gprops;
      BRepGProp::LinearProperties(shape, gprops);
      const double length = std::abs(gprops.Mass());
      if (std::isfinite(length))
      {
        props.lengthMm.available = true;
        props.lengthMm.value = length;
      }
      else
      {
        props.lengthMm.errorCode = kPropertyError;
      }
    }
  }
  catch (const Standard_Failure&)
  {
    props.lengthMm.errorCode = kPropertyError;
  }

  try
  {
    if (props.degenerated)
    {
      props.curveType.errorCode = "GEOMETRY_DEGENERATED_EDGE";
    }
    else
    {
      const BRepAdaptor_Curve curve(edge);
      props.curveType.available = true;
      props.curveType.value = mapCurveType(curve.GetType());
    }
  }
  catch (const Standard_Failure&)
  {
    props.curveType.errorCode = kPropertyError;
  }
  return props;
}

domain::VertexProperties inspectVertex(const TopoDS_Shape& shape)
{
  domain::VertexProperties props;
  const TopoDS_Vertex vertex = TopoDS::Vertex(shape);
  try
  {
    const gp_Pnt p = BRep_Tool::Pnt(vertex);
    if (std::isfinite(p.X()) && std::isfinite(p.Y()) && std::isfinite(p.Z()))
    {
      props.positionMm.available = true;
      props.positionMm.value = {p.X(), p.Y(), p.Z()};
    }
    else
    {
      props.positionMm.errorCode = kPropertyError;
    }
  }
  catch (const Standard_Failure&)
  {
    props.positionMm.errorCode = kPropertyError;
  }

  try
  {
    const double tol = BRep_Tool::Tolerance(vertex);
    if (std::isfinite(tol))
    {
      props.toleranceMm.available = true;
      props.toleranceMm.value = tol;
    }
    else
    {
      props.toleranceMm.errorCode = kPropertyError;
    }
  }
  catch (const Standard_Failure&)
  {
    props.toleranceMm.errorCode = kPropertyError;
  }
  return props;
}
}

OccGeometryQueryService::OccGeometryQueryService(
  std::shared_ptr<const OccGeometryRepository> repository)
  : repository_(std::move(repository))
{
}

domain::GeometryQueryResult OccGeometryQueryService::queryProperties(
  domain::GeometryRevision revision,
  const std::string& geometryId) const
{
  using domain::GeometryQueryStatus;
  if (revision == 0 || geometryId.empty())
  {
    return {GeometryQueryStatus::InvalidRequest};
  }
  if (!repository_)
  {
    return {GeometryQueryStatus::Unavailable};
  }

  const auto lookup = repository_->lookupTopologyShape(revision, geometryId);
  if (lookup.status == OccShapeLookupStatus::RevisionMismatch)
  {
    return {GeometryQueryStatus::RevisionMismatch};
  }
  if (lookup.status == OccShapeLookupStatus::NotFound)
  {
    return {GeometryQueryStatus::NotFound};
  }
  if (lookup.shape.IsNull())
  {
    return {GeometryQueryStatus::Unavailable};
  }

  domain::GeometryObjectProperties properties;
  properties.revision = revision;
  properties.geometryId = geometryId;

  switch (lookup.shape.ShapeType())
  {
  case TopAbs_SOLID:
    properties.solid = inspectSolid(lookup.shape);
    break;
  case TopAbs_SHELL:
    properties.shell = inspectShell(lookup.shape);
    break;
  case TopAbs_FACE:
    properties.face = inspectFace(lookup.shape);
    break;
  case TopAbs_WIRE:
    properties.wire = inspectWire(lookup.shape);
    break;
  case TopAbs_EDGE:
    properties.edge = inspectEdge(lookup.shape);
    break;
  case TopAbs_VERTEX:
    properties.vertex = inspectVertex(lookup.shape);
    break;
  default:
    return {GeometryQueryStatus::UnsupportedTarget};
  }

  return {GeometryQueryStatus::Found, std::move(properties)};
}
}
