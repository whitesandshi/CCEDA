#include "geometry/IGeometryQueryService.h"
#include "geometry/OccGeometryQueryService.h"
#include "geometry/OccGeometryRepository.h"

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pnt.hxx>

#include <cmath>
#include <iostream>
#include <memory>

namespace
{
int failures = 0;

void expect(bool condition, const char* message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

bool close(double left, double right, double tolerance = 1.0e-6)
{
  return std::abs(left - right) <= tolerance;
}
}

int main()
{
  using namespace cceda::domain;
  using namespace cceda::geometry;

  const TopoDS_Shape box = BRepPrimAPI_MakeBox(10.0, 20.0, 30.0).Shape();
  const TopoDS_Solid solid = TopoDS::Solid(TopExp_Explorer(box, TopAbs_SOLID).Current());
  const TopoDS_Shell shell = TopoDS::Shell(TopExp_Explorer(box, TopAbs_SHELL).Current());
  const TopoDS_Face face = TopoDS::Face(TopExp_Explorer(box, TopAbs_FACE).Current());
  const TopoDS_Wire wire = TopoDS::Wire(TopExp_Explorer(face, TopAbs_WIRE).Current());
  const TopoDS_Edge edge = TopoDS::Edge(TopExp_Explorer(wire, TopAbs_EDGE).Current());
  const TopoDS_Vertex vertex = TopoDS::Vertex(TopExp_Explorer(edge, TopAbs_VERTEX).Current());

  BRep_Builder builder;
  TopoDS_Shell openShell;
  builder.MakeShell(openShell);
  builder.Add(openShell, face);

  TopoDS_Edge degeneratedEdge;
  builder.MakeEdge(degeneratedEdge);
  builder.Degenerated(degeneratedEdge, Standard_True);
  TopoDS_Vertex v0 = BRepBuilderAPI_MakeVertex(gp_Pnt(1.0, 2.0, 3.0));
  builder.Add(degeneratedEdge, v0);
  builder.Add(degeneratedEdge, v0.Reversed());

  TopoDS_Wire openWire = BRepBuilderAPI_MakeWire(
    BRepBuilderAPI_MakeEdge(gp_Pnt(0.0, 0.0, 0.0), gp_Pnt(3.0, 4.0, 0.0)));

  auto repository = std::make_shared<OccGeometryRepository>();
  constexpr GeometryRevision revision = 4;
  GeometryDocument document;
  document.revision = revision;
  repository->replace({}, document, {}, {
    {"solid", solid},
    {"shell", shell},
    {"open-shell", openShell},
    {"face", face},
    {"wire", wire},
    {"open-wire", openWire},
    {"edge", edge},
    {"degenerated-edge", degeneratedEdge},
    {"vertex", v0},
    {"null-shape", {}},
    {"compound", box},
  });

  const OccGeometryQueryService adapter(repository);
  const IGeometryQueryService& service = adapter;

  expect(service.queryProperties(0, "solid").status == GeometryQueryStatus::InvalidRequest,
    "revision 0 is rejected as invalid request");
  expect(service.queryProperties(revision, "").status == GeometryQueryStatus::InvalidRequest,
    "empty geometry ID is rejected as invalid request");
  expect(service.queryProperties(revision + 1, "solid").status == GeometryQueryStatus::RevisionMismatch,
    "stale revision returns RevisionMismatch");
  expect(service.queryProperties(revision, "missing").status == GeometryQueryStatus::NotFound,
    "unknown ID returns NotFound");
  expect(service.queryProperties(revision, "null-shape").status == GeometryQueryStatus::Unavailable,
    "null shape returns Unavailable");

  const OccGeometryQueryService noRepo(nullptr);
  expect(noRepo.queryProperties(revision, "solid").status == GeometryQueryStatus::Unavailable,
    "missing repository returns Unavailable");

  const auto solidRes = service.queryProperties(revision, "solid");
  expect(solidRes.status == GeometryQueryStatus::Found && solidRes.properties && solidRes.properties->solid,
    "solid query returns SolidProperties");
  if (solidRes.properties && solidRes.properties->solid)
  {
    const auto& s = *solidRes.properties->solid;
    expect(s.uniqueFaceCount == 6 && s.uniqueEdgeCount == 12 && s.uniqueVertexCount == 8,
      "solid topology counts match a box");
    expect(s.volumeMm3.available && close(s.volumeMm3.value, 6000.0),
      "solid volume matches 10*20*30 mm^3");
    expect(s.closed.available && s.closed.value && s.valid,
      "box solid is closed and valid");
    expect(s.boundsMm.available && close(s.boundsMm.value.minX, 0.0)
      && close(s.boundsMm.value.maxX, 10.0) && close(s.boundsMm.value.maxZ, 30.0),
      "solid bounds match box extents");
  }

  const auto shellRes = service.queryProperties(revision, "shell");
  expect(shellRes.status == GeometryQueryStatus::Found && shellRes.properties && shellRes.properties->shell,
    "closed shell query returns ShellProperties");
  if (shellRes.properties && shellRes.properties->shell)
  {
    const auto& sh = *shellRes.properties->shell;
    expect(sh.faceCount == 6 && sh.edgeCount == 12 && sh.vertexCount == 8,
      "closed shell counts match box");
    expect(sh.areaMm2.available && close(sh.areaMm2.value, 2200.0),
      "closed shell area matches box surface area");
    expect(sh.openEdgeCount.available && sh.openEdgeCount.value == 0 && sh.closed.available && sh.closed.value,
      "closed shell has zero open edges");
  }

  const auto openShellRes = service.queryProperties(revision, "open-shell");
  expect(openShellRes.status == GeometryQueryStatus::Found && openShellRes.properties && openShellRes.properties->shell,
    "open shell query returns ShellProperties");
  if (openShellRes.properties && openShellRes.properties->shell)
  {
    const auto& sh = *openShellRes.properties->shell;
    expect(sh.faceCount == 1 && sh.openEdgeCount.available && sh.openEdgeCount.value == 4
      && sh.closed.available && !sh.closed.value,
      "single-face shell reports 4 open edges and closed=false");
  }

  const auto faceRes = service.queryProperties(revision, "face");
  expect(faceRes.status == GeometryQueryStatus::Found && faceRes.properties && faceRes.properties->face,
    "face query returns FaceProperties");
  if (faceRes.properties && faceRes.properties->face)
  {
    const auto& f = *faceRes.properties->face;
    expect(f.uniqueEdgeCount == 4 && f.usageEdgeCount == 4 && f.areaMm2.available && f.areaMm2.value > 0.0,
      "face counts and positive area are populated");
    expect(f.surfaceType.available && f.surfaceType.value == GeometrySurfaceType::Plane,
      "box face surface type is Plane");
  }

  const auto wireRes = service.queryProperties(revision, "wire");
  expect(wireRes.status == GeometryQueryStatus::Found && wireRes.properties && wireRes.properties->wire,
    "closed wire query returns WireProperties");
  if (wireRes.properties && wireRes.properties->wire)
  {
    const auto& w = *wireRes.properties->wire;
    expect(w.edgeCount == 4 && w.vertexCount == 4 && w.totalLengthMm.available
      && w.totalLengthMm.value > 0.0 && w.closed.available && w.closed.value,
      "box face wire is closed with 4 edges");
  }

  const auto openWireRes = service.queryProperties(revision, "open-wire");
  expect(openWireRes.status == GeometryQueryStatus::Found && openWireRes.properties && openWireRes.properties->wire,
    "open wire query returns WireProperties");
  if (openWireRes.properties && openWireRes.properties->wire)
  {
    const auto& w = *openWireRes.properties->wire;
    expect(w.edgeCount == 1 && w.totalLengthMm.available && close(w.totalLengthMm.value, 5.0)
      && w.closed.available && !w.closed.value,
      "open wire reports 5 mm length and closed=false");
  }

  const auto edgeRes = service.queryProperties(revision, "edge");
  expect(edgeRes.status == GeometryQueryStatus::Found && edgeRes.properties && edgeRes.properties->edge,
    "edge query returns EdgeProperties");
  if (edgeRes.properties && edgeRes.properties->edge)
  {
    const auto& e = *edgeRes.properties->edge;
    expect(e.endpointCount == 2 && !e.degenerated && e.lengthMm.available && e.lengthMm.value > 0.0
      && e.curveType.available && e.curveType.value == GeometryCurveType::Line,
      "box edge reports 2 endpoints, Line curve, and positive length");
  }

  const auto degEdgeRes = service.queryProperties(revision, "degenerated-edge");
  expect(degEdgeRes.status == GeometryQueryStatus::Found && degEdgeRes.properties && degEdgeRes.properties->edge,
    "degenerated edge still succeeds at object level with field-level curve error");
  if (degEdgeRes.properties && degEdgeRes.properties->edge)
  {
    const auto& e = *degEdgeRes.properties->edge;
    expect(e.degenerated && e.lengthMm.available && close(e.lengthMm.value, 0.0)
      && !e.curveType.available && e.curveType.errorCode == "GEOMETRY_DEGENERATED_EDGE",
      "degenerated edge reports field-level curve error");
  }

  const auto vertexRes = service.queryProperties(revision, "vertex");
  expect(vertexRes.status == GeometryQueryStatus::Found && vertexRes.properties && vertexRes.properties->vertex,
    "vertex query returns VertexProperties");
  if (vertexRes.properties && vertexRes.properties->vertex)
  {
    const auto& v = *vertexRes.properties->vertex;
    expect(v.positionMm.available && close(v.positionMm.value[0], 1.0)
      && close(v.positionMm.value[1], 2.0) && close(v.positionMm.value[2], 3.0)
      && v.toleranceMm.available && v.toleranceMm.value > 0.0,
      "vertex reports exact millimeter coordinates and tolerance");
  }

  return failures == 0 ? 0 : 1;
}
