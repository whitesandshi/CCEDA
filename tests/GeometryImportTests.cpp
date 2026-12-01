#include "geometry/IGeometryService.h"
#include "geometry/OccGeometryRepository.h"
#include "geometry/OccGeometryService.h"
#include "geometry/OccXcafHelpers.h"

#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <STEPControl_Writer.hxx>
#include <TDocStd_Application.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <UnitsMethods.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp.hxx>
#include <gp_Pln.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_map>
#include <unordered_set>

namespace
{
struct TopologySummary
{
  std::size_t solids = 0;
  std::size_t shells = 0;
  std::size_t faces = 0;
  std::size_t wires = 0;
  std::size_t edges = 0;
  std::size_t vertices = 0;
  bool uniqueIds = true;
  bool faceParentsAreSolids = true;
  bool edgeParentsAreFaces = true;
  bool vertexParentsAreEdges = true;
  std::unordered_set<std::string> ids;
};

TopologySummary summarizeTopology(const cceda::domain::GeometryDocument& document)
{
  TopologySummary summary;
  std::unordered_set<std::string> allIds;
  std::unordered_map<std::string, cceda::domain::GeometryKind> kindsById;
  for (const cceda::domain::GeometryEntity& entity : document.entities)
  {
    summary.uniqueIds = allIds.insert(entity.id).second && summary.uniqueIds;
    kindsById.emplace(entity.id, entity.kind);
    if (entity.kind == cceda::domain::GeometryKind::Solid)
    {
      summary.ids.insert(entity.id);
      ++summary.solids;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Shell)
    {
      summary.ids.insert(entity.id);
      ++summary.shells;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Face)
    {
      summary.ids.insert(entity.id);
      ++summary.faces;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Wire)
    {
      summary.ids.insert(entity.id);
      ++summary.wires;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Edge)
    {
      summary.ids.insert(entity.id);
      ++summary.edges;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Vertex)
    {
      summary.ids.insert(entity.id);
      ++summary.vertices;
    }
  }
  for (const cceda::domain::GeometryEntity& entity : document.entities)
  {
    const auto parent = kindsById.find(entity.parentId);
    if (entity.kind == cceda::domain::GeometryKind::Face)
    {
      summary.faceParentsAreSolids = parent != kindsById.end()
        && parent->second == cceda::domain::GeometryKind::Solid
        && summary.faceParentsAreSolids;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Edge)
    {
      summary.edgeParentsAreFaces = parent != kindsById.end()
        && parent->second == cceda::domain::GeometryKind::Face
        && summary.edgeParentsAreFaces;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Vertex)
    {
      summary.vertexParentsAreEdges = parent != kindsById.end()
        && parent->second == cceda::domain::GeometryKind::Edge
        && summary.vertexParentsAreEdges;
    }
  }
  return summary;
}
}

int main(int argc, char** argv)
{
  if (argc != 2)
  {
    std::cerr << "Expected one STEP path.\n";
    return 2;
  }

  const std::filesystem::path stepPath(argv[1]);
  if (!std::filesystem::exists(stepPath))
  {
    std::cerr << "STEP fixture does not exist: " << stepPath << '\n';
    return 2;
  }

  const auto repository = std::make_shared<cceda::geometry::OccGeometryRepository>();
  const auto service = std::make_shared<cceda::geometry::OccGeometryService>(repository);
  const auto result = service->importStep(stepPath);
  if (!result.success)
  {
    std::cerr << result.errorCode << ": " << result.message << '\n';
    return 1;
  }

  const auto validTiming = [](const std::optional<double>& value) {
    return value.has_value() && std::isfinite(*value) && *value >= 0.0;
  };
  if (!validTiming(result.timings.stepReadFileMs)
      || !validTiming(result.timings.xcafTransferMs)
      || !validTiming(result.timings.domainConversionMs)
      || !validTiming(result.timings.xcafTraversalMs)
      || !validTiming(result.timings.partAnalysisMs)
      || !validTiming(result.timings.preTessellationMs)
      || !validTiming(result.timings.domainMaterializationMs)
      || !validTiming(result.timings.repositoryActivateMs)
      || !validTiming(result.timings.totalMs))
  {
    std::cerr << "Successful STEP import must populate all import timing slices.\n";
    return 1;
  }

  const bool hasInspectableEntity = !result.document.entities.empty()
    && result.document.entities.front().faceCount > 0
    && result.document.entities.front().edgeCount > 0;

  if (result.document.revision != 1 || result.document.solidCount == 0
      || !hasInspectableEntity)
  {
    std::cerr << "Imported document does not satisfy the geometry contract.\n";
    return 1;
  }

  const TopologySummary topology = summarizeTopology(result.document);
  if (!topology.uniqueIds || topology.solids != result.document.solidCount
      || topology.shells != result.document.shellCount
      || topology.faces != result.document.faceCount
      || topology.wires != result.document.wireCount
      || topology.edges != result.document.edgeCount
      || topology.vertices != result.document.vertexCount
      || !result.document.modelBoundsMm.valid
      || !topology.faceParentsAreSolids || !topology.edgeParentsAreFaces
      || !topology.vertexParentsAreEdges)
  {
    std::cerr << "Imported topology is not indexed by unique domain IDs.\n";
    return 1;
  }

  std::string indexedGeometryId;
  for (const cceda::domain::GeometryEntity& entity : result.document.entities)
  {
    if (entity.kind != cceda::domain::GeometryKind::Solid
        && entity.kind != cceda::domain::GeometryKind::Face
        && entity.kind != cceda::domain::GeometryKind::Edge
        && entity.kind != cceda::domain::GeometryKind::Vertex)
    {
      continue;
    }
    const auto lookup = repository->lookupTopologyShape(result.document.revision, entity.id);
    TopAbs_ShapeEnum expectedType = TopAbs_VERTEX;
    if (entity.kind == cceda::domain::GeometryKind::Solid)
    {
      expectedType = TopAbs_SOLID;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Face)
    {
      expectedType = TopAbs_FACE;
    }
    else if (entity.kind == cceda::domain::GeometryKind::Edge)
    {
      expectedType = TopAbs_EDGE;
    }
    if (lookup.status != cceda::geometry::OccShapeLookupStatus::Found
        || lookup.shape.IsNull() || lookup.shape.ShapeType() != expectedType)
    {
      std::cerr << "A topology GeometryId does not resolve to its OCCT shape.\n";
      return 1;
    }
    indexedGeometryId = entity.id;
  }
  if (indexedGeometryId.empty()
      || repository->lookupTopologyShape(result.document.revision + 1, indexedGeometryId).status
        != cceda::geometry::OccShapeLookupStatus::RevisionMismatch
      || repository->lookupTopologyShape(result.document.revision, "missing").status
        != cceda::geometry::OccShapeLookupStatus::NotFound)
  {
    std::cerr << "Topology lookup must reject a mismatched geometry revision.\n";
    return 1;
  }

  const auto repeated = service->importStep(stepPath);
  const TopologySummary repeatedTopology = summarizeTopology(repeated.document);
  bool revisionsShareTopologyIds = false;
  for (const std::string& id : topology.ids)
  {
    if (repeatedTopology.ids.count(id) > 0)
    {
      revisionsShareTopologyIds = true;
      break;
    }
  }
  if (!repeated.success || repeated.document.revision != 2
      || !repeatedTopology.uniqueIds
      || repeatedTopology.solids != repeated.document.solidCount
      || repeatedTopology.faces != repeated.document.faceCount
      || repeatedTopology.edges != repeated.document.edgeCount
      || repeatedTopology.vertices != repeated.document.vertexCount
      || revisionsShareTopologyIds
      || repository->lookupTopologyShape(
        repeated.document.revision, indexedGeometryId).status
        != cceda::geometry::OccShapeLookupStatus::NotFound)
  {
    std::cerr << "Topology IDs must be scoped to exactly one geometry revision.\n";
    return 1;
  }

  const std::filesystem::path surfacePath =
    std::filesystem::temp_directory_path() / "cceda_surface_contract.step";
  const TopoDS_Face face =
    BRepBuilderAPI_MakeFace(gp_Pln(gp::XOY()), -10.0, 10.0, -10.0, 10.0).Face();
  STEPControl_Writer writer;
  if (writer.Transfer(face, STEPControl_AsIs) != IFSelect_RetDone
      || writer.Write(surfacePath.u8string().c_str()) != IFSelect_RetDone)
  {
    std::cerr << "Could not create the surface-only STEP contract fixture.\n";
    return 2;
  }

  const auto surfaceResult = service->importStep(surfacePath);
  std::filesystem::remove(surfacePath);
  const TopologySummary surfaceTopology = summarizeTopology(surfaceResult.document);
  if (!surfaceResult.success || surfaceResult.document.solidCount != 0
      || surfaceResult.document.faceCount == 0 || surfaceTopology.solids != 0
      || surfaceTopology.faces != surfaceResult.document.faceCount
      || surfaceTopology.edges != surfaceResult.document.edgeCount
      || surfaceTopology.vertices != surfaceResult.document.vertexCount)
  {
    std::cerr << "A surface-only STEP model must remain inspectable.\n";
    return 1;
  }

  // Verify single-pass indexing, rigid-instance analysis caching, assembly bottom-up roll-up,
  // and mixed valid/invalid Solid derivation on a multi-instance XCAF assembly.
  {
    const occ::handle<TDocStd_Document> xcafDoc = new TDocStd_Document("BinXCAF");
    xcafDoc->Open(new TDocStd_Application());
    XCAFDoc_DocumentTool::Set(xcafDoc->Main());
    XCAFDoc_DocumentTool::SetLengthUnit(xcafDoc, 1.0, UnitsMethods_LengthUnit_Millimeter);
    const occ::handle<XCAFDoc_ShapeTool> shapeTool =
      XCAFDoc_DocumentTool::ShapeTool(xcafDoc->Main());

    const TopoDS_Shape boxShape = BRepPrimAPI_MakeBox(2.0, 3.0, 4.0).Shape();
    const TDF_Label boxDef = shapeTool->AddShape(boxShape, false);

    // Build an invalid Solid (single-face open shell) to confirm non-valid derivation.
    const TopoDS_Shape boxFace = TopExp_Explorer(boxShape, TopAbs_FACE).Current();
    BRep_Builder builder;
    TopoDS_Shell openShell;
    builder.MakeShell(openShell);
    builder.Add(openShell, boxFace);
    TopoDS_Solid openSolid;
    builder.MakeSolid(openSolid);
    builder.Add(openSolid, openShell);
    const TDF_Label badDef = shapeTool->AddShape(openSolid, false);

    const TDF_Label rootAsm = shapeTool->NewShape();
    constexpr int kBoxInstances = 25;
    for (int i = 0; i < kBoxInstances; ++i)
    {
      gp_Trsf trsf;
      trsf.SetTranslation(gp_Vec(static_cast<double>(i) * 5.0, 0.0, 0.0));
      shapeTool->AddComponent(rootAsm, boxDef, TopLoc_Location(trsf));
    }
    gp_Trsf badTrsf;
    badTrsf.SetTranslation(gp_Vec(0.0, 20.0, 0.0));
    shapeTool->AddComponent(rootAsm, badDef, TopLoc_Location(badTrsf));
    shapeTool->UpdateAssemblies();

    const auto prepared = cceda::geometry::describeOccXcafDocument(
      xcafDoc, 11, "multi_instance_assembly.step");
    if (!prepared)
    {
      std::cerr << "Failed to describe multi-instance XCAF assembly.\n";
      return 1;
    }

    const auto& doc = prepared->document;
    const TopologySummary asmSummary = summarizeTopology(doc);
    const std::size_t expectedSolids = static_cast<std::size_t>(kBoxInstances + 1);
    const std::size_t expectedFaces = static_cast<std::size_t>(kBoxInstances * 6 + 1);
    const std::size_t expectedEdges = static_cast<std::size_t>(kBoxInstances * 12 + 4);
    const std::size_t expectedVertices = static_cast<std::size_t>(kBoxInstances * 8 + 4);

    if (!asmSummary.uniqueIds || doc.solidCount != expectedSolids
        || doc.faceCount != expectedFaces || doc.edgeCount != expectedEdges
        || doc.vertexCount != expectedVertices
        || asmSummary.solids != expectedSolids || asmSummary.faces != expectedFaces
        || asmSummary.edges != expectedEdges || asmSummary.vertices != expectedVertices
        || !asmSummary.faceParentsAreSolids || !asmSummary.edgeParentsAreFaces
        || !asmSummary.vertexParentsAreEdges)
    {
      std::cerr << "Single-pass multi-instance assembly topology counts or parent links mismatch.\n";
      return 1;
    }

    std::size_t validSolids = 0;
    std::size_t invalidSolids = 0;
    bool rootAssemblyChecked = false;
    for (const auto& e : doc.entities)
    {
      if (e.kind == cceda::domain::GeometryKind::Assembly && e.parentId.empty())
      {
        rootAssemblyChecked = true;
        if (e.solidCount != expectedSolids || e.faceCount != expectedFaces
            || e.edgeCount != expectedEdges || e.vertexCount != expectedVertices
            || e.valid)
        {
          std::cerr << "Root assembly roll-up must aggregate counts and reflect invalid child.\n";
          return 1;
        }
      }
      else if (e.kind == cceda::domain::GeometryKind::Solid)
      {
        if (e.valid)
        {
          ++validSolids;
          if (!e.meshable || e.faceCount != 6 || e.edgeCount != 12 || e.vertexCount != 8
              || std::abs(e.volume - 24.0) > 1.0e-6)
          {
            std::cerr << "Valid box Solid instance counts or cached volume mismatch.\n";
            return 1;
          }
        }
        else
        {
          ++invalidSolids;
          if (e.meshable || e.faceCount != 1 || e.edgeCount != 4 || e.vertexCount != 4)
          {
            std::cerr << "Invalid open-shell Solid counts or meshable flag mismatch.\n";
            return 1;
          }
        }
      }
    }
    if (!rootAssemblyChecked || validSolids != static_cast<std::size_t>(kBoxInstances)
        || invalidSolids != 1)
    {
      std::cerr << "Multi-instance assembly valid/invalid Solid counts mismatch.\n";
      return 1;
    }
  }

  // Verify partial timings are recorded on failed STEP imports.
  {
    const auto missingResult = service->importStep(
      std::filesystem::temp_directory_path() / "cceda_nonexistent_timing_test.step");
    if (missingResult.success
        || missingResult.errorCode != "GEOMETRY_FILE_NOT_READABLE"
        || !validTiming(missingResult.timings.totalMs)
        || missingResult.timings.stepReadFileMs.has_value()
        || missingResult.timings.xcafTransferMs.has_value()
        || missingResult.timings.domainConversionMs.has_value())
    {
      std::cerr << "Unreadable STEP failure must record totalMs without unexecuted slices.\n";
      return 1;
    }

    const std::filesystem::path badStepPath =
      std::filesystem::temp_directory_path() / "cceda_invalid_timing_test.step";
    {
      std::ofstream out(badStepPath, std::ios::binary | std::ios::trunc);
      out << "NOT A VALID STEP FILE\n";
    }
    const auto badStepResult = service->importStep(badStepPath);
    std::filesystem::remove(badStepPath);
    if (badStepResult.success
        || badStepResult.errorCode != "GEOMETRY_STEP_READ_FAILED"
        || !validTiming(badStepResult.timings.stepReadFileMs)
        || !validTiming(badStepResult.timings.totalMs)
        || badStepResult.timings.xcafTransferMs.has_value()
        || badStepResult.timings.domainConversionMs.has_value()
        || badStepResult.timings.repositoryActivateMs.has_value())
    {
      std::cerr << "Invalid STEP failure must record stepReadFileMs and totalMs only.\n";
      return 1;
    }
  }

  std::cout << "Imported " << result.document.solidCount << " solid(s), "
            << result.document.faceCount << " face(s).\n";
  return 0;
}
