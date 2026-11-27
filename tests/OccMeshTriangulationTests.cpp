#include "visualization/OccMeshTriangulation.h"
#include "geometry/OccGeometryRepository.h"
#include "visualization/OccViewportController.h"

#include <Graphic3d_ZLayerId.hxx>
#include <Poly_Triangle.hxx>
#include <Prs3d_Drawer.hxx>
#include <Prs3d_ShadingAspect.hxx>
#include <Quantity_Color.hxx>
#include <gp_Pnt.hxx>

#include <cmath>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>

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

bool close(double left, double right)
{
  return std::abs(left - right) < 1.0e-12;
}

cceda::domain::MeshModel makeCommittedMesh()
{
  using namespace cceda::domain;

  MeshModel mesh;
  mesh.meshRevision = 7;
  mesh.sourceGeometryRevision = 3;
  mesh.creationTimeUtc = "2026-07-26T00:00:00.000Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15.2";
  mesh.conformity = MeshConformity::NonConformal;
  const auto v1 = mesh.internGeometryId("solid-1/vertex-1");
  const auto v2 = mesh.internGeometryId("solid-1/vertex-2");
  const auto v3 = mesh.internGeometryId("solid-1/vertex-3");
  const auto f1 = mesh.internGeometryId("solid-1/face-1");
  const auto s1 = mesh.internGeometryId("solid-1");
  mesh.nodes = {
    {10, 1.0, 0.0, 0.0, v1},
    {42, 0.0, 0.0, 0.0, v2},
    {900, 0.0, 1.0, 0.0, v3},
    {901, 0.0, 0.0, 1.0, NoMeshGeometryId},
  };
  mesh.elements = {
    {1001, MeshElementType::Triangle3, f1, {42, 900, 10, 0}, 11},
    {1002, MeshElementType::Tetrahedron4, s1, {10, 42, 900, 901}, 11},
  };
  mesh.regions = {
    {11, {"solid-1"}},
  };
  return mesh;
}
}

int main()
{
  using cceda::visualization::buildOccSurfaceTriangulation;

  const occ::handle<Poly_Triangulation> triangulation =
    buildOccSurfaceTriangulation(makeCommittedMesh());
  expect(!triangulation.IsNull(), "a valid committed mesh produces a surface triangulation");
  if (!triangulation.IsNull())
  {
    expect(triangulation->NbNodes() == 3,
      "tetrahedron-only interior nodes are omitted from the surface presentation");
    expect(triangulation->NbTriangles() == 1,
      "only Triangle3 elements become surface triangles");

    const gp_Pnt firstNode = triangulation->Node(1);
    const gp_Pnt secondNode = triangulation->Node(2);
    const gp_Pnt thirdNode = triangulation->Node(3);
    expect(close(firstNode.X(), 0.0) && close(firstNode.Y(), 0.0),
      "the first sparse node ID retains its coordinates");
    expect(close(secondNode.X(), 0.0) && close(secondNode.Y(), 1.0),
      "the second sparse node ID retains its coordinates");
    expect(close(thirdNode.X(), 1.0) && close(thirdNode.Y(), 0.0),
      "the third sparse node ID retains its coordinates");

    int node1 = 0;
    int node2 = 0;
    int node3 = 0;
    triangulation->Triangle(1).Get(node1, node2, node3);
    expect(node1 == 1 && node2 == 2 && node3 == 3,
      "triangle connectivity is remapped to OCCT one-based node indices");
    expect(triangulation->HasNormals(), "surface normals are computed for shaded display");

    occ::handle<AIS_Triangulation> presentation = new AIS_Triangulation(triangulation);
    cceda::visualization::configureOccSurfacePresentation(presentation);
    expect(presentation->Attributes()->HasOwnShadingAspect(),
      "the mesh surface presentation owns its shading style");
    const Quantity_Color expectedSurfaceColor(
      0.10, 0.55, 0.70, Quantity_TOC_sRGB);
    expect(presentation->Attributes()->ShadingAspect()->Color().Distance(
        expectedSurfaceColor) < 1.0e-12,
      "the mesh surface presentation uses the dedicated mesh color");
    expect(presentation->Attributes()->ShadingAspect()->Aspect()->ToDrawEdges(),
      "the mesh surface presentation draws triangle edges");
  }

  const occ::handle<Poly_Triangulation> triangleLocator =
    cceda::visualization::buildOccElementTriangulation(
      makeCommittedMesh(), 1001);
  expect(!triangleLocator.IsNull()
      && triangleLocator->NbNodes() == 3
      && triangleLocator->NbTriangles() == 1,
    "a Triangle3 issue produces one exact locator face");
  const occ::handle<Poly_Triangulation> tetrahedronLocator =
    cceda::visualization::buildOccElementTriangulation(
      makeCommittedMesh(), 1002);
  expect(!tetrahedronLocator.IsNull()
      && tetrahedronLocator->NbNodes() == 4
      && tetrahedronLocator->NbTriangles() == 4,
    "a Tetrahedron4 issue produces its four exact locator faces");
  if (!tetrahedronLocator.IsNull())
  {
    occ::handle<AIS_Triangulation> highlight =
      new AIS_Triangulation(tetrahedronLocator);
    cceda::visualization::configureOccElementHighlight(highlight);
    expect(highlight->ZLayer() == Graphic3d_ZLayerId_Topmost,
      "issue highlight uses independent depth so interior elements remain visible");
  }
  const cceda::visualization::OccElementTriangulations issueLocators =
    cceda::visualization::buildOccElementTriangulations(
      makeCommittedMesh(), {1001, 1002, 9999, 1001});
  const occ::handle<Poly_Triangulation> issueTriangulation =
    cceda::visualization::buildOccIssueTriangulation(issueLocators);
  expect(!issueTriangulation.IsNull()
      && issueTriangulation->NbNodes() == 7
      && issueTriangulation->NbTriangles() == 5,
    "accepted issue locators combine into one bounded issue-only presentation");
  expect(cceda::visualization::buildOccIssueTriangulation({}).IsNull(),
    "an empty accepted issue set has no issue-only presentation");
  expect(cceda::visualization::buildOccElementTriangulation(
      makeCommittedMesh(), 9999).IsNull(),
    "an unknown element ID cannot produce locator geometry");

  cceda::mesh_quality::MeshQualityThresholdProfile coloringProfile{
    "test-v1",
    {{cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
      {20.0, 10.0}}},
  };
  const auto colored = cceda::visualization::buildOccQualitySurfaceTriangulations(
    makeCommittedMesh(),
    cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
    coloringProfile);
  expect(!colored.at(static_cast<std::size_t>(
      cceda::mesh_quality::MeshQualityBand::Good)).IsNull()
      && colored.at(static_cast<std::size_t>(
        cceda::mesh_quality::MeshQualityBand::Good))->NbTriangles() == 1,
    "quality preparation places a passing triangle in the good band");
  expect(colored.at(static_cast<std::size_t>(
      cceda::mesh_quality::MeshQualityBand::Critical)).IsNull(),
    "quality preparation leaves empty bands without presentations");

  const auto invalidProfile = cceda::visualization::buildOccQualitySurfaceTriangulations(
    makeCommittedMesh(),
    cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
    {"invalid", {{cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
      {10.0, 20.0}}}});
  expect(std::all_of(invalidProfile.cbegin(), invalidProfile.cend(),
      [](const auto& value) { return value.IsNull(); }),
    "quality preparation rejects an invalid threshold profile");

  const cceda::mesh_quality::MeshQualityThresholdProfile volumeProfile{
    "volume-test/1",
    {{cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian,
      {0.3, 0.1}}},
  };
  const auto invertedVolumeColored = cceda::visualization::buildOccQualityVolumeTriangulations(
    makeCommittedMesh(),
    cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian,
    volumeProfile);
  expect(cceda::visualization::isVolumeQualityMetric(
      cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian)
      && !cceda::visualization::isVolumeQualityMetric(
        cceda::mesh_quality::MeshQualityMetric::TriangleArea),
    "volume quality metric classifier distinguishes Triangle3 and Tetrahedron4 metrics");
  expect(!invertedVolumeColored.at(static_cast<std::size_t>(
      cceda::mesh_quality::MeshQualityBand::Critical)).IsNull()
      && invertedVolumeColored.at(static_cast<std::size_t>(
        cceda::mesh_quality::MeshQualityBand::Critical))->NbTriangles() == 4,
    "an inverted tetrahedron renders in the Critical band");

  cceda::domain::MeshModel positiveMesh = makeCommittedMesh();
  positiveMesh.elements[1].nodeIds = {42, 10, 900, 901};
  const auto volumeColored = cceda::visualization::buildOccQualityVolumeTriangulations(
    positiveMesh,
    cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian,
    volumeProfile);
  expect(!volumeColored.at(static_cast<std::size_t>(
      cceda::mesh_quality::MeshQualityBand::Good)).IsNull()
      && volumeColored.at(static_cast<std::size_t>(
        cceda::mesh_quality::MeshQualityBand::Good))->NbTriangles() == 4,
    "a single good tetrahedron renders its 4 exterior boundary triangles");

  const auto signedVolumeColored = cceda::visualization::buildOccQualityVolumeTriangulations(
    positiveMesh,
    cceda::mesh_quality::MeshQualityMetric::TetrahedronSignedVolume,
    {"signed-volume-test/1", {}});
  expect(!signedVolumeColored.at(static_cast<std::size_t>(
      cceda::mesh_quality::MeshQualityBand::Good)).IsNull(),
    "signed-volume positive-required metric classifies valid tetrahedra without explicit boundaries");

  // Verify cached MeshQualityReport reuse without re-running evaluateMeshQuality.
  const auto evaluated = cceda::mesh_quality::evaluateMeshQuality(
    positiveMesh, cceda::domain::MeshValidationMode::CommittedMesh);
  expect(evaluated.succeeded() && evaluated.report.has_value(),
    "positive test mesh evaluates for cached-report tests");
  if (evaluated.report)
  {
    auto overridden = std::make_shared<cceda::mesh_quality::MeshQualityReport>(
      *evaluated.report);
    overridden->triangles.at(0).minimumAngleDegrees = 5.0; // Below critical (10.0)
    overridden->tetrahedra.at(0).scaledJacobian = 0.05;    // Below critical (0.1)

    const auto cachedSurface = cceda::visualization::buildOccQualitySurfaceTriangulations(
      positiveMesh,
      cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
      coloringProfile,
      overridden.get());
    expect(!cachedSurface.at(static_cast<std::size_t>(
        cceda::mesh_quality::MeshQualityBand::Critical)).IsNull()
        && cachedSurface.at(static_cast<std::size_t>(
          cceda::mesh_quality::MeshQualityBand::Good)).IsNull(),
      "surface quality coloring reuses cached per-element metrics when revisions and elements match");

    const auto cachedVolume = cceda::visualization::buildOccQualityVolumeTriangulations(
      positiveMesh,
      cceda::mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian,
      volumeProfile,
      overridden.get());
    expect(!cachedVolume.at(static_cast<std::size_t>(
        cceda::mesh_quality::MeshQualityBand::Critical)).IsNull()
        && cachedVolume.at(static_cast<std::size_t>(
          cceda::mesh_quality::MeshQualityBand::Good)).IsNull(),
      "volume quality coloring reuses cached per-element metrics when revisions and elements match");

    cceda::mesh_quality::MeshQualityReport staleReport = *overridden;
    staleReport.meshRevision = positiveMesh.meshRevision + 1;
    const auto staleFallbackSurface =
      cceda::visualization::buildOccQualitySurfaceTriangulations(
        positiveMesh,
        cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
        coloringProfile,
        &staleReport);
    expect(!staleFallbackSurface.at(static_cast<std::size_t>(
        cceda::mesh_quality::MeshQualityBand::Good)).IsNull()
        && staleFallbackSurface.at(static_cast<std::size_t>(
          cceda::mesh_quality::MeshQualityBand::Critical)).IsNull(),
      "a cached report from another mesh revision is rejected and re-evaluated");
  }

  const auto repository = std::make_shared<cceda::geometry::OccGeometryRepository>();
  cceda::visualization::OccViewportController controller(repository);
  const cceda::visualization::PreparedMeshPresentationPtr prepared =
    controller.prepareMeshPresentation(makeCommittedMesh(), {1001, 1002, 9999});
  expect(prepared != nullptr && prepared->meshRevision() == 7
      && prepared->sourceGeometryRevision() == 3 && prepared->triangleCount() == 1
      && prepared->locatableElementCount() == 2,
    "the opaque viewport contract retains exact revision and surface metadata");
  const cceda::visualization::MeshQualityColoringRequest coloringRequest{
    cceda::mesh_quality::MeshQualityMetric::TriangleMinimumAngle,
    coloringProfile,
  };
  const cceda::visualization::PreparedMeshPresentationPtr coloredPrepared =
    controller.prepareMeshPresentation(
      makeCommittedMesh(), {1001, 1002, 9999}, coloringRequest);
  expect(coloredPrepared != nullptr && coloredPrepared->meshRevision() == 7
      && coloredPrepared->triangleCount() == 1,
    "the viewport contract accepts revision-bound quality coloring preparation");
  expect(!controller.displayMeshPresentation(prepared),
    "display fails closed before the viewport has a native window");

  controller.setGeometryDisplayMode(cceda::visualization::GeometryDisplayMode::Wireframe);
  controller.setGeometryTransparent(true);
  expect(!controller.pickGeometryAt(10, 10).has_value(),
    "picking fails closed before the viewport has a native window");
  controller.highlight(1, "missing");


  cceda::domain::MeshModel invalidMesh = makeCommittedMesh();
  invalidMesh.elements.front().nodeIds[0] = 999999;
  expect(buildOccSurfaceTriangulation(invalidMesh).IsNull(),
    "an invalid committed mesh is rejected before conversion");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
