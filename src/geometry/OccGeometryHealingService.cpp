#include "geometry/OccGeometryHealingService.h"

#include "geometry/OccGeometryRepository.h"
#include "geometry/OccXcafHelpers.h"

#include <Bnd_Box.hxx>
#include <BRepAlgoAPI_Splitter.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepCheck_Result.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <BRepTools_History.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom_Curve.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Geom_Surface.hxx>
#include <NCollection_DataMap.hxx>
#include <NCollection_IndexedMap.hxx>
#include <NCollection_List.hxx>
#include <QUuid>
#include <ShapeAnalysis_FreeBounds.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeExtend_Status.hxx>
#include <ShapeFix_Face.hxx>
#include <ShapeFix_FixSmallFace.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Solid.hxx>
#include <ShapeFix_Wire.hxx>
#include <Standard_Failure.hxx>
#include <TDF_Label.hxx>
#include <TDF_Tool.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace cceda::geometry
{
namespace
{
std::string newOperationUuid()
{
  return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

std::string ownerPartIdFromTarget(
  const std::string& targetId,
  const domain::GeometryDocument& document)
{
  // Subshape IDs are formatted as: geometry/<rev>/<ownerId>/<kind>/<index>
  const std::string prefix = "geometry/";
  if (targetId.rfind(prefix, 0) == 0)
  {
    const std::size_t firstSlash = prefix.size();
    const std::size_t secondSlash = targetId.find('/', firstSlash);
    if (secondSlash != std::string::npos)
    {
      const std::size_t restStart = secondSlash + 1;
      for (const char* marker : {"/solid/", "/shell/", "/face/", "/wire/", "/edge/", "/vertex/"})
      {
        const std::size_t pos = targetId.rfind(marker);
        if (pos != std::string::npos && pos >= restStart)
        {
          return targetId.substr(restStart, pos - restStart);
        }
      }
    }
  }
  for (const auto& binding : document.xcafLabels)
  {
    if (binding.geometryId == targetId)
    {
      return binding.geometryId;
    }
  }
  return {};
}

std::vector<std::string> resolveDefinitionLabels(
  const std::vector<std::string>& targetIds,
  const domain::GeometryDocument& document)
{
  std::unordered_map<std::string, std::string> partToDefLabel;
  std::set<std::string> allPartDefLabels;
  std::unordered_set<std::string> parentIds;
  for (const auto& entity : document.entities)
  {
    if (!entity.parentId.empty())
    {
      parentIds.insert(entity.parentId);
    }
  }
  for (const auto& binding : document.xcafLabels)
  {
    partToDefLabel.emplace(binding.geometryId, binding.definitionLabel);
    if (parentIds.find(binding.geometryId) != parentIds.end())
    {
      // Check if this binding is a Part (non-Assembly) in document.entities.
    }
  }
  for (const auto& entity : document.entities)
  {
    if (entity.kind == domain::GeometryKind::Part)
    {
      const auto it = partToDefLabel.find(entity.id);
      if (it != partToDefLabel.end())
      {
        allPartDefLabels.insert(it->second);
      }
    }
  }

  if (targetIds.empty())
  {
    return {allPartDefLabels.begin(), allPartDefLabels.end()};
  }

  std::set<std::string> selected;
  for (const auto& targetId : targetIds)
  {
    const std::string owner = ownerPartIdFromTarget(targetId, document);
    const auto it = partToDefLabel.find(owner);
    if (it != partToDefLabel.end())
    {
      selected.insert(it->second);
      continue;
    }
    // If targetId refers to an assembly node, select descendant parts.
    const std::string childPrefix = targetId + "/";
    for (const auto& entity : document.entities)
    {
      if (entity.kind == domain::GeometryKind::Part &&
          (entity.id == targetId || entity.id.rfind(childPrefix, 0) == 0))
      {
        const auto defIt = partToDefLabel.find(entity.id);
        if (defIt != partToDefLabel.end())
        {
          selected.insert(defIt->second);
        }
      }
    }
  }
  return {selected.begin(), selected.end()};
}

std::pair<std::size_t, std::size_t> countValidAndTotalSolids(const domain::GeometryDocument& doc)
{
  std::size_t validSolids = 0;
  std::size_t totalSolids = 0;
  for (const auto& entity : doc.entities)
  {
    if (entity.kind == domain::GeometryKind::Solid)
    {
      ++totalSolids;
      if (entity.valid)
      {
        ++validSolids;
      }
    }
  }
  return {validSolids, totalSolids};
}

struct ActionApplyResult
{
  bool ok = false;
  bool changed = false;
  TopoDS_Shape shape;
  occ::handle<BRepTools_History> history;
  std::string detail;
};

occ::handle<Geom_Surface> unwrapPeriodicBasisSurface(const occ::handle<Geom_Surface>& surf)
{
  occ::handle<Geom_Surface> basis = surf;
  while (!basis.IsNull())
  {
    const auto trimmed = occ::down_cast<Geom_RectangularTrimmedSurface>(basis);
    if (trimmed.IsNull())
    {
      break;
    }
    basis = trimmed->BasisSurface();
  }
  if (!basis.IsNull() && basis.get() != surf.get() &&
      (basis->IsUPeriodic() || basis->IsVPeriodic()))
  {
    return basis;
  }
  return {};
}

bool resultHasCheckError(const occ::handle<BRepCheck_Result>& res)
{
  if (res.IsNull())
  {
    return false;
  }
  for (const auto status : res->Status())
  {
    if (status != BRepCheck_NoError)
    {
      return true;
    }
  }
  return false;
}

bool faceHasCheckErrors(const BRepCheck_Analyzer& chk, const TopoDS_Face& face)
{
  if (resultHasCheckError(chk.Result(face)))
  {
    return true;
  }
  for (TopExp_Explorer wexp(face, TopAbs_WIRE); wexp.More(); wexp.Next())
  {
    if (resultHasCheckError(chk.Result(wexp.Current())))
    {
      return true;
    }
  }
  for (TopExp_Explorer eexp(face, TopAbs_EDGE); eexp.More(); eexp.Next())
  {
    if (resultHasCheckError(chk.Result(eexp.Current())))
    {
      return true;
    }
  }
  return false;
}

bool isValidSolidShape(const TopoDS_Shape& shape)
{
  return !shape.IsNull() && shape.ShapeType() == TopAbs_SOLID &&
         BRepCheck_Analyzer(shape, true, true).IsValid();
}

void configureWirePeriodicFix(ShapeFix_Shape& fixer)
{
  if (const auto wireTool = fixer.FixWireTool(); !wireTool.IsNull())
  {
    wireTool->FixEdgeCurvesMode() = 1;
    wireTool->FixAddPCurveMode() = 1;
    wireTool->FixSeamMode() = 1;
    wireTool->FixShiftedMode() = 1;
    wireTool->FixLackingMode() = 1;
  }
}

TopoDS_Face rebuildFaultyPeriodicFace(const TopoDS_Face& origFace, double tol)
{
  if (origFace.IsNull())
  {
    return origFace;
  }

  TopLoc_Location faceLoc;
  const occ::handle<Geom_Surface> surf = BRep_Tool::Surface(origFace, faceLoc);
  occ::handle<Geom_Surface> basis = unwrapPeriodicBasisSurface(surf);
  if (basis.IsNull())
  {
    return origFace;
  }
  if (!faceLoc.IsIdentity())
  {
    basis = occ::down_cast<Geom_Surface>(basis->Transformed(faceLoc.Transformation()));
    if (basis.IsNull())
    {
      return origFace;
    }
  }

  NCollection_DataMap<TopoDS_Shape, TopoDS_Edge, TopTools_ShapeMapHasher> rebuiltEdges;
  std::vector<TopoDS_Wire> wires;
  for (TopExp_Explorer wexp(origFace, TopAbs_WIRE); wexp.More(); wexp.Next())
  {
    BRepBuilderAPI_MakeWire mw;
    bool anyEdgeAdded = false;

    for (TopExp_Explorer eexp(wexp.Current(), TopAbs_EDGE); eexp.More(); eexp.Next())
    {
      const TopoDS_Edge origEdge = TopoDS::Edge(eexp.Current());
      if (BRep_Tool::Degenerated(origEdge))
      {
        mw.Add(origEdge);
        anyEdgeAdded = true;
        continue;
      }

      const TopoDS_Shape edgeKey = origEdge.Oriented(TopAbs_FORWARD);
      TopoDS_Edge rebuiltEdge;
      if (rebuiltEdges.IsBound(edgeKey))
      {
        rebuiltEdge = rebuiltEdges.Find(edgeKey);
      }
      else
      {
        TopLoc_Location edgeLoc;
        double first = 0.0;
        double last = 0.0;
        const occ::handle<Geom_Curve> origCurve =
          BRep_Tool::Curve(TopoDS::Edge(edgeKey), edgeLoc, first, last);
        if (origCurve.IsNull())
        {
          return origFace;
        }
        occ::handle<Geom_Curve> worldCurve = origCurve;
        if (!edgeLoc.IsIdentity())
        {
          worldCurve = occ::down_cast<Geom_Curve>(origCurve->Transformed(edgeLoc.Transformation()));
          if (worldCurve.IsNull())
          {
            return origFace;
          }
        }
        TopoDS_Vertex vFirst;
        TopoDS_Vertex vLast;
        TopExp::Vertices(TopoDS::Edge(edgeKey), vFirst, vLast);
        BRepBuilderAPI_MakeEdge mkEdge = (!vFirst.IsNull() && !vLast.IsNull())
          ? BRepBuilderAPI_MakeEdge(worldCurve, vFirst, vLast, first, last)
          : BRepBuilderAPI_MakeEdge(worldCurve, first, last);
        if (!mkEdge.IsDone() && !vFirst.IsNull() && !vLast.IsNull())
        {
          mkEdge = BRepBuilderAPI_MakeEdge(worldCurve, vFirst, vLast);
        }
        if (!mkEdge.IsDone())
        {
          mkEdge = BRepBuilderAPI_MakeEdge(worldCurve, first, last);
        }
        if (!mkEdge.IsDone())
        {
          return origFace;
        }
        rebuiltEdge = mkEdge.Edge();
        rebuiltEdges.Bind(edgeKey, rebuiltEdge);
      }

      mw.Add(TopoDS::Edge(rebuiltEdge.Oriented(origEdge.Orientation())));
      anyEdgeAdded = true;
    }

    if (!anyEdgeAdded || !mw.IsDone())
    {
      return origFace;
    }
    wires.push_back(mw.Wire());
  }

  if (wires.empty())
  {
    return origFace;
  }

  BRepBuilderAPI_MakeFace mkFace(basis, wires.front(), true);
  for (std::size_t i = 1; i < wires.size(); ++i)
  {
    mkFace.Add(wires[i]);
  }
  if (!mkFace.IsDone())
  {
    return origFace;
  }

  TopoDS_Shape newFaceShape = mkFace.Shape();
  newFaceShape.Orientation(origFace.Orientation());

  ShapeFix_Shape defaultFix(newFaceShape);
  defaultFix.Perform();
  const TopoDS_Shape defaultRes = defaultFix.Shape();
  if (!defaultRes.IsNull() && defaultRes.ShapeType() == TopAbs_FACE &&
      BRepCheck_Analyzer(defaultRes, true, true).IsValid())
  {
    return TopoDS::Face(defaultRes);
  }

  ShapeFix_Shape fixShape(newFaceShape);
  fixShape.SetPrecision(tol);
  fixShape.SetMinTolerance(std::min(1.0e-7, tol));
  fixShape.SetMaxTolerance(std::max(0.1, tol * 10.0));
  configureWirePeriodicFix(fixShape);
  fixShape.Perform();

  const TopoDS_Shape res = fixShape.Shape();
  if (!res.IsNull() && res.ShapeType() == TopAbs_FACE &&
      BRepCheck_Analyzer(res, true, true).IsValid())
  {
    return TopoDS::Face(res);
  }
  return origFace;
}

bool isDegenerateSolidArtifact(const TopoDS_Shape& solid)
{
  if (solid.IsNull() || solid.ShapeType() != TopAbs_SOLID)
  {
    return false;
  }
  Bnd_Box box;
  BRepBndLib::AddOptimal(solid, box, false, false);
  if (box.IsVoid())
  {
    return true;
  }
  double x0 = 0.0, y0 = 0.0, z0 = 0.0, x1 = 0.0, y1 = 0.0, z1 = 0.0;
  box.Get(x0, y0, z0, x1, y1, z1);
  const double minExtent = std::min({x1 - x0, y1 - y0, z1 - z0});
  GProp_GProps props;
  BRepGProp::VolumeProperties(solid, props);
  const double volume = std::abs(props.Mass());
  return !std::isfinite(minExtent) || minExtent < 1.0e-3
      || !std::isfinite(volume) || volume < 1.0e-2;
}

TopoDS_Shape trySolidifyShell(const TopoDS_Shell& shell, double tol)
{
  if (shell.IsNull())
  {
    return {};
  }
  BRepBuilderAPI_MakeSolid mkSolid(shell);
  if (!mkSolid.IsDone())
  {
    return {};
  }
  if (isValidSolidShape(mkSolid.Solid()))
  {
    return mkSolid.Solid();
  }

  const auto acceptOrPromote = [](const TopoDS_Shape& candidate) -> TopoDS_Shape {
    if (isValidSolidShape(candidate))
    {
      return candidate;
    }
    if (!candidate.IsNull() && candidate.ShapeType() == TopAbs_SHELL &&
        BRepCheck_Analyzer(candidate, true, true).IsValid())
    {
      BRepBuilderAPI_MakeSolid mkFromShell(TopoDS::Shell(candidate));
      if (mkFromShell.IsDone() && isValidSolidShape(mkFromShell.Solid()))
      {
        return mkFromShell.Solid();
      }
    }
    return {};
  };

  ShapeFix_Shape defaultShapeFix(mkSolid.Solid());
  defaultShapeFix.Perform();
  if (const TopoDS_Shape res = acceptOrPromote(defaultShapeFix.Shape()); !res.IsNull())
  {
    return res;
  }

  ShapeFix_Solid defaultSolidFix(mkSolid.Solid());
  defaultSolidFix.FixShellMode() = 1;
  defaultSolidFix.Perform();
  if (const TopoDS_Shape res = acceptOrPromote(defaultSolidFix.Solid()); !res.IsNull())
  {
    return res;
  }

  ShapeFix_Solid sewFixSolid(mkSolid.Solid());
  sewFixSolid.SetPrecision(tol);
  sewFixSolid.SetMinTolerance(std::min(1.0e-7, tol));
  sewFixSolid.SetMaxTolerance(std::max(0.1, tol * 10.0));
  sewFixSolid.FixShellMode() = 1;
  sewFixSolid.Perform();
  if (const TopoDS_Shape res = acceptOrPromote(sewFixSolid.Solid()); !res.IsNull())
  {
    return res;
  }

  ShapeFix_Shape shapeFix(mkSolid.Solid());
  shapeFix.SetPrecision(tol);
  shapeFix.SetMinTolerance(std::min(1.0e-7, tol));
  shapeFix.SetMaxTolerance(std::max(0.1, tol * 10.0));
  configureWirePeriodicFix(shapeFix);
  shapeFix.Perform();
  if (const TopoDS_Shape res = acceptOrPromote(shapeFix.Shape()); !res.IsNull())
  {
    return res;
  }
  return {};
}

TopoDS_Shape sewFacesToValidSolid(const std::vector<TopoDS_Shape>& faces, double tol)
{
  if (faces.empty())
  {
    return {};
  }
  BRepBuilderAPI_Sewing sewing(tol);
  for (const TopoDS_Shape& face : faces)
  {
    sewing.Add(face);
  }
  sewing.Perform();
  const TopoDS_Shape sewed = sewing.SewedShape();
  if (sewed.IsNull())
  {
    return {};
  }

  NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> shells;
  TopExp::MapShapes(sewed, TopAbs_SHELL, shells);
  if (shells.Extent() == 1)
  {
    const TopoDS_Shape directSolid = trySolidifyShell(TopoDS::Shell(shells.FindKey(1)), tol);
    if (!directSolid.IsNull())
    {
      return directSolid;
    }
  }

  // Some faulty solids lack a planar cap face after periodic face reconstruction;
  // try closing planar closed free boundary wires before final solidification.
  ShapeAnalysis_FreeBounds freeBounds(sewed, tol, false, false);
  const TopoDS_Compound& closedWires = freeBounds.GetClosedWires();
  std::vector<TopoDS_Face> capFaces;
  for (TopExp_Explorer wexp(closedWires, TopAbs_WIRE); wexp.More(); wexp.Next())
  {
    BRepBuilderAPI_MakeFace mkCap(TopoDS::Wire(wexp.Current()), true);
    if (mkCap.IsDone() && !mkCap.Face().IsNull() &&
        BRepCheck_Analyzer(mkCap.Face(), true, true).IsValid())
    {
      capFaces.push_back(mkCap.Face());
    }
  }
  if (!capFaces.empty())
  {
    BRepBuilderAPI_Sewing capSewing(tol);
    capSewing.Add(sewed);
    for (const TopoDS_Face& cap : capFaces)
    {
      capSewing.Add(cap);
    }
    capSewing.Perform();
    const TopoDS_Shape capSewed = capSewing.SewedShape();
    if (!capSewed.IsNull())
    {
      NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> capShells;
      TopExp::MapShapes(capSewed, TopAbs_SHELL, capShells);
      if (capShells.Extent() == 1)
      {
        const TopoDS_Shape cappedSolid = trySolidifyShell(TopoDS::Shell(capShells.FindKey(1)), tol);
        if (!cappedSolid.IsNull())
        {
          return cappedSolid;
        }
      }
    }
  }
  return {};
}

TopoDS_Shape tryFixInvalidSingleSolid(const TopoDS_Shape& solid, double tol)
{
  if (solid.IsNull() || solid.ShapeType() != TopAbs_SOLID)
  {
    return solid;
  }
  BRepCheck_Analyzer chk(solid, true, true);
  if (chk.IsValid())
  {
    return solid;
  }

  std::vector<TopoDS_Shape> faces;
  bool rebuiltPeriodic = false;
  for (TopExp_Explorer fexp(solid, TopAbs_FACE); fexp.More(); fexp.Next())
  {
    const TopoDS_Face face = TopoDS::Face(fexp.Current());
    TopLoc_Location loc;
    if (faceHasCheckErrors(chk, face) &&
        !unwrapPeriodicBasisSurface(BRep_Tool::Surface(face, loc)).IsNull())
    {
      const TopoDS_Face rebuilt = rebuildFaultyPeriodicFace(face, tol);
      if (!rebuilt.IsSame(face))
      {
        rebuiltPeriodic = true;
        faces.push_back(rebuilt);
        continue;
      }
    }
    faces.push_back(face);
  }
  if (rebuiltPeriodic)
  {
    const TopoDS_Shape rebuiltSolid = sewFacesToValidSolid(faces, tol);
    if (isValidSolidShape(rebuiltSolid))
    {
      return rebuiltSolid;
    }
  }

  ShapeFix_Solid fixSolid(TopoDS::Solid(solid));
  fixSolid.SetPrecision(tol);
  fixSolid.SetMaxTolerance(std::max(0.1, tol * 10.0));
  fixSolid.Perform();
  TopoDS_Shape candidate = fixSolid.Solid();
  if (isValidSolidShape(candidate))
  {
    return candidate;
  }

  const TopoDS_Shape sewCandidate = sewFacesToValidSolid(faces, tol);
  if (isValidSolidShape(sewCandidate))
  {
    return sewCandidate;
  }
  return solid;
}

ActionApplyResult applySingleActionToShape(
  const TopoDS_Shape& inputShape,
  const domain::HealingAction& action)
{
  ActionApplyResult result;
  if (inputShape.IsNull())
  {
    result.detail = "Target shape is null";
    return result;
  }

  const double tol = (std::isfinite(action.toleranceMm) && action.toleranceMm > 0.0)
    ? action.toleranceMm
    : 1.0e-3;

  try
  {
    BRepBuilderAPI_Copy copier(inputShape, true, true);
    TopoDS_Shape workShape = copier.Shape();
    NCollection_List<TopoDS_Shape> copyArgs;
    copyArgs.Append(inputShape);
    occ::handle<BRepTools_History> copyHistory = new BRepTools_History(copyArgs, copier);
    const auto composeHistory = [&](const occ::handle<BRepTools_History>& actionHistory) {
      if (!actionHistory.IsNull())
      {
        copyHistory->Merge(actionHistory);
      }
      return copyHistory;
    };
    switch (action.kind)
    {
    case domain::HealingActionKind::FixTolerance:
    {
      ShapeFix_ShapeTolerance tolFixer;
      const double maxTol = (std::isfinite(action.toleranceMm) && action.toleranceMm > 0.0)
        ? action.toleranceMm
        : 0.05;
      const bool modified = tolFixer.LimitTolerance(workShape, 0.0, maxTol);
      result.ok = true;
      result.changed = modified;
      result.shape = workShape;
      result.history = copyHistory;
      return result;
    }
    case domain::HealingActionKind::FixDegeneratedEdges:
    case domain::HealingActionKind::FixShape:
    {
      occ::handle<ShapeBuild_ReShape> context = new ShapeBuild_ReShape();
      ShapeFix_Shape fixer(workShape);
      fixer.SetContext(context);
      fixer.SetPrecision(tol);
      fixer.SetMinTolerance(std::min(1.0e-7, tol));
      fixer.SetMaxTolerance(std::max(1.0e-2, tol * 10.0));
      if (action.kind == domain::HealingActionKind::FixDegeneratedEdges)
      {
        fixer.FixSolidMode() = 0;
        fixer.FixFreeShellMode() = 0;
        fixer.FixFreeFaceMode() = 0;
        fixer.FixFreeWireMode() = 1;
        fixer.FixWireTool()->FixDegeneratedMode() = 1;
      }
      else
      {
        configureWirePeriodicFix(fixer);
      }
      const bool performed = fixer.Perform();
      const TopoDS_Shape fixed = fixer.Shape();
      if (fixed.IsNull())
      {
        result.detail = "ShapeFix_Shape produced a null shape";
        return result;
      }
      const bool anyDone = performed ||
        fixer.Status(ShapeExtend_DONE1) || fixer.Status(ShapeExtend_DONE2) ||
        fixer.Status(ShapeExtend_DONE3) || fixer.Status(ShapeExtend_DONE4) ||
        fixer.Status(ShapeExtend_DONE5) || fixer.Status(ShapeExtend_DONE6);
      result.ok = true;
      result.changed = anyDone;
      result.shape = fixed;
      result.history = composeHistory(context->History());
      return result;
    }
    case domain::HealingActionKind::RepairInvalidBrep:
    {
      bool anySolidChanged = false;
      bool shapeFixPerformed = false;
      TopoDS_Shape fixed = workShape;
      occ::handle<ShapeBuild_ReShape> context = new ShapeBuild_ReShape();

      const auto repairSolidsPass = [&](TopoDS_Shape& shapeInOut, bool& outAllKeptValid) {
        outAllKeptValid = false;
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> solids;
        TopExp::MapShapes(shapeInOut, TopAbs_SOLID, solids);
        if (solids.Extent() == 0)
        {
          return;
        }
        std::vector<TopoDS_Shape> keptSolids;
        std::vector<TopoDS_Shape> validSolids;
        std::vector<TopoDS_Shape> degenerateSolids;
        keptSolids.reserve(static_cast<std::size_t>(solids.Extent()));

        for (int i = 1; i <= solids.Extent(); ++i)
        {
          const TopoDS_Shape& origSolid = solids.FindKey(i);
          const TopoDS_Shape repairedSolid = tryFixInvalidSingleSolid(origSolid, tol);
          if (!repairedSolid.IsSame(origSolid))
          {
            anySolidChanged = true;
          }
          if (solids.Extent() > 1 && isDegenerateSolidArtifact(repairedSolid))
          {
            degenerateSolids.push_back(repairedSolid);
          }
          else if (isValidSolidShape(repairedSolid))
          {
            validSolids.push_back(repairedSolid);
            keptSolids.push_back(repairedSolid);
          }
          else
          {
            keptSolids.push_back(repairedSolid);
          }
        }

        const bool prunedDegenerate = !degenerateSolids.empty() && !validSolids.empty();
        if (prunedDegenerate)
        {
          anySolidChanged = true;
        }
        else if (!degenerateSolids.empty())
        {
          keptSolids.insert(keptSolids.end(), degenerateSolids.begin(), degenerateSolids.end());
        }

        if (anySolidChanged)
        {
          if (keptSolids.size() == 1 && (prunedDegenerate || shapeInOut.ShapeType() == TopAbs_SOLID))
          {
            shapeInOut = keptSolids.front();
          }
          else if (!keptSolids.empty())
          {
            BRep_Builder builder;
            TopoDS_Compound compound;
            builder.MakeCompound(compound);
            for (const TopoDS_Shape& s : keptSolids)
            {
              builder.Add(compound, s);
            }
            shapeInOut = compound;
          }
        }
        outAllKeptValid = !keptSolids.empty() && validSolids.size() == keptSolids.size();
      };

      NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> initialSolids;
      TopExp::MapShapes(fixed, TopAbs_SOLID, initialSolids);
      bool allKeptValid = false;
      repairSolidsPass(fixed, allKeptValid);

      if (!allKeptValid)
      {
        ShapeFix_Shape fixer(fixed);
        fixer.SetContext(context);
        fixer.SetPrecision(tol);
        fixer.SetMinTolerance(std::min(1.0e-7, tol));
        fixer.SetMaxTolerance(std::max(0.1, tol * 10.0));
        fixer.FixSolidMode() = 1;
        fixer.FixFreeShellMode() = 1;
        fixer.FixFreeFaceMode() = 1;
        fixer.FixFreeWireMode() = 1;
        configureWirePeriodicFix(fixer);
        const bool performed = fixer.Perform();
        const TopoDS_Shape shaped = fixer.Shape();
        if (shaped.IsNull())
        {
          result.detail = "RepairInvalidBrep produced a null shape";
          return result;
        }
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> shapedSolids;
        TopExp::MapShapes(shaped, TopAbs_SOLID, shapedSolids);
        if (initialSolids.Extent() == 0 || shapedSolids.Extent() > 0)
        {
          shapeFixPerformed = performed ||
            fixer.Status(ShapeExtend_DONE1) || fixer.Status(ShapeExtend_DONE2) ||
            fixer.Status(ShapeExtend_DONE3) || fixer.Status(ShapeExtend_DONE4) ||
            fixer.Status(ShapeExtend_DONE5) || fixer.Status(ShapeExtend_DONE6);
          fixed = shaped;
          repairSolidsPass(fixed, allKeptValid);
        }
      }

      result.ok = true;
      result.changed = anySolidChanged || shapeFixPerformed;
      result.shape = fixed;
      result.history = composeHistory(context->History());
      return result;
    }
    case domain::HealingActionKind::SewFaces:
    {
      occ::handle<BRepTools_ReShape> context = new BRepTools_ReShape();
      BRepBuilderAPI_Sewing sewing(tol);
      sewing.SetContext(context);
      sewing.Add(workShape);
      sewing.Perform();
      const TopoDS_Shape sewed = sewing.SewedShape();
      if (sewed.IsNull())
      {
        result.detail = "Sewing produced a null shape";
        return result;
      }

      // If closed shells were produced outside solids, promote valid closed shells to solids.
      NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> shells;
      TopExp::MapShapes(sewed, TopAbs_SHELL, shells);
      TopoDS_Shape finalShape = sewed;
      if (shells.Extent() > 0 && sewed.ShapeType() != TopAbs_SOLID)
      {
        BRep_Builder builder;
        TopoDS_Compound compound;
        builder.MakeCompound(compound);
        std::size_t addedCount = 0;
        for (int i = 1; i <= shells.Extent(); ++i)
        {
          const TopoDS_Shell shell = TopoDS::Shell(shells.FindKey(i));
          BRepBuilderAPI_MakeSolid mkSolid(shell);
          if (mkSolid.IsDone())
          {
            ShapeFix_Solid fixSolid(mkSolid.Solid());
            fixSolid.Perform();
            const TopoDS_Shape candidate = fixSolid.Solid();
            if (!candidate.IsNull() && BRepCheck_Analyzer(candidate).IsValid())
            {
              builder.Add(compound, candidate);
              ++addedCount;
              continue;
            }
          }
          builder.Add(compound, shell);
          ++addedCount;
        }
        if (addedCount == 1)
        {
          TopoDS_Iterator it(compound);
          if (it.More())
          {
            finalShape = it.Value();
          }
        }
        else if (addedCount > 1)
        {
          finalShape = compound;
        }
      }

      result.history = composeHistory(context->History());
      result.ok = true;
      result.changed = true;
      result.shape = finalShape;
      return result;
    }
    case domain::HealingActionKind::SolidifyShells:
    {
      NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> shells;
      TopExp::MapShapes(workShape, TopAbs_SHELL, shells);
      if (shells.IsEmpty())
      {
        result.ok = true;
        result.changed = false;
        result.shape = workShape;
        return result;
      }
      BRep_Builder builder;
      TopoDS_Compound compound;
      builder.MakeCompound(compound);
      std::size_t count = 0;
      bool solidified = false;
      for (int i = 1; i <= shells.Extent(); ++i)
      {
        const TopoDS_Shell shell = TopoDS::Shell(shells.FindKey(i));
        BRepBuilderAPI_MakeSolid mkSolid(shell);
        if (mkSolid.IsDone())
        {
          ShapeFix_Solid fixSolid(mkSolid.Solid());
          fixSolid.Perform();
          const TopoDS_Shape solid = fixSolid.Solid();
          if (!solid.IsNull() && BRepCheck_Analyzer(solid).IsValid())
          {
            builder.Add(compound, solid);
            ++count;
            solidified = true;
            continue;
          }
        }
        builder.Add(compound, shell);
        ++count;
      }
      result.ok = true;
      result.changed = solidified;
      if (solidified)
      {
        if (count == 1)
        {
          TopoDS_Iterator it(compound);
          result.shape = it.More() ? it.Value() : TopoDS_Shape(compound);
        }
        else
        {
          result.shape = compound;
        }
      }
      else
      {
        result.shape = workShape;
      }
      return result;
    }
    case domain::HealingActionKind::RemoveSmallFeatures:
    {
      occ::handle<ShapeBuild_ReShape> context = new ShapeBuild_ReShape();
      ShapeFix_FixSmallFace fixer;
      fixer.SetContext(context);
      fixer.Init(workShape);
      fixer.SetPrecision(tol);
      fixer.Perform();
      const TopoDS_Shape fixed = fixer.FixShape();
      if (fixed.IsNull())
      {
        result.detail = "Small feature removal produced a null shape";
        return result;
      }
      result.ok = true;
      result.changed = !fixed.IsSame(workShape);
      result.shape = fixed;
      result.history = composeHistory(context->History());
      return result;
    }
    case domain::HealingActionKind::FragmentSolids:
    {
      NCollection_List<TopoDS_Shape> args;
      for (TopExp_Explorer exp(workShape, TopAbs_SOLID); exp.More(); exp.Next())
      {
        args.Append(exp.Current());
      }
      if (args.Extent() < 2)
      {
        result.ok = true;
        result.changed = false;
        result.shape = workShape;
        return result;
      }
      BRepAlgoAPI_Splitter splitter;
      splitter.SetArguments(args);
      splitter.SetNonDestructive(true);
      splitter.SetRunParallel(false);
      splitter.Build();
      if (!splitter.IsDone() || splitter.HasErrors() || splitter.Shape().IsNull())
      {
        result.detail = "Fragmentation failed";
        return result;
      }
      result.ok = true;
      result.changed = true;
      result.shape = splitter.Shape();
      result.history = composeHistory(splitter.History());
      return result;
    }
    }
  }
  catch (const Standard_Failure& ex)
  {
    result.detail = ex.what() ? ex.what() : "Open CASCADE healing failure";
    return result;
  }
  return result;
}

struct OwnerShapeLookup
{
  NCollection_DataMap<TopoDS_Shape, std::string, TopTools_ShapeMapHasher> byShape;
  std::unordered_map<const TopoDS_TShape*, std::string> byTShape;
};

struct PartEntityCounts
{
  std::size_t solids = 0;
  std::size_t faces = 0;
  std::size_t edges = 0;
  std::size_t vertices = 0;

  bool operator==(const PartEntityCounts& other) const noexcept
  {
    return solids == other.solids && faces == other.faces
      && edges == other.edges && vertices == other.vertices;
  }
};

domain::IdMappingSummary buildIdMappingSummary(
  const OccTopologySnapshot& oldTopology,
  const OccPreparedGeometry& newPrepared,
  const std::unordered_set<std::string>& dirtyDefLabels,
  const std::map<std::string, occ::handle<BRepTools_History>>& historyByDefLabel)
{
  domain::IdMappingSummary summary;
  if (!oldTopology.document || !oldTopology.topologyShapes)
  {
    return summary;
  }

  summary.beforeRevision = oldTopology.document->revision;
  summary.afterRevision = newPrepared.document.revision;

  std::unordered_map<std::string, std::string> oldPartToDefLabel;
  oldPartToDefLabel.reserve(oldTopology.document->xcafLabels.size());
  for (const auto& binding : oldTopology.document->xcafLabels)
  {
    if (!binding.geometryId.empty() && !binding.definitionLabel.empty())
    {
      oldPartToDefLabel[binding.geometryId] = binding.definitionLabel;
    }
  }

  std::unordered_set<std::string> newAssemblyPartIds;
  std::unordered_map<std::string, PartEntityCounts> newPartCounts;
  for (const auto& entity : newPrepared.document.entities)
  {
    if (entity.kind == domain::GeometryKind::Assembly || entity.kind == domain::GeometryKind::Part)
    {
      newAssemblyPartIds.insert(entity.id);
    }
    if (entity.kind == domain::GeometryKind::Part)
    {
      newPartCounts[entity.id] = {
        entity.solidCount, entity.faceCount, entity.edgeCount, entity.vertexCount};
    }
  }

  // Any Part whose XCAF definition label was not mutated and whose Part counts match
  // keeps its original TopoDS_TShape graph and identical subshape indexing across revisions.
  std::unordered_set<std::string> unchangedOwnerSet;
  for (const auto& entity : oldTopology.document->entities)
  {
    if (entity.kind != domain::GeometryKind::Part)
    {
      continue;
    }
    const auto defIt = oldPartToDefLabel.find(entity.id);
    if (defIt == oldPartToDefLabel.end() || dirtyDefLabels.count(defIt->second) > 0)
    {
      continue;
    }
    const auto newCountsIt = newPartCounts.find(entity.id);
    const PartEntityCounts oldCounts{
      entity.solidCount, entity.faceCount, entity.edgeCount, entity.vertexCount};
    if (newCountsIt != newPartCounts.end() && newCountsIt->second == oldCounts)
    {
      unchangedOwnerSet.insert(entity.id);
    }
  }
  summary.unchangedOwnerIds.assign(unchangedOwnerSet.begin(), unchangedOwnerSet.end());
  std::sort(summary.unchangedOwnerIds.begin(), summary.unchangedOwnerIds.end());

  // Build reverse shape lookup ONLY for dirty Parts (avoiding millions of entries for
  // untouched Parts in large assemblies).
  std::unordered_map<std::string, OwnerShapeLookup> newShapesByDirtyOwner;
  for (const auto& [newId, newShape] : newPrepared.topologyShapes)
  {
    if (newShape.IsNull())
    {
      continue;
    }
    const std::string_view ownerView = domain::extractTopologyOwnerId(newId);
    if (ownerView.empty())
    {
      continue;
    }
    const std::string ownerId(ownerView);
    if (unchangedOwnerSet.count(ownerId) > 0)
    {
      continue;
    }
    auto& lookup = newShapesByDirtyOwner[ownerId];
    if (!lookup.byShape.IsBound(newShape))
    {
      lookup.byShape.Bind(newShape, newId);
    }
    if (const TopoDS_TShape* tshape = newShape.TShape().get())
    {
      lookup.byTShape.emplace(tshape, newId);
    }
  }

  for (const auto& entity : oldTopology.document->entities)
  {
    if (entity.kind == domain::GeometryKind::Assembly || entity.kind == domain::GeometryKind::Part)
    {
      if (newAssemblyPartIds.find(entity.id) != newAssemblyPartIds.end())
      {
        summary.mappings.push_back({entity.id, entity.id});
        ++summary.mappedCount;
      }
      else
      {
        summary.unmappedOldIds.push_back(entity.id);
      }
      continue;
    }

    const std::string_view ownerView = domain::extractTopologyOwnerId(entity.id);
    if (!ownerView.empty() && unchangedOwnerSet.count(std::string(ownerView)) > 0)
    {
      ++summary.mappedCount;
      continue;
    }

    const auto oldShapeIt = oldTopology.topologyShapes->find(entity.id);
    if (oldShapeIt == oldTopology.topologyShapes->end() || oldShapeIt->second.IsNull())
    {
      summary.unmappedOldIds.push_back(entity.id);
      continue;
    }
    const TopoDS_Shape& oldShape = oldShapeIt->second;
    const std::string ownerId(ownerView);
    const auto ownerLookupIt = newShapesByDirtyOwner.find(ownerId);
    if (ownerLookupIt == newShapesByDirtyOwner.end())
    {
      summary.unmappedOldIds.push_back(entity.id);
      continue;
    }
    const OwnerShapeLookup& lookup = ownerLookupIt->second;

    std::vector<std::string> matchedNewIds;
    const auto addMatch = [&](const std::string& candidateId) {
      if (!candidateId.empty()
          && std::find(matchedNewIds.begin(), matchedNewIds.end(), candidateId)
             == matchedNewIds.end())
      {
        matchedNewIds.push_back(candidateId);
      }
    };
    const auto matchNewShape = [&](const TopoDS_Shape& candidateShape) {
      if (candidateShape.IsNull())
      {
        return;
      }
      if (lookup.byShape.IsBound(candidateShape))
      {
        addMatch(lookup.byShape.Find(candidateShape));
      }
      else if (const TopoDS_TShape* tshape = candidateShape.TShape().get())
      {
        if (const auto tIt = lookup.byTShape.find(tshape); tIt != lookup.byTShape.end())
        {
          addMatch(tIt->second);
        }
      }
    };

    matchNewShape(oldShape);

    if (matchedNewIds.empty())
    {
      const auto defIt = oldPartToDefLabel.find(ownerId);
      if (defIt != oldPartToDefLabel.end())
      {
        if (const auto histIt = historyByDefLabel.find(defIt->second);
            histIt != historyByDefLabel.end() && !histIt->second.IsNull())
        {
          const auto& hist = histIt->second;
          const auto collectFromHistory = [&](const TopoDS_Shape& queryShape) {
            const NCollection_List<TopoDS_Shape>& modified = hist->Modified(queryShape);
            for (NCollection_List<TopoDS_Shape>::Iterator it(modified); it.More(); it.Next())
            {
              matchNewShape(it.Value());
            }
          };
          collectFromHistory(oldShape);
          if (matchedNewIds.empty() && !oldShape.Location().IsIdentity())
          {
            collectFromHistory(oldShape.Located(TopLoc_Location()));
          }
        }
      }
    }

    if (!matchedNewIds.empty())
    {
      for (const std::string& newId : matchedNewIds)
      {
        summary.mappings.push_back({entity.id, newId});
      }
      ++summary.mappedCount;
    }
    else
    {
      summary.unmappedOldIds.push_back(entity.id);
    }
  }
  return summary;
}

domain::IdMappingSummary buildUndoRedoMappingSummary(
  const domain::IdMappingSummary& recorded,
  domain::GeometryRevision currentRev,
  domain::GeometryRevision nextRev,
  bool isUndo,
  const domain::GeometryDocument& currentDoc,
  const domain::GeometryDocument& restoredDoc)
{
  domain::IdMappingSummary summary;
  summary.beforeRevision = currentRev;
  summary.afterRevision = nextRev;

  std::unordered_set<std::string> restoredEntityIds;
  restoredEntityIds.reserve(restoredDoc.entities.size());
  std::unordered_set<std::string> restoredPartIds;
  for (const auto& entity : restoredDoc.entities)
  {
    restoredEntityIds.insert(entity.id);
    if (entity.kind == domain::GeometryKind::Part)
    {
      restoredPartIds.insert(entity.id);
    }
  }

  std::unordered_set<std::string> unchangedOwnerSet;
  for (const std::string& ownerId : recorded.unchangedOwnerIds)
  {
    if (restoredPartIds.count(ownerId) > 0 && unchangedOwnerSet.insert(ownerId).second)
    {
      summary.unchangedOwnerIds.push_back(ownerId);
    }
  }
  std::sort(summary.unchangedOwnerIds.begin(), summary.unchangedOwnerIds.end());

  std::unordered_set<std::string> mappedSourceIds;
  const auto translateId = [](const std::string& id, domain::GeometryRevision rev) {
    const std::string rewritten = domain::rewriteTopologyIdRevision(id, rev);
    return rewritten.empty() ? id : rewritten;
  };
  for (const auto& entry : recorded.mappings)
  {
    const std::string& rawSrc = isUndo ? entry.newId : entry.oldId;
    const std::string& rawDst = isUndo ? entry.oldId : entry.newId;
    if (rawSrc.empty() || rawDst.empty())
    {
      continue;
    }
    const std::string srcId = translateId(rawSrc, currentRev);
    const std::string dstId = translateId(rawDst, nextRev);
    if (restoredEntityIds.count(dstId) > 0)
    {
      summary.mappings.push_back({srcId, dstId});
      mappedSourceIds.insert(srcId);
    }
  }

  for (const auto& entity : currentDoc.entities)
  {
    if (entity.kind == domain::GeometryKind::Assembly || entity.kind == domain::GeometryKind::Part)
    {
      if (restoredEntityIds.count(entity.id) > 0)
      {
        ++summary.mappedCount;
      }
      else
      {
        summary.unmappedOldIds.push_back(entity.id);
      }
      continue;
    }
    const std::string_view ownerView = domain::extractTopologyOwnerId(entity.id);
    if (!ownerView.empty() && unchangedOwnerSet.count(std::string(ownerView)) > 0)
    {
      ++summary.mappedCount;
      continue;
    }
    if (mappedSourceIds.count(entity.id) > 0)
    {
      ++summary.mappedCount;
    }
    else
    {
      summary.unmappedOldIds.push_back(entity.id);
    }
  }
  return summary;
}
}

OccGeometryHealingService::OccGeometryHealingService(
  std::shared_ptr<OccGeometryRepository> repository)
  : repository_(std::move(repository))
{
}

domain::HealingPlan OccGeometryHealingService::planSafeAutomatic(
  domain::GeometryRevision revision,
  const domain::GeometryValidationReport& report) const
{
  domain::HealingPlan plan;
  plan.targetRevision = revision;
  plan.classification = domain::HealingClassification::SafeAutomatic;
  plan.summaryKey = "geometry.healing.plan.safeAutomatic";

  if (revision == 0 || report.revision != revision ||
      report.status != domain::GeometryValidationReportStatus::Completed)
  {
    return plan;
  }

  std::vector<std::string> tolTargets;
  std::vector<std::string> degTargets;
  std::set<std::string> affectedSet;
  for (const auto& issue : report.issues)
  {
    if (issue.repairability != domain::GeometryIssueRepairability::SafeAutomatic)
    {
      continue;
    }
    if (issue.code == "GEO_EXCESSIVE_TOLERANCE")
    {
      if (!issue.targetId.empty())
      {
        tolTargets.push_back(issue.targetId);
        affectedSet.insert(issue.targetId);
      }
      plan.addressedIssueIds.push_back(issue.id);
    }
    else if (issue.code == "GEO_DEGENERATED_EDGE")
    {
      if (!issue.targetId.empty())
      {
        degTargets.push_back(issue.targetId);
        affectedSet.insert(issue.targetId);
      }
      plan.addressedIssueIds.push_back(issue.id);
    }
  }

  if (!tolTargets.empty())
  {
    plan.actions.push_back({domain::HealingActionKind::FixTolerance, std::move(tolTargets), 0.05});
  }
  if (!degTargets.empty())
  {
    plan.actions.push_back({domain::HealingActionKind::FixDegeneratedEdges, std::move(degTargets), 1.0e-3});
  }
  plan.estimatedAffectedIds.assign(affectedSet.begin(), affectedSet.end());
  return plan;
}

domain::HealingPlan OccGeometryHealingService::planRepair(
  domain::GeometryRevision revision,
  domain::HealingActionKind kind,
  const std::vector<std::string>& targetIds,
  double toleranceMm,
  const std::vector<std::string>& issueIds) const
{
  domain::HealingPlan plan;
  plan.targetRevision = revision;
  plan.classification = domain::healingClassificationFor(kind);
  plan.addressedIssueIds = issueIds;
  plan.estimatedAffectedIds = targetIds;
  plan.actions.push_back({kind, targetIds, toleranceMm});
  plan.summaryKey = plan.classification == domain::HealingClassification::SafeAutomatic
    ? "geometry.healing.plan.safe"
    : "geometry.healing.plan.needsConfirmation";
  return plan;
}

HealingCommitResult OccGeometryHealingService::commitPlan(
  const domain::HealingPlan& plan,
  bool confirmed)
{
  using domain::HealingOperationStatus;
  if (!plan.isValid())
  {
    return {HealingOperationStatus::InvalidPlan, std::nullopt, std::nullopt,
      "Healing plan must specify a positive revision and at least one action"};
  }
  if (plan.classification == domain::HealingClassification::NeedsConfirmation && !confirmed)
  {
    return {HealingOperationStatus::ConfirmationRequired, std::nullopt, std::nullopt,
      "Topology-changing healing requires explicit user confirmation"};
  }
  if (!repository_)
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "Geometry repository is unavailable"};
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const auto xcafSnap = repository_->xcafDocument(plan.targetRevision);
  if (!xcafSnap.document || xcafSnap.document->revision != plan.targetRevision || xcafSnap.xcaf.IsNull())
  {
    const auto currentDoc = repository_->domainDocumentPtr();
    if (currentDoc && currentDoc->revision != plan.targetRevision && currentDoc->revision > 0)
    {
      return {HealingOperationStatus::RevisionMismatch, std::nullopt, std::nullopt,
        "Geometry revision changed before healing could be committed"};
    }
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "No active XCAF geometry document is loaded"};
  }

  const auto oldTopology = repository_->topologySnapshot(plan.targetRevision);
  const occ::handle<TDocStd_Document> liveDoc = xcafSnap.xcaf;
  const occ::handle<XCAFDoc_ShapeTool> shapeTool =
    XCAFDoc_DocumentTool::ShapeTool(liveDoc->Main());
  if (shapeTool.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "XCAF shape tool is unavailable"};
  }

  // Phase A: Purely read-only staging per target definition label.
  // Live XCAF document is untouched until every action succeeds.
  bool anyChanged = false;
  std::map<std::string, TopoDS_Shape> originalDefShapes;
  std::map<std::string, TopoDS_Shape> stagedDefShapes;
  std::unordered_set<std::string> dirtyDefLabels;
  std::map<std::string, occ::handle<BRepTools_History>> historyByDefLabel;
  for (const auto& action : plan.actions)
  {
    const auto defLabels = resolveDefinitionLabels(action.targetIds, *xcafSnap.document);
    if (defLabels.empty())
    {
      return {HealingOperationStatus::InvalidPlan, std::nullopt, std::nullopt,
        "No matching part definitions were found for the healing target"};
    }

    for (const auto& defLabelStr : defLabels)
    {
      TDF_Label refLabel;
      TDF_Tool::Label(liveDoc->GetData(), defLabelStr.c_str(), refLabel, false);
      if (refLabel.IsNull())
      {
        return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
          "Target XCAF definition label was not found"};
      }
      auto origIt = originalDefShapes.find(defLabelStr);
      if (origIt == originalDefShapes.end())
      {
        origIt = originalDefShapes.emplace(defLabelStr, XCAFDoc_ShapeTool::GetShape(refLabel)).first;
      }
      const auto stagedIt = stagedDefShapes.find(defLabelStr);
      const TopoDS_Shape& currentShape = stagedIt != stagedDefShapes.end()
        ? stagedIt->second
        : origIt->second;

      const auto applied = applySingleActionToShape(currentShape, action);
      if (!applied.ok)
      {
        return {HealingOperationStatus::RolledBack, std::nullopt, std::nullopt,
          applied.detail.empty() ? "Healing operation failed and was rolled back" : applied.detail};
      }
      if (applied.changed)
      {
        stagedDefShapes[defLabelStr] = applied.shape;
        dirtyDefLabels.insert(defLabelStr);
        anyChanged = true;
        if (!applied.history.IsNull())
        {
          auto& combined = historyByDefLabel[defLabelStr];
          if (combined.IsNull())
          {
            combined = applied.history;
          }
          else
          {
            combined->Merge(applied.history);
          }
        }
      }
    }
  }

  if (!anyChanged)
  {
    return {HealingOperationStatus::NoChangesNeeded, std::nullopt, std::nullopt,
      "No geometry modifications were required"};
  }

  // Phase B: Capture undo snapshot before mutating dirty definition labels, then apply
  // in-place with an RAII rollback guard so untouched Parts keep their original TopoDS_TShape
  // pointers and failed validation leaves the live XCAF document untouched.
  std::vector<std::uint8_t> beforeBytes;
  if (!serializeOccXcafToBytes(liveDoc, beforeBytes))
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not capture XCAF undo snapshot"};
  }

  bool committed = false;
  struct LiveDocRollbackGuard
  {
    const occ::handle<TDocStd_Document>& doc;
    const occ::handle<XCAFDoc_ShapeTool>& tool;
    const std::map<std::string, TopoDS_Shape>& originals;
    const std::unordered_set<std::string>& dirtyLabels;
    bool& isCommitted;

    ~LiveDocRollbackGuard()
    {
      if (isCommitted)
      {
        return;
      }
      for (const std::string& labelStr : dirtyLabels)
      {
        const auto it = originals.find(labelStr);
        if (it == originals.end())
        {
          continue;
        }
        TDF_Label label;
        TDF_Tool::Label(doc->GetData(), labelStr.c_str(), label, false);
        if (!label.IsNull())
        {
          tool->SetShape(label, it->second);
        }
      }
      tool->UpdateAssemblies();
    }
  } rollbackGuard{liveDoc, shapeTool, originalDefShapes, dirtyDefLabels, committed};

  for (const auto& [defLabelStr, newShape] : stagedDefShapes)
  {
    TDF_Label refLabel;
    TDF_Tool::Label(liveDoc->GetData(), defLabelStr.c_str(), refLabel, false);
    if (!refLabel.IsNull())
    {
      shapeTool->SetShape(refLabel, newShape);
    }
  }
  shapeTool->UpdateAssemblies();

  const domain::GeometryRevision nextRev = repository_->nextRevision();
  const auto prepared = describeOccXcafDocument(
    liveDoc, nextRev, xcafSnap.document->sourceName,
    xcafSnap.document->sourceLengthUnits, false);
  if (!prepared)
  {
    return {HealingOperationStatus::RolledBack, std::nullopt, std::nullopt,
      "Healing produced no displayable geometry; rolled back"};
  }

  const auto [beforeValidSolids, beforeTotalSolids] = countValidAndTotalSolids(*xcafSnap.document);
  const auto [afterValidSolids, afterTotalSolids] = countValidAndTotalSolids(prepared->document);
  if (afterValidSolids < beforeValidSolids ||
      (beforeTotalSolids > 0 && afterTotalSolids == 0) ||
      (plan.classification == domain::HealingClassification::SafeAutomatic &&
       afterTotalSolids < beforeTotalSolids))
  {
    return {HealingOperationStatus::RolledBack, std::nullopt, std::nullopt,
      "Healing reduced solid B-Rep validity; original geometry preserved"};
  }

  std::vector<std::uint8_t> afterBytes;
  if (!serializeOccXcafToBytes(liveDoc, afterBytes))
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not serialize healed XCAF snapshot"};
  }

  domain::HealingOperation operation;
  operation.operationId = newOperationUuid();
  operation.actionKind = plan.actions.front().kind;
  operation.classification = plan.classification;
  operation.targetIds = plan.estimatedAffectedIds;
  operation.beforeRevision = plan.targetRevision;
  operation.afterRevision = nextRev;
  operation.addressedIssueIds = plan.addressedIssueIds;
  operation.mappingSummary = buildIdMappingSummary(
    oldTopology, *prepared, dirtyDefLabels, historyByDefLabel);
  operation.confirmed = confirmed;
  operation.succeeded = true;
  operation.resultSummary = "Committed geometry healing";

  if (history_.currentIndex < history_.operations.size())
  {
    history_.operations.resize(history_.currentIndex);
    snapshots_.resize(history_.currentIndex);
  }
  history_.operations.push_back(operation);
  snapshots_.push_back({operation.operationId, std::move(beforeBytes), std::move(afterBytes)});
  history_.currentIndex = history_.operations.size();

  committed = true;
  auto committedDoc = prepared->document;
  repository_->replace(
    prepared->xcaf,
    std::move(prepared->document),
    std::move(prepared->records),
    std::move(prepared->topologyShapes),
    true);

  return {HealingOperationStatus::Succeeded, std::move(operation), std::move(committedDoc), {}};
}

HealingUndoRedoResult OccGeometryHealingService::undo(
  domain::GeometryRevision expectedCurrentRevision)
{
  using domain::HealingOperationStatus;
  if (!repository_)
  {
    return {HealingOperationStatus::Unavailable};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto currentDoc = repository_->domainDocument();
  if (currentDoc.revision == 0)
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt, "No geometry loaded"};
  }
  if (currentDoc.revision != expectedCurrentRevision)
  {
    return {HealingOperationStatus::RevisionMismatch, std::nullopt, std::nullopt,
      "Current geometry revision does not match undo request"};
  }
  if (!history_.canUndo() || history_.currentIndex > snapshots_.size())
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "No healing operation is available to undo"};
  }

  const std::size_t idx = history_.currentIndex - 1;
  const auto restoredXcaf = deserializeOccXcafFromBytes(snapshots_[idx].beforeXcafBytes);
  if (restoredXcaf.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not deserialize undo XCAF snapshot"};
  }

  const domain::GeometryRevision nextRev = repository_->nextRevision();
  const auto prepared = describeOccXcafDocument(
    restoredXcaf, nextRev, currentDoc.sourceName, currentDoc.sourceLengthUnits, false);
  if (!prepared)
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Restored undo snapshot has no displayable geometry"};
  }

  --history_.currentIndex;
  domain::HealingOperation transitionOp = history_.operations[idx];
  transitionOp.beforeRevision = currentDoc.revision;
  transitionOp.afterRevision = nextRev;
  transitionOp.mappingSummary = buildUndoRedoMappingSummary(
    history_.operations[idx].mappingSummary,
    currentDoc.revision,
    nextRev,
    true,
    currentDoc,
    prepared->document);
  auto restoredDoc = prepared->document;
  repository_->replace(
    prepared->xcaf,
    std::move(prepared->document),
    std::move(prepared->records),
    std::move(prepared->topologyShapes),
    true);
  return {HealingOperationStatus::Succeeded, std::move(transitionOp), std::move(restoredDoc), {}};
}

HealingUndoRedoResult OccGeometryHealingService::redo(
  domain::GeometryRevision expectedCurrentRevision)
{
  using domain::HealingOperationStatus;
  if (!repository_)
  {
    return {HealingOperationStatus::Unavailable};
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto currentDocPtr = repository_->domainDocumentPtr();
  if (!currentDocPtr || currentDocPtr->revision == 0)
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt, "No geometry loaded"};
  }
  if (currentDocPtr->revision != expectedCurrentRevision)
  {
    return {HealingOperationStatus::RevisionMismatch, std::nullopt, std::nullopt,
      "Current geometry revision does not match redo request"};
  }
  if (!history_.canRedo() || history_.currentIndex >= snapshots_.size())
  {
    return {HealingOperationStatus::Unavailable, std::nullopt, std::nullopt,
      "No healing operation is available to redo"};
  }

  const std::size_t idx = history_.currentIndex;
  const auto restoredXcaf = deserializeOccXcafFromBytes(snapshots_[idx].afterXcafBytes);
  if (restoredXcaf.IsNull())
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Could not deserialize redo XCAF snapshot"};
  }

  const domain::GeometryRevision nextRev = repository_->nextRevision();
  const auto prepared = describeOccXcafDocument(
    restoredXcaf, nextRev, currentDocPtr->sourceName, currentDocPtr->sourceLengthUnits, false);
  if (!prepared)
  {
    return {HealingOperationStatus::Failed, std::nullopt, std::nullopt,
      "Restored redo snapshot has no displayable geometry"};
  }

  ++history_.currentIndex;
  domain::HealingOperation transitionOp = history_.operations[idx];
  transitionOp.beforeRevision = currentDocPtr->revision;
  transitionOp.afterRevision = nextRev;
  transitionOp.mappingSummary = buildUndoRedoMappingSummary(
    history_.operations[idx].mappingSummary,
    currentDocPtr->revision,
    nextRev,
    false,
    *currentDocPtr,
    prepared->document);
  auto restoredDoc = prepared->document;
  repository_->replace(
    prepared->xcaf,
    std::move(prepared->document),
    std::move(prepared->records),
    std::move(prepared->topologyShapes),
    true);
  return {HealingOperationStatus::Succeeded, std::move(transitionOp), std::move(restoredDoc), {}};
}

domain::HealingHistory OccGeometryHealingService::history() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return history_;
}

std::vector<HealingUndoSnapshot> OccGeometryHealingService::reachableSnapshots() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshots_;
}

void OccGeometryHealingService::clearHistory()
{
  std::lock_guard<std::mutex> lock(mutex_);
  history_ = {};
  snapshots_.clear();
}

void OccGeometryHealingService::restoreHistory(
  domain::HealingHistory history,
  std::vector<HealingUndoSnapshot> snapshots)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (history.operations.size() != snapshots.size() ||
      history.currentIndex > history.operations.size())
  {
    history_ = {};
    snapshots_.clear();
    return;
  }
  history_ = std::move(history);
  snapshots_ = std::move(snapshots);
}
}
