#include "mesh_optimizer/NativeTetrahedralOptimizer.h"
#include "mesh_quality/MeshQuality.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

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

double minScaledJacobian(const cceda::mesh_quality::MeshQualityReport& report)
{
  double best = std::numeric_limits<double>::infinity();
  for (const auto& tet : report.tetrahedra)
  {
    if (tet.scaledJacobian)
    {
      best = (std::min)(best, *tet.scaledJacobian);
    }
  }
  return best;
}

double minDihedralDegrees(const cceda::mesh_quality::MeshQualityReport& report)
{
  double best = std::numeric_limits<double>::infinity();
  for (const auto& tet : report.tetrahedra)
  {
    if (tet.minimumDihedralAngleDegrees)
    {
      best = (std::min)(best, *tet.minimumDihedralAngleDegrees);
    }
  }
  return best;
}

double totalVolume(const cceda::mesh_quality::MeshQualityReport& report)
{
  double sum = 0.0;
  for (const auto& tet : report.tetrahedra)
  {
    sum += tet.signedVolumeCubicMillimeters;
  }
  return sum;
}

// Regular octahedron boundary (6 boundary nodes, 8 exterior triangles) with 1 interior node
// split into 8 tetrahedra. Moving the interior node off-center produces poor quality tets.
cceda::domain::MeshModel makeOctahedronWithInteriorNode(double ix, double iy, double iz)
{
  using namespace cceda::domain;
  MeshModel mesh;
  mesh.meshRevision = 1;
  mesh.sourceGeometryRevision = 1;
  mesh.creationTimeUtc = "2026-11-30T00:00:00Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15";
  mesh.conformity = MeshConformity::NonConformal;
  mesh.regions = {{1, {"solid-1"}}};
  const auto solidIdx = mesh.internGeometryId("solid-1");
  const auto faceIdx = mesh.internGeometryId("face-1");

  // 1:+X, 2:-X, 3:+Y, 4:-Y, 5:+Z, 6:-Z, 7:interior
  mesh.nodes = {
    {1, 1.0, 0.0, 0.0, faceIdx},
    {2, -1.0, 0.0, 0.0, faceIdx},
    {3, 0.0, 1.0, 0.0, faceIdx},
    {4, 0.0, -1.0, 0.0, faceIdx},
    {5, 0.0, 0.0, 1.0, faceIdx},
    {6, 0.0, 0.0, -1.0, faceIdx},
    {7, ix, iy, iz, solidIdx},
  };

  // Outward-oriented boundary triangles
  const std::vector<std::array<MeshNodeId, 3>> tris{
    {1, 3, 5},
    {3, 2, 5},
    {2, 4, 5},
    {4, 1, 5},
    {3, 1, 6},
    {2, 3, 6},
    {4, 2, 6},
    {1, 4, 6},
  };
  MeshElementId nextId = 1;
  for (const auto& t : tris)
  {
    mesh.elements.push_back({nextId++, MeshElementType::Triangle3, faceIdx, {t[0], t[1], t[2], 0}, 1});
  }
  // Positively-oriented tetrahedra: (a, c, b, 7) since outward normal (b-a)x(c-a) points away from 7
  for (const auto& t : tris)
  {
    mesh.elements.push_back({nextId++, MeshElementType::Tetrahedron4, solidIdx, {t[0], t[2], t[1], 7}, 1});
  }
  return mesh;
}

// Triangular bipyramid with base (1,2,3) in z=0 and apexes 4=(0,0,+h), 5=(0,0,-h).
// modeTwoTets=true -> 2 tets sharing interior face (1,2,3);
// modeTwoTets=false -> 3 tets sharing interior edge (4,5).
cceda::domain::MeshModel makeBipyramid(
  double baseRadius,
  double apexHeight,
  bool modeTwoTets,
  bool splitRegionsAtBase = false)
{
  using namespace cceda::domain;
  MeshModel mesh;
  mesh.meshRevision = 1;
  mesh.sourceGeometryRevision = 1;
  mesh.creationTimeUtc = "2026-11-30T00:00:00Z";
  mesh.backendId = "gmsh";
  mesh.backendVersion = "4.15";
  mesh.conformity = splitRegionsAtBase ? MeshConformity::Conformal : MeshConformity::NonConformal;

  const auto solid1 = mesh.internGeometryId("solid-1");
  const auto solid2 = splitRegionsAtBase ? mesh.internGeometryId("solid-2") : solid1;
  const auto faceExt = mesh.internGeometryId("face-ext");
  const auto faceIf = mesh.internGeometryId("face-interface");
  if (splitRegionsAtBase)
  {
    mesh.regions = {{1, {"solid-1"}}, {2, {"solid-2"}}};
  }
  else
  {
    mesh.regions = {{1, {"solid-1"}}};
  }

  constexpr double Pi = 3.14159265358979323846;
  mesh.nodes = {
    {1, baseRadius, 0.0, 0.0, faceExt},
    {2, baseRadius * std::cos(2.0 * Pi / 3.0), baseRadius * std::sin(2.0 * Pi / 3.0), 0.0, faceExt},
    {3, baseRadius * std::cos(4.0 * Pi / 3.0), baseRadius * std::sin(4.0 * Pi / 3.0), 0.0, faceExt},
    {4, 0.0, 0.0, apexHeight, faceExt},
    {5, 0.0, 0.0, -apexHeight, faceExt},
  };

  MeshElementId nextId = 1;
  // Upper 3 exterior faces (region 1)
  const std::vector<std::array<MeshNodeId, 3>> upperTris{{1, 2, 4}, {2, 3, 4}, {3, 1, 4}};
  for (const auto& t : upperTris)
  {
    mesh.elements.push_back({nextId++, MeshElementType::Triangle3, faceExt, {t[0], t[1], t[2], 0}, 1});
  }
  // Lower 3 exterior faces (region 2 if split else region 1)
  const MeshRegionId lowerRegion = splitRegionsAtBase ? 2 : 1;
  const std::vector<std::array<MeshNodeId, 3>> lowerTris{{2, 1, 5}, {3, 2, 5}, {1, 3, 5}};
  for (const auto& t : lowerTris)
  {
    mesh.elements.push_back({nextId++, MeshElementType::Triangle3, faceExt, {t[0], t[1], t[2], 0}, lowerRegion});
  }
  if (splitRegionsAtBase)
  {
    // Shared conformal interface triangle on base (1,2,3)
    mesh.elements.push_back({nextId++, MeshElementType::Triangle3, faceIf, {1, 2, 3, 0}, 1});
  }

  if (modeTwoTets)
  {
    mesh.elements.push_back({nextId++, MeshElementType::Tetrahedron4, solid1, {1, 2, 3, 4}, 1});
    mesh.elements.push_back({nextId++, MeshElementType::Tetrahedron4, solid2, {2, 1, 3, 5}, lowerRegion});
  }
  else
  {
    // 3 positively-oriented tets around vertical edge (4, 5)
    mesh.elements.push_back({nextId++, MeshElementType::Tetrahedron4, solid1, {1, 2, 5, 4}, 1});
    mesh.elements.push_back({nextId++, MeshElementType::Tetrahedron4, solid1, {2, 3, 5, 4}, 1});
    mesh.elements.push_back({nextId++, MeshElementType::Tetrahedron4, solid1, {3, 1, 5, 4}, 1});
  }
  return mesh;
}
} // namespace

int main()
{
  using namespace cceda::mesh_optimizer;
  using namespace cceda::mesh_quality;

  // 1. Interior vertex smoothing improves badly skewed octahedron interior node
  {
    const auto input = makeOctahedronWithInteriorNode(0.45, 0.35, 0.12);
    const auto beforeQ = evaluateMeshQuality(input, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(beforeQ.succeeded() && beforeQ.report->validForCommit(),
      "skewed octahedron input is structurally valid");

    NativeOptimizationOptions opts;
    opts.passCount = 4;
    opts.enableSmoothing = true;
    opts.enableTopologicalFlips = false;
    const auto res = optimizeTetrahedralMesh(input, opts);
    expect(res.succeeded, "interior smoothing succeeds");
    expect(res.stats.nodesSmoothed > 0, "interior node was smoothed");
    expect(res.stats.flips23Applied == 0 && res.stats.flips32Applied == 0,
      "flips remain zero when disabled");

    const auto afterQ = evaluateMeshQuality(res.mesh, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(afterQ.succeeded() && afterQ.report->validForCommit(),
      "smoothed mesh passes quality gate");
    expect(minScaledJacobian(*afterQ.report) > minScaledJacobian(*beforeQ.report) + 0.1,
      "smoothing substantially improves minimum scaled Jacobian");
    expect(minDihedralDegrees(*afterQ.report) > minDihedralDegrees(*beforeQ.report) + 5.0,
      "smoothing substantially improves minimum dihedral angle");
    expect(std::abs(totalVolume(*afterQ.report) - totalVolume(*beforeQ.report)) < 1e-12,
      "smoothing conserves exact total mesh volume");

    // Verify all 6 boundary nodes are bit-for-bit untouched
    for (std::size_t i = 0; i < 6; ++i)
    {
      expect(res.mesh.nodes[i].x == input.nodes[i].x
        && res.mesh.nodes[i].y == input.nodes[i].y
        && res.mesh.nodes[i].z == input.nodes[i].z,
        "boundary node coordinates remain bit-for-bit unchanged");
    }
    // Verify interior node moved close to origin
    const auto& moved = res.mesh.nodes[6];
    const double distFromOrigin = std::sqrt(moved.x * moved.x + moved.y * moved.y + moved.z * moved.z);
    expect(distFromOrigin < 0.05, "interior node converged near octahedron centroid");
  }

  // 2. 2-3 Bistellar Flip on flat bipyramid (short vertical distance between apexes)
  {
    const auto input = makeBipyramid(/*baseRadius=*/2.0, /*apexHeight=*/0.25, /*modeTwoTets=*/true);
    const auto beforeQ = evaluateMeshQuality(input, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(beforeQ.succeeded() && beforeQ.report->validForCommit(),
      "flat 2-tet bipyramid input is valid");

    NativeOptimizationOptions opts;
    opts.passCount = 2;
    opts.enableSmoothing = false;
    opts.enableTopologicalFlips = true;
    const auto res = optimizeTetrahedralMesh(input, opts);
    expect(res.succeeded, "2-3 flip optimization succeeds");
    expect(res.stats.flips23Applied == 1, "exactly one 2-3 bistellar flip applied");
    expect(res.stats.flips32Applied == 0, "no 3-2 flip applied on flat bipyramid");

    const auto afterQ = evaluateMeshQuality(res.mesh, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(afterQ.succeeded() && afterQ.report->validForCommit(),
      "2-3 flipped mesh passes quality gate");
    expect(afterQ.report->triangles.size() == 6 && afterQ.report->tetrahedra.size() == 3,
      "2-3 flip preserves 6 boundary triangles and produces 3 tetrahedra");
    expect(minScaledJacobian(*afterQ.report) > minScaledJacobian(*beforeQ.report),
      "2-3 flip improves minimum scaled Jacobian");
    expect(minDihedralDegrees(*afterQ.report) > minDihedralDegrees(*beforeQ.report),
      "2-3 flip improves minimum dihedral angle");
    expect(std::abs(totalVolume(*afterQ.report) - totalVolume(*beforeQ.report)) < 1e-12,
      "2-3 flip conserves exact volume");
  }

  // 3. 3-2 Bistellar Flip on tall bipyramid (long vertical interior edge)
  {
    const auto input = makeBipyramid(/*baseRadius=*/1.0, /*apexHeight=*/1.8, /*modeTwoTets=*/false);
    const auto beforeQ = evaluateMeshQuality(input, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(beforeQ.succeeded() && beforeQ.report->validForCommit(),
      "tall 3-tet bipyramid input is valid");

    NativeOptimizationOptions opts;
    opts.passCount = 2;
    opts.enableSmoothing = false;
    opts.enableTopologicalFlips = true;
    const auto res = optimizeTetrahedralMesh(input, opts);
    expect(res.succeeded, "3-2 flip optimization succeeds");
    expect(res.stats.flips32Applied == 1, "exactly one 3-2 bistellar flip applied");
    expect(res.stats.flips23Applied == 0, "no 2-3 flip applied on tall bipyramid");

    const auto afterQ = evaluateMeshQuality(res.mesh, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(afterQ.succeeded() && afterQ.report->validForCommit(),
      "3-2 flipped mesh passes quality gate");
    expect(afterQ.report->triangles.size() == 6 && afterQ.report->tetrahedra.size() == 2,
      "3-2 flip preserves 6 boundary triangles and produces 2 tetrahedra");
    expect(minScaledJacobian(*afterQ.report) > minScaledJacobian(*beforeQ.report),
      "3-2 flip improves minimum scaled Jacobian");
    expect(minDihedralDegrees(*afterQ.report) > minDihedralDegrees(*beforeQ.report),
      "3-2 flip improves minimum dihedral angle");
    expect(std::abs(totalVolume(*afterQ.report) - totalVolume(*beforeQ.report)) < 1e-12,
      "3-2 flip conserves exact volume");
  }

  // 4. Conformal multi-region interface protection: never flip across a shared region interface
  {
    const auto input = makeBipyramid(
      /*baseRadius=*/2.0, /*apexHeight=*/0.25, /*modeTwoTets=*/true, /*splitRegionsAtBase=*/true);
    const auto beforeQ = evaluateMeshQuality(input, cceda::domain::MeshValidationMode::CommittedMesh);
    expect(beforeQ.succeeded() && beforeQ.report->validForCommit(),
      "multi-region conformal bipyramid input is valid");

    NativeOptimizationOptions opts;
    opts.passCount = 3;
    const auto res = optimizeTetrahedralMesh(input, opts);
    expect(res.succeeded, "multi-region optimization succeeds");
    expect(res.stats.flips23Applied == 0 && res.stats.flips32Applied == 0,
      "conformal interface prevents cross-region 2-3 flip");
    expect(res.mesh.elements.size() == input.elements.size(),
      "conformal multi-region element count is preserved");
  }

  // 5. Determinism & cancellation & invalid input
  {
    const auto input = makeOctahedronWithInteriorNode(0.35, -0.25, 0.20);
    const auto first = optimizeTetrahedralMesh(input, {3, true, true, 1e-4});
    const auto second = optimizeTetrahedralMesh(input, {3, true, true, 1e-4});
    expect(first.succeeded && second.succeeded, "deterministic runs both succeed");
    expect(first.mesh.nodes.size() == second.mesh.nodes.size()
      && first.mesh.elements.size() == second.mesh.elements.size(),
      "deterministic runs produce identical counts");
    for (std::size_t i = 0; i < first.mesh.nodes.size(); ++i)
    {
      expect(first.mesh.nodes[i].x == second.mesh.nodes[i].x
        && first.mesh.nodes[i].y == second.mesh.nodes[i].y
        && first.mesh.nodes[i].z == second.mesh.nodes[i].z,
        "deterministic runs produce identical node coordinates");
    }

    const auto cancelled = optimizeTetrahedralMesh(input, {3, true, true, 1e-4},
      []() { return true; });
    expect(!cancelled.succeeded && cancelled.stats.cancelled,
      "cancellation callback aborts optimization cleanly");

    cceda::domain::MeshModel emptyMesh;
    const auto invalid = optimizeTetrahedralMesh(emptyMesh);
    expect(!invalid.succeeded && !invalid.errorDetail.empty(),
      "invalid empty mesh is rejected");
  }

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
