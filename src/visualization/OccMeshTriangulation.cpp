#include "OccMeshTriangulation.h"

#include <Graphic3d_AspectFillArea3d.hxx>
#include <Graphic3d_ZLayerId.hxx>
#include <Poly_Triangle.hxx>
#include <Prs3d_Drawer.hxx>
#include <Prs3d_ShadingAspect.hxx>
#include <Quantity_Color.hxx>
#include <gp_Pnt.hxx>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cceda::visualization
{
namespace
{
using NodeLookup =
  std::unordered_map<domain::MeshNodeId, const domain::MeshNode*>;

occ::handle<Poly_Triangulation> buildElementTriangulation(
  const domain::MeshElement& element,
  const NodeLookup& nodesById)
{
  const int nodeCount = element.type == domain::MeshElementType::Triangle3
    ? 3 : 4;
  const int triangleCount = element.type == domain::MeshElementType::Triangle3
    ? 1 : 4;
  occ::handle<Poly_Triangulation> triangulation =
    new Poly_Triangulation(nodeCount, triangleCount, false, false);
  for (int index = 0; index < nodeCount; ++index)
  {
    const auto found = nodesById.find(
      element.nodeIds[static_cast<std::size_t>(index)]);
    if (found == nodesById.end())
    {
      return {};
    }
    const domain::MeshNode& node = *found->second;
    triangulation->SetNode(index + 1, gp_Pnt(node.x, node.y, node.z));
  }

  if (element.type == domain::MeshElementType::Triangle3)
  {
    triangulation->SetTriangle(1, Poly_Triangle(1, 2, 3));
  }
  else
  {
    triangulation->SetTriangle(1, Poly_Triangle(1, 3, 2));
    triangulation->SetTriangle(2, Poly_Triangle(1, 2, 4));
    triangulation->SetTriangle(3, Poly_Triangle(2, 3, 4));
    triangulation->SetTriangle(4, Poly_Triangle(3, 1, 4));
  }
  triangulation->ComputeNormals();
  triangulation->UpdateCachedMinMax();
  return triangulation;
}

occ::handle<Poly_Triangulation> buildTriangulationFromNodeTriplets(
  const NodeLookup& nodesById,
  const std::vector<std::array<domain::MeshNodeId, 3>>& triangles)
{
  if (triangles.empty()
    || triangles.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
  {
    return {};
  }

  std::unordered_map<domain::MeshNodeId, int> surfaceNodeIndices;
  std::vector<const domain::MeshNode*> surfaceNodes;
  for (const auto& tri : triangles)
  {
    for (const domain::MeshNodeId nodeId : tri)
    {
      if (surfaceNodeIndices.find(nodeId) != surfaceNodeIndices.end())
      {
        continue;
      }
      if (surfaceNodes.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
      {
        return {};
      }

      const auto node = nodesById.find(nodeId);
      if (node == nodesById.end())
      {
        return {};
      }
      const int occIndex = static_cast<int>(surfaceNodes.size()) + 1;
      surfaceNodeIndices.emplace(nodeId, occIndex);
      surfaceNodes.push_back(node->second);
    }
  }

  occ::handle<Poly_Triangulation> triangulation =
    new Poly_Triangulation(static_cast<int>(surfaceNodes.size()),
                           static_cast<int>(triangles.size()),
                           false,
                           false);
  for (std::size_t index = 0; index < surfaceNodes.size(); ++index)
  {
    const domain::MeshNode& node = *surfaceNodes[index];
    triangulation->SetNode(static_cast<int>(index) + 1, gp_Pnt(node.x, node.y, node.z));
  }

  int triangleIndex = 1;
  for (const auto& tri : triangles)
  {
    triangulation->SetTriangle(
      triangleIndex++,
      Poly_Triangle(surfaceNodeIndices.at(tri[0]),
                    surfaceNodeIndices.at(tri[1]),
                    surfaceNodeIndices.at(tri[2])));
  }

  triangulation->ComputeNormals();
  triangulation->UpdateCachedMinMax();
  return triangulation;
}

occ::handle<Poly_Triangulation> buildOccSurfaceTriangulationImpl(
  const domain::MeshModel& mesh,
  const std::unordered_set<domain::MeshElementId>* selectedElements)
{
  const domain::MeshValidationReport report =
    domain::validateMeshModel(mesh, domain::MeshValidationMode::CommittedMesh);
  if (!report.valid()
    || report.triangleCount > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
  {
    return {};
  }

  NodeLookup nodesById;
  nodesById.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    nodesById.emplace(node.id, &node);
  }

  std::vector<std::array<domain::MeshNodeId, 3>> triangles;
  triangles.reserve(static_cast<std::size_t>(report.triangleCount));
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3
      && (selectedElements == nullptr
        || selectedElements->find(element.id) != selectedElements->end()))
    {
      triangles.push_back({element.nodeIds[0], element.nodeIds[1], element.nodeIds[2]});
    }
  }
  return buildTriangulationFromNodeTriplets(nodesById, triangles);
}

struct SortedTriangleKey
{
  std::array<domain::MeshNodeId, 3> nodes{};
  bool operator==(const SortedTriangleKey& other) const noexcept
  {
    return nodes == other.nodes;
  }
};

struct SortedTriangleKeyHash
{
  std::size_t operator()(const SortedTriangleKey& key) const noexcept
  {
    const std::size_t h0 = std::hash<domain::MeshNodeId>{}(key.nodes[0]);
    const std::size_t h1 = std::hash<domain::MeshNodeId>{}(key.nodes[1]);
    const std::size_t h2 = std::hash<domain::MeshNodeId>{}(key.nodes[2]);
    return h0 ^ (h1 * 0x9e3779b97f4a7c15ULL + 0x9e3779b9 + (h0 << 6) + (h0 >> 2))
      ^ (h2 * 0xbf58476d1ce4e5b9ULL);
  }
};

SortedTriangleKey makeSortedKey(domain::MeshNodeId a, domain::MeshNodeId b, domain::MeshNodeId c)
{
  std::array<domain::MeshNodeId, 3> sorted{a, b, c};
  std::sort(sorted.begin(), sorted.end());
  return {sorted};
}

std::optional<double> tetrahedronMetricValue(
  const mesh_quality::TetrahedronQuality& quality,
  mesh_quality::MeshQualityMetric metric)
{
  switch (metric)
  {
    case mesh_quality::MeshQualityMetric::TetrahedronSignedVolume:
      return quality.signedVolumeCubicMillimeters;
    case mesh_quality::MeshQualityMetric::TetrahedronAspectRatio:
      return quality.aspectRatio;
    case mesh_quality::MeshQualityMetric::TetrahedronMinimumDihedralAngle:
      return quality.minimumDihedralAngleDegrees;
    case mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian:
      return quality.scaledJacobian;
    default:
      return std::nullopt;
  }
}

std::optional<double> triangleMetricValue(
  const mesh_quality::TriangleQuality& quality,
  mesh_quality::MeshQualityMetric metric)
{
  switch (metric)
  {
    case mesh_quality::MeshQualityMetric::TriangleArea:
      return quality.areaSquareMillimeters;
    case mesh_quality::MeshQualityMetric::TriangleAspectRatio:
      return quality.aspectRatio;
    case mesh_quality::MeshQualityMetric::TriangleMinimumAngle:
      return quality.minimumAngleDegrees;
    case mesh_quality::MeshQualityMetric::TriangleMaximumAngle:
      return quality.maximumAngleDegrees;
    case mesh_quality::MeshQualityMetric::TetrahedronSignedVolume:
    case mesh_quality::MeshQualityMetric::TetrahedronAspectRatio:
    case mesh_quality::MeshQualityMetric::TetrahedronMinimumDihedralAngle:
    case mesh_quality::MeshQualityMetric::TetrahedronScaledJacobian:
      return std::nullopt;
    case mesh_quality::MeshQualityMetric::TriangleNormalConsistent:
      return std::nullopt;
  }
  return std::nullopt;
}

bool canReuseCachedReport(
  const domain::MeshModel& mesh,
  const mesh_quality::MeshQualityReport& report) noexcept
{
  if (mesh.meshRevision == 0
    || mesh.sourceGeometryRevision == 0
    || report.meshRevision != mesh.meshRevision
    || report.sourceGeometryRevision != mesh.sourceGeometryRevision)
  {
    return false;
  }

  std::size_t triangleIndex = 0;
  std::size_t tetrahedronIndex = 0;
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type == domain::MeshElementType::Triangle3)
    {
      if (triangleIndex >= report.triangles.size()
        || report.triangles[triangleIndex].elementId != element.id)
      {
        return false;
      }
      ++triangleIndex;
    }
    else if (element.type == domain::MeshElementType::Tetrahedron4)
    {
      if (tetrahedronIndex >= report.tetrahedra.size()
        || report.tetrahedra[tetrahedronIndex].elementId != element.id)
      {
        return false;
      }
      ++tetrahedronIndex;
    }
    else
    {
      return false;
    }
  }
  return triangleIndex == report.triangles.size()
    && tetrahedronIndex == report.tetrahedra.size();
}
}

occ::handle<Poly_Triangulation> buildOccSurfaceTriangulation(
  const domain::MeshModel& mesh)
{
  return buildOccSurfaceTriangulationImpl(mesh, nullptr);
}

bool isVolumeQualityMetric(mesh_quality::MeshQualityMetric metric) noexcept
{
  using Metric = mesh_quality::MeshQualityMetric;
  return metric == Metric::TetrahedronSignedVolume
    || metric == Metric::TetrahedronAspectRatio
    || metric == Metric::TetrahedronMinimumDihedralAngle
    || metric == Metric::TetrahedronScaledJacobian;
}

OccQualitySurfaceTriangulations buildOccQualityVolumeTriangulations(
  const domain::MeshModel& mesh,
  mesh_quality::MeshQualityMetric metric,
  const mesh_quality::MeshQualityThresholdProfile& profile,
  const mesh_quality::MeshQualityReport* cachedReport)
{
  OccQualitySurfaceTriangulations result{};
  if (!isVolumeQualityMetric(metric)
    || !mesh_quality::validateThresholdProfile(profile))
  {
    return result;
  }

  mesh_quality::MeshQualityEvaluationResult evaluation;
  const mesh_quality::MeshQualityReport* report = nullptr;
  if (cachedReport != nullptr && canReuseCachedReport(mesh, *cachedReport))
  {
    report = cachedReport;
  }
  else
  {
    evaluation = mesh_quality::evaluateMeshQuality(
      mesh, domain::MeshValidationMode::CommittedMesh);
    if (!evaluation.report)
    {
      return result;
    }
    report = &*evaluation.report;
  }

  if (report->tetrahedra.empty())
  {
    return result;
  }

  std::array<std::vector<const domain::MeshElement*>, 4> bandTets;
  std::size_t tetrahedronIndex = 0;
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type != domain::MeshElementType::Tetrahedron4)
    {
      continue;
    }
    if (tetrahedronIndex >= report->tetrahedra.size())
    {
      return result;
    }
    const mesh_quality::TetrahedronQuality& quality =
      report->tetrahedra[tetrahedronIndex++];
    if (quality.elementId != element.id)
    {
      return result;
    }
    const std::optional<double> numeric = tetrahedronMetricValue(quality, metric);
    const mesh_quality::MeshQualityBand band = mesh_quality::classifyMetric(
      metric, numeric, std::nullopt, profile);
    bandTets[static_cast<std::size_t>(band)].push_back(&element);
  }

  NodeLookup nodesById;
  nodesById.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    nodesById.emplace(node.id, &node);
  }

  static constexpr std::array<std::array<std::size_t, 3>, 4> TetFaces{{
    {{0, 2, 1}},
    {{0, 1, 3}},
    {{1, 2, 3}},
    {{2, 0, 3}},
  }};

  for (std::size_t bandIndex = 0; bandIndex < bandTets.size(); ++bandIndex)
  {
    const auto& elements = bandTets[bandIndex];
    if (elements.empty())
    {
      continue;
    }
    std::vector<std::array<domain::MeshNodeId, 3>> triangles;
    if (bandIndex == static_cast<std::size_t>(mesh_quality::MeshQualityBand::Good))
    {
      std::unordered_map<SortedTriangleKey, std::size_t, SortedTriangleKeyHash> faceCounts;
      faceCounts.reserve(elements.size() * 2);
      for (const domain::MeshElement* element : elements)
      {
        for (const auto& f : TetFaces)
        {
          ++faceCounts[makeSortedKey(
            element->nodeIds[f[0]], element->nodeIds[f[1]], element->nodeIds[f[2]])];
        }
      }
      for (const domain::MeshElement* element : elements)
      {
        for (const auto& f : TetFaces)
        {
          const auto a = element->nodeIds[f[0]];
          const auto b = element->nodeIds[f[1]];
          const auto c = element->nodeIds[f[2]];
          if (faceCounts[makeSortedKey(a, b, c)] == 1)
          {
            triangles.push_back({a, b, c});
          }
        }
      }
    }
    else
    {
      triangles.reserve(elements.size() * 4);
      for (const domain::MeshElement* element : elements)
      {
        for (const auto& f : TetFaces)
        {
          triangles.push_back({
            element->nodeIds[f[0]], element->nodeIds[f[1]], element->nodeIds[f[2]]});
        }
      }
    }
    result[bandIndex] = buildTriangulationFromNodeTriplets(nodesById, triangles);
  }
  return result;
}

OccQualitySurfaceTriangulations buildOccQualitySurfaceTriangulations(
  const domain::MeshModel& mesh,
  mesh_quality::MeshQualityMetric metric,
  const mesh_quality::MeshQualityThresholdProfile& profile,
  const mesh_quality::MeshQualityReport* cachedReport)
{
  OccQualitySurfaceTriangulations result{};
  if (!mesh_quality::validateThresholdProfile(profile))
  {
    return result;
  }

  mesh_quality::MeshQualityEvaluationResult evaluation;
  const mesh_quality::MeshQualityReport* report = nullptr;
  if (cachedReport != nullptr && canReuseCachedReport(mesh, *cachedReport))
  {
    report = cachedReport;
  }
  else
  {
    evaluation = mesh_quality::evaluateMeshQuality(
      mesh, domain::MeshValidationMode::CommittedMesh);
    if (!evaluation.report)
    {
      return result;
    }
    report = &*evaluation.report;
  }

  if (report->triangles.empty())
  {
    return result;
  }

  std::array<std::vector<std::array<domain::MeshNodeId, 3>>, 4> bandTriangles;
  std::size_t triangleIndex = 0;
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (element.type != domain::MeshElementType::Triangle3)
    {
      continue;
    }
    if (triangleIndex >= report->triangles.size())
    {
      return result;
    }
    const mesh_quality::TriangleQuality& quality =
      report->triangles[triangleIndex++];
    if (quality.elementId != element.id)
    {
      return result;
    }
    const std::optional<double> numeric = triangleMetricValue(quality, metric);
    const std::optional<bool> boolean =
      metric == mesh_quality::MeshQualityMetric::TriangleNormalConsistent
        ? std::optional<bool>(quality.normalConsistent) : std::nullopt;
    const mesh_quality::MeshQualityBand band = mesh_quality::classifyMetric(
      metric, numeric, boolean, profile);
    bandTriangles[static_cast<std::size_t>(band)].push_back({
      element.nodeIds[0], element.nodeIds[1], element.nodeIds[2]});
  }

  NodeLookup nodesById;
  nodesById.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    nodesById.emplace(node.id, &node);
  }
  for (std::size_t index = 0; index < bandTriangles.size(); ++index)
  {
    result[index] = buildTriangulationFromNodeTriplets(
      nodesById, bandTriangles[index]);
  }
  return result;
}

OccElementTriangulations buildOccElementTriangulations(
  const domain::MeshModel& mesh,
  const std::vector<domain::MeshElementId>& elementIds)
{
  OccElementTriangulations triangulations;
  if (elementIds.empty()
    || !domain::validateMeshModel(
      mesh, domain::MeshValidationMode::CommittedMesh).valid())
  {
    return triangulations;
  }

  std::unordered_set<domain::MeshElementId> requested(
    elementIds.cbegin(), elementIds.cend());
  NodeLookup nodesById;
  nodesById.reserve(mesh.nodes.size());
  for (const domain::MeshNode& node : mesh.nodes)
  {
    nodesById.emplace(node.id, &node);
  }
  triangulations.reserve(requested.size());
  for (const domain::MeshElement& element : mesh.elements)
  {
    if (requested.find(element.id) == requested.end())
    {
      continue;
    }
    occ::handle<Poly_Triangulation> triangulation =
      buildElementTriangulation(element, nodesById);
    if (!triangulation.IsNull())
    {
      triangulations.emplace(element.id, std::move(triangulation));
    }
  }
  return triangulations;
}

occ::handle<Poly_Triangulation> buildOccIssueTriangulation(
  const OccElementTriangulations& elementTriangulations)
{
  const std::uint64_t maximumCount =
    static_cast<std::uint64_t>(std::numeric_limits<int>::max());
  std::uint64_t nodeCount = 0;
  std::uint64_t triangleCount = 0;
  for (const auto& entry : elementTriangulations)
  {
    const occ::handle<Poly_Triangulation>& triangulation = entry.second;
    if (triangulation.IsNull())
    {
      continue;
    }
    const std::uint64_t elementNodeCount =
      static_cast<std::uint64_t>(triangulation->NbNodes());
    const std::uint64_t elementTriangleCount =
      static_cast<std::uint64_t>(triangulation->NbTriangles());
    if (elementNodeCount > maximumCount - nodeCount
      || elementTriangleCount > maximumCount - triangleCount)
    {
      return {};
    }
    nodeCount += elementNodeCount;
    triangleCount += elementTriangleCount;
  }
  if (nodeCount == 0 || triangleCount == 0)
  {
    return {};
  }

  occ::handle<Poly_Triangulation> combined = new Poly_Triangulation(
    static_cast<int>(nodeCount), static_cast<int>(triangleCount), false, false);
  int nodeOffset = 0;
  int nextTriangle = 1;
  for (const auto& entry : elementTriangulations)
  {
    const occ::handle<Poly_Triangulation>& triangulation = entry.second;
    if (triangulation.IsNull())
    {
      continue;
    }
    for (int nodeIndex = 1; nodeIndex <= triangulation->NbNodes(); ++nodeIndex)
    {
      combined->SetNode(nodeOffset + nodeIndex, triangulation->Node(nodeIndex));
    }
    for (int triangleIndex = 1;
         triangleIndex <= triangulation->NbTriangles(); ++triangleIndex)
    {
      int node1 = 0;
      int node2 = 0;
      int node3 = 0;
      triangulation->Triangle(triangleIndex).Get(node1, node2, node3);
      combined->SetTriangle(nextTriangle++, Poly_Triangle(
        nodeOffset + node1, nodeOffset + node2, nodeOffset + node3));
    }
    nodeOffset += triangulation->NbNodes();
  }
  combined->ComputeNormals();
  combined->UpdateCachedMinMax();
  return combined;
}

occ::handle<Poly_Triangulation> buildOccElementTriangulation(
  const domain::MeshModel& mesh,
  domain::MeshElementId elementId)
{
  OccElementTriangulations triangulations =
    buildOccElementTriangulations(mesh, {elementId});
  const auto found = triangulations.find(elementId);
  return found == triangulations.end()
    ? occ::handle<Poly_Triangulation>{}
    : found->second;
}

void configureOccSurfacePresentation(
  const occ::handle<AIS_Triangulation>& presentation)
{
  if (presentation.IsNull())
  {
    return;
  }

  const Quantity_Color surfaceColor(
    0.10, 0.55, 0.70, Quantity_TOC_sRGB);
  presentation->Attributes()->SetupOwnShadingAspect();
  presentation->SetColor(surfaceColor);
  presentation->Attributes()->ShadingAspect()->SetColor(surfaceColor);
  const occ::handle<Graphic3d_AspectFillArea3d>& surfaceAspect =
    presentation->Attributes()->ShadingAspect()->Aspect();
  surfaceAspect->SetEdgeOn();
  surfaceAspect->SetEdgeColor(
    Quantity_Color(0.03, 0.12, 0.16, Quantity_TOC_sRGB));
  surfaceAspect->SetEdgeWidth(1.0);
}

void configureOccElementHighlight(
  const occ::handle<AIS_Triangulation>& presentation)
{
  if (presentation.IsNull())
  {
    return;
  }
  const Quantity_Color highlightColor(
    0.92, 0.24, 0.12, Quantity_TOC_sRGB);
  presentation->Attributes()->SetupOwnShadingAspect();
  presentation->SetZLayer(Graphic3d_ZLayerId_Topmost);
  presentation->SetColor(highlightColor);
  presentation->Attributes()->ShadingAspect()->SetColor(highlightColor);
  const occ::handle<Graphic3d_AspectFillArea3d>& aspect =
    presentation->Attributes()->ShadingAspect()->Aspect();
  aspect->SetEdgeOn();
  aspect->SetEdgeColor(Quantity_Color(0.35, 0.03, 0.01, Quantity_TOC_sRGB));
  aspect->SetEdgeWidth(2.0);
}
}
