#include "OccViewportController.h"

#include "OccMeshTriangulation.h"
#include "geometry/OccGeometryRepository.h"

#include <AIS_DisplayMode.hxx>
#include <Aspect_TypeOfMarker.hxx>
#include <Aspect_TypeOfTriedronPosition.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <Bnd_Box.hxx>
#include <Graphic3d_ZLayerId.hxx>
#include <Prs3d_Drawer.hxx>
#include <Prs3d_PointAspect.hxx>
#include <Quantity_Color.hxx>
#include <V3d_TypeOfOrientation.hxx>
#include <V3d_TypeOfVisualization.hxx>

#include <algorithm>
#include <utility>

namespace cceda::visualization
{
namespace
{
class OccPreparedMeshPresentation final : public PreparedMeshPresentation
{
public:
  OccPreparedMeshPresentation(occ::handle<Poly_Triangulation> triangulation,
                              OccElementTriangulations elementTriangulations,
                              OccQualitySurfaceTriangulations qualityTriangulations,
                              bool volumeQualityColoring,
                              domain::MeshRevision meshRevision,
                              domain::GeometryRevision sourceGeometryRevision)
      : triangulation_(std::move(triangulation)),
        elementTriangulations_(std::move(elementTriangulations)),
        qualityTriangulations_(std::move(qualityTriangulations)),
        issueTriangulation_(buildOccIssueTriangulation(elementTriangulations_)),
        volumeQualityColoring_(volumeQualityColoring),
        meshRevision_(meshRevision),
        sourceGeometryRevision_(sourceGeometryRevision)
  {
  }

  domain::MeshRevision meshRevision() const noexcept override
  {
    return meshRevision_;
  }

  domain::GeometryRevision sourceGeometryRevision() const noexcept override
  {
    return sourceGeometryRevision_;
  }

  std::uint64_t triangleCount() const noexcept override
  {
    return triangulation_.IsNull()
      ? 0
      : static_cast<std::uint64_t>(triangulation_->NbTriangles());
  }

  std::uint64_t locatableElementCount() const noexcept override
  {
    return static_cast<std::uint64_t>(elementTriangulations_.size());
  }

  const occ::handle<Poly_Triangulation>& triangulation() const noexcept
  {
    return triangulation_;
  }

  occ::handle<Poly_Triangulation> elementTriangulation(
    domain::MeshElementId elementId) const
  {
    const auto found = elementTriangulations_.find(elementId);
    return found == elementTriangulations_.end()
      ? occ::handle<Poly_Triangulation>{}
      : found->second;
  }

  const occ::handle<Poly_Triangulation>& issueTriangulation() const noexcept
  {
    return issueTriangulation_;
  }

  const OccQualitySurfaceTriangulations& qualityTriangulations() const noexcept
  {
    return qualityTriangulations_;
  }

  bool isVolumeQualityColoring() const noexcept
  {
    return volumeQualityColoring_;
  }

private:
  occ::handle<Poly_Triangulation> triangulation_;
  OccElementTriangulations elementTriangulations_;
  OccQualitySurfaceTriangulations qualityTriangulations_{};
  occ::handle<Poly_Triangulation> issueTriangulation_;
  bool volumeQualityColoring_ = false;
  domain::MeshRevision meshRevision_ = 0;
  domain::GeometryRevision sourceGeometryRevision_ = 0;
};
}

OccViewportController::OccViewportController(
  std::shared_ptr<geometry::OccGeometryRepository> repository)
    : repository_(std::move(repository))
{
}

void OccViewportController::attach(NativeWindowHandle window)
{
  if (ready())
  {
    return;
  }

  BRepMesh_IncrementalMesh::SetParallelDefault(true);

  displayConnection_ = new Aspect_DisplayConnection();
  graphicDriver_ = new OpenGl_GraphicDriver(displayConnection_);
  viewer_ = new V3d_Viewer(graphicDriver_);
  viewer_->SetDefaultLights();
  viewer_->SetLightOn();

  view_ = viewer_->CreateView();
  window_ = new WNT_Window(reinterpret_cast<Aspect_Handle>(window));
  view_->SetWindow(window_);
  view_->SetBackgroundColor(Quantity_Color(0.91, 0.93, 0.95, Quantity_TOC_sRGB));
  view_->SetProj(V3d_TypeOfOrientation_Zup_AxoRight);
  view_->TriedronDisplay(Aspect_TOTP_LEFT_LOWER, Quantity_NOC_GRAY40, 0.08, V3d_ZBUFFER);
  if (!window_->IsMapped())
  {
    window_->Map();
  }

  context_ = new AIS_InteractiveContext(viewer_);
  context_->SetDisplayMode(AIS_Shaded, false);
  view_->MustBeResized();
  view_->Redraw();
}

void OccViewportController::resize()
{
  if (ready())
  {
    view_->MustBeResized();
    view_->Redraw();
  }
}

void OccViewportController::redraw()
{
  if (ready())
  {
    view_->Redraw();
  }
}

void OccViewportController::displayCurrentGeometry()
{
  if (!ready())
  {
    return;
  }

  context_->RemoveAll(false);
  subshapeHighlight_.Nullify();
  meshPresentation_.Nullify();
  meshIssuesPresentation_.Nullify();
  for (auto& presentation : meshQualityPresentations_)
  {
    presentation.Nullify();
  }
  meshElementHighlight_.Nullify();
  displayedMeshPresentation_.reset();
  meshVisible_ = false;
  qualityColoring_ = false;
  issueElementsOnly_ = false;
  presentations_.clear();
  const int displayMode = geometryDisplayMode_ == GeometryDisplayMode::Wireframe
    ? AIS_WireFrame : AIS_Shaded;
  for (const geometry::OccShapeRecord& record : repository_->displayShapes())
  {
    if (record.shape.IsNull())
    {
      continue;
    }

    occ::handle<AIS_Shape> presentation = new AIS_Shape(record.shape);
    presentation->SetColor(record.color);
    context_->Display(presentation, displayMode, 0, false);
    if (geometryTransparent_)
    {
      context_->SetTransparency(presentation, 0.55, false);
    }
    presentations_.emplace(record.id, presentation);
  }
  fitAll();
}

PreparedMeshPresentationPtr OccViewportController::prepareMeshPresentation(
  const domain::MeshModel& mesh,
  const std::vector<domain::MeshElementId>& locatableElementIds,
  const std::optional<MeshQualityColoringRequest>& coloring) const
{
  occ::handle<Poly_Triangulation> triangulation = buildOccSurfaceTriangulation(mesh);
  if (triangulation.IsNull())
  {
    return {};
  }

  OccQualitySurfaceTriangulations qualityTriangulations{};
  bool volumeColoring = false;
  if (coloring)
  {
    volumeColoring = isVolumeQualityMetric(coloring->metric);
    const mesh_quality::MeshQualityReport* cachedReport =
      coloring->cachedReport.get();
    qualityTriangulations = volumeColoring
      ? buildOccQualityVolumeTriangulations(
          mesh, coloring->metric, coloring->profile, cachedReport)
      : buildOccQualitySurfaceTriangulations(
          mesh, coloring->metric, coloring->profile, cachedReport);
  }

  return std::make_shared<OccPreparedMeshPresentation>(
    std::move(triangulation),
    buildOccElementTriangulations(mesh, locatableElementIds),
    std::move(qualityTriangulations),
    volumeColoring,
    mesh.meshRevision,
    mesh.sourceGeometryRevision);
}

bool OccViewportController::displayMeshPresentation(
  const PreparedMeshPresentationPtr& presentation)
{
  if (!ready() || presentation == nullptr)
  {
    return false;
  }

  const auto prepared =
    std::dynamic_pointer_cast<const OccPreparedMeshPresentation>(presentation);
  if (prepared == nullptr || prepared->triangulation().IsNull())
  {
    return false;
  }

  clearMeshPresentation();
  meshPresentation_ = new AIS_Triangulation(prepared->triangulation());
  configureOccSurfacePresentation(meshPresentation_);
  qualityColoring_ = false;
  for (std::size_t index = 0; index < prepared->qualityTriangulations().size(); ++index)
  {
    const occ::handle<Poly_Triangulation>& triangulation =
      prepared->qualityTriangulations().at(index);
    if (triangulation.IsNull())
    {
      continue;
    }
    meshQualityPresentations_.at(index) = new AIS_Triangulation(triangulation);
    const mesh_quality::MeshQualityColor color = mesh_quality::colorForBand(
      static_cast<mesh_quality::MeshQualityBand>(index));
    const Quantity_Color quantityColor(
      color.red / 255.0, color.green / 255.0, color.blue / 255.0,
      Quantity_TOC_sRGB);
    configureOccSurfacePresentation(meshQualityPresentations_.at(index));
    meshQualityPresentations_.at(index)->SetColor(quantityColor);
    meshQualityPresentations_.at(index)->Attributes()->ShadingAspect()->SetColor(
      quantityColor);
    qualityColoring_ = true;
  }
  if (prepared->isVolumeQualityColoring()
    && !meshQualityPresentations_.at(0).IsNull()
    && (!meshQualityPresentations_.at(1).IsNull()
      || !meshQualityPresentations_.at(2).IsNull()
      || !meshQualityPresentations_.at(3).IsNull()))
  {
    meshQualityPresentations_.at(0)->SetTransparency(0.78);
  }
  if (!prepared->issueTriangulation().IsNull())
  {
    meshIssuesPresentation_ =
      new AIS_Triangulation(prepared->issueTriangulation());
    configureOccSurfacePresentation(meshIssuesPresentation_);
  }
  context_->ClearSelected(false);
  setGeometryVisible(false);
  displayMeshSurface();
  displayedMeshPresentation_ = presentation;
  meshVisible_ = true;
  issueElementsOnly_ = false;
  view_->Redraw();
  return true;
}

void OccViewportController::clearMeshPresentation()
{
  if (ready() && !meshElementHighlight_.IsNull())
  {
    context_->Remove(meshElementHighlight_, false);
  }
  if (ready() && !meshPresentation_.IsNull())
  {
    context_->Remove(meshPresentation_, false);
  }
  if (ready() && !meshIssuesPresentation_.IsNull())
  {
    context_->Remove(meshIssuesPresentation_, false);
  }
  if (ready())
  {
    for (auto& presentation : meshQualityPresentations_)
    {
      if (!presentation.IsNull())
      {
        context_->Remove(presentation, false);
      }
      presentation.Nullify();
    }
  }
  meshPresentation_.Nullify();
  meshIssuesPresentation_.Nullify();
  meshElementHighlight_.Nullify();
  displayedMeshPresentation_.reset();
  meshVisible_ = false;
  qualityColoring_ = false;
  issueElementsOnly_ = false;
  setGeometryVisible(true);
  if (ready())
  {
    view_->Redraw();
  }
}

void OccViewportController::setMeshVisible(bool visible)
{
  if (!ready() || meshPresentation_.IsNull() || meshVisible_ == visible)
  {
    return;
  }

  if (visible)
  {
    context_->ClearSelected(false);
    setGeometryVisible(false);
    displayMeshSurface();
  }
  else
  {
    if (!meshElementHighlight_.IsNull())
    {
      context_->Remove(meshElementHighlight_, false);
      meshElementHighlight_.Nullify();
    }
    eraseMeshSurface();
    setGeometryVisible(true);
  }
  meshVisible_ = visible;
  view_->Redraw();
}

bool OccViewportController::setIssueElementsOnly(
  domain::MeshRevision meshRevision, bool enabled)
{
  if (!ready() || !meshVisible_ || meshRevision == 0
    || displayedMeshPresentation_ == nullptr
    || displayedMeshPresentation_->meshRevision() != meshRevision
    || (enabled && meshIssuesPresentation_.IsNull()))
  {
    return false;
  }
  if (issueElementsOnly_ == enabled)
  {
    return true;
  }

  eraseMeshSurface();
  issueElementsOnly_ = enabled;
  displayMeshSurface();
  view_->Redraw();
  return true;
}

bool OccViewportController::highlightMeshElement(
  domain::MeshRevision meshRevision,
  domain::MeshElementId elementId)
{
  if (!ready() || !meshVisible_ || meshRevision == 0 || elementId == 0
    || displayedMeshPresentation_ == nullptr
    || displayedMeshPresentation_->meshRevision() != meshRevision)
  {
    return false;
  }
  const auto prepared =
    std::dynamic_pointer_cast<const OccPreparedMeshPresentation>(
      displayedMeshPresentation_);
  if (prepared == nullptr)
  {
    return false;
  }
  const occ::handle<Poly_Triangulation> locator =
    prepared->elementTriangulation(elementId);
  if (locator.IsNull())
  {
    return false;
  }

  if (!meshElementHighlight_.IsNull())
  {
    context_->Remove(meshElementHighlight_, false);
  }
  meshElementHighlight_ = new AIS_Triangulation(locator);
  configureOccElementHighlight(meshElementHighlight_);
  context_->ClearSelected(false);
  context_->Display(meshElementHighlight_, 0, -1, false);
  Bnd_Box bounds;
  meshElementHighlight_->BoundingBox(bounds);
  if (!bounds.IsVoid())
  {
    view_->FitAll(bounds, 0.15, false);
    view_->ZFitAll();
  }
  view_->Redraw();
  return true;
}

void OccViewportController::fitAll()
{
  if (ready())
  {
    view_->FitAll(0.01, false);
    view_->ZFitAll();
    view_->Redraw();
  }
}

void OccViewportController::setIsometric()
{
  if (ready())
  {
    view_->SetProj(V3d_TypeOfOrientation_Zup_AxoRight);
    fitAll();
  }
}

void OccViewportController::setGeometryDisplayMode(GeometryDisplayMode mode)
{
  geometryDisplayMode_ = mode;
  if (!ready())
  {
    return;
  }
  const int displayMode = geometryDisplayMode_ == GeometryDisplayMode::Wireframe
    ? AIS_WireFrame : AIS_Shaded;
  for (const auto& [id, presentation] : presentations_)
  {
    (void)id;
    context_->SetDisplayMode(presentation, displayMode, false);
  }
  if (!meshVisible_)
  {
    view_->Redraw();
  }
}

void OccViewportController::setGeometryTransparent(bool transparent)
{
  geometryTransparent_ = transparent;
  if (!ready())
  {
    return;
  }
  const double value = geometryTransparent_ ? 0.55 : 0.0;
  for (const auto& [id, presentation] : presentations_)
  {
    (void)id;
    context_->SetTransparency(presentation, value, false);
  }
  if (!meshVisible_)
  {
    view_->Redraw();
  }
}

std::optional<std::string> OccViewportController::pickGeometryAt(int x, int y)
{
  if (!ready() || meshVisible_)
  {
    return std::nullopt;
  }
  context_->MoveTo(x, y, view_, false);
  context_->SelectDetected();
  context_->InitSelected();
  if (!context_->MoreSelected())
  {
    view_->Redraw();
    return std::nullopt;
  }
  const occ::handle<AIS_InteractiveObject> picked = context_->SelectedInteractive();
  for (const auto& [id, presentation] : presentations_)
  {
    if (presentation == picked)
    {
      view_->Redraw();
      return id;
    }
  }
  view_->Redraw();
  return std::nullopt;
}

void OccViewportController::highlight(
  domain::GeometryRevision revision, std::string_view geometryId)
{
  if (!ready())
  {
    return;
  }

  context_->ClearSelected(false);
  if (!subshapeHighlight_.IsNull())
  {
    context_->Remove(subshapeHighlight_, false);
    subshapeHighlight_.Nullify();
  }
  if (meshVisible_)
  {
    view_->Redraw();
    return;
  }

  const std::string id(geometryId);
  const auto found = presentations_.find(id);
  if (found != presentations_.end())
  {
    context_->SetSelected(found->second, false);
  }
  else
  {
    const auto target = repository_->lookupTopologyShape(revision, id);
    if (target.status == geometry::OccShapeLookupStatus::Found && !target.shape.IsNull()
      )
    {
      subshapeHighlight_ = new AIS_Shape(target.shape);
      subshapeHighlight_->SetColor(Quantity_Color(Quantity_NOC_ORANGE));
      subshapeHighlight_->SetWidth(3.0);
      subshapeHighlight_->SetZLayer(Graphic3d_ZLayerId_Topmost);
      const TopAbs_ShapeEnum shapeType = target.shape.ShapeType();
      if (shapeType == TopAbs_VERTEX)
      {
        subshapeHighlight_->Attributes()->SetPointAspect(
          new Prs3d_PointAspect(Aspect_TOM_O_STAR, Quantity_NOC_ORANGE, 4.0));
        context_->Display(subshapeHighlight_, AIS_WireFrame, -1, false);
      }
      else if (shapeType == TopAbs_FACE)
      {
        subshapeHighlight_->SetWidth(3.0);
        context_->Display(subshapeHighlight_, AIS_Shaded, -1, false);
      }
      else
      {
        const double width = (shapeType == TopAbs_EDGE || shapeType == TopAbs_WIRE) ? 4.0 : 3.0;
        subshapeHighlight_->SetWidth(width);
        context_->Display(subshapeHighlight_, AIS_WireFrame, -1, false);
      }
    }
  }
  view_->Redraw();
}

void OccViewportController::startRotation(int x, int y)
{
  if (ready())
  {
    view_->StartRotation(x, y);
  }
}

void OccViewportController::rotate(int x, int y)
{
  if (ready())
  {
    view_->Rotation(x, y);
  }
}

void OccViewportController::pan(int deltaX, int deltaY)
{
  if (ready())
  {
    view_->Pan(deltaX, deltaY);
  }
}

void OccViewportController::zoom(double factor)
{
  if (ready())
  {
    view_->SetZoom(std::clamp(factor, 0.1, 10.0), true);
    view_->Redraw();
  }
}

bool OccViewportController::ready() const noexcept
{
  return !view_.IsNull() && !context_.IsNull();
}

void OccViewportController::displayMeshSurface()
{
  if (!ready())
  {
    return;
  }
  if (issueElementsOnly_)
  {
    if (!meshIssuesPresentation_.IsNull())
    {
      context_->Display(meshIssuesPresentation_, 0, -1, false);
    }
    return;
  }
  if (qualityColoring_)
  {
    for (const auto& presentation : meshQualityPresentations_)
    {
      if (!presentation.IsNull())
      {
        context_->Display(presentation, 0, -1, false);
      }
    }
    return;
  }
  if (!meshPresentation_.IsNull())
  {
    context_->Display(meshPresentation_, 0, -1, false);
  }
}

void OccViewportController::eraseMeshSurface()
{
  if (!ready())
  {
    return;
  }
  if (!meshIssuesPresentation_.IsNull())
  {
    context_->Erase(meshIssuesPresentation_, false);
  }
  for (const auto& presentation : meshQualityPresentations_)
  {
    if (!presentation.IsNull())
    {
      context_->Erase(presentation, false);
    }
  }
  if (!meshPresentation_.IsNull())
  {
    context_->Erase(meshPresentation_, false);
  }
}

void OccViewportController::setGeometryVisible(bool visible)
{
  if (!ready())
  {
    return;
  }

  if (!visible && !subshapeHighlight_.IsNull())
  {
    context_->Remove(subshapeHighlight_, false);
    subshapeHighlight_.Nullify();
  }

  const int displayMode = geometryDisplayMode_ == GeometryDisplayMode::Wireframe
    ? AIS_WireFrame : AIS_Shaded;
  for (const auto& [id, presentation] : presentations_)
  {
    (void)id;
    if (visible)
    {
      context_->Display(presentation, displayMode, 0, false);
    if (geometryTransparent_)
    {
      context_->SetTransparency(presentation, 0.55, false);
    }
    }
    else
    {
      context_->Erase(presentation, false);
    }
  }
}
}
