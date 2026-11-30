#include "mesh_optimizer/NativeTetrahedralOptimizer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cceda::mesh_optimizer
{
namespace
{
constexpr double Pi = 3.141592653589793238462643383279502884;
constexpr double RadiansToDegrees = 180.0 / Pi;
constexpr double EquilateralDihedralDeg = 70.528779365509308;
constexpr double MinimumPositiveVolume = 1e-18;
constexpr double VolumeConservationRelativeTol = 1e-8;
constexpr double DihedralIssueThresholdDeg = 5.0;
constexpr double AspectIssueThreshold = 10.0;

struct Vec3
{
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

Vec3 operator+(const Vec3& a, const Vec3& b) noexcept
{
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 operator-(const Vec3& a, const Vec3& b) noexcept
{
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 operator-(const Vec3& v) noexcept
{
  return {-v.x, -v.y, -v.z};
}

Vec3 operator*(const Vec3& v, double s) noexcept
{
  return {v.x * s, v.y * s, v.z * s};
}

double dot(const Vec3& a, const Vec3& b) noexcept
{
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(const Vec3& a, const Vec3& b) noexcept
{
  return {
    a.y * b.z - a.z * b.y,
    a.z * b.x - a.x * b.z,
    a.x * b.y - a.y * b.x,
  };
}

double length(const Vec3& v) noexcept
{
  return std::sqrt(dot(v, v));
}

double signedDeterminant(
  const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3) noexcept
{
  return dot(p1 - p0, cross(p2 - p0, p3 - p0));
}

struct TetMetrics
{
  bool valid = false;
  double signedVolume = 0.0;
  double scaledJacobian = -1.0;
  double minDihedralDeg = 0.0;
  double aspectRatio = std::numeric_limits<double>::infinity();
  double score = -1e9;
};

TetMetrics evaluateTet(
  const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& p3) noexcept
{
  TetMetrics m;
  const std::array<Vec3, 4> pts{p0, p1, p2, p3};
  const double det = signedDeterminant(p0, p1, p2, p3);
  const double vol = det / 6.0;
  m.signedVolume = vol;
  if (!std::isfinite(det) || !std::isfinite(vol) || !(vol > MinimumPositiveVolume))
  {
    return m;
  }

  // Scaled Jacobian (exact match with cceda::mesh_quality::evaluateMeshQuality)
  constexpr std::array<std::array<std::size_t, 3>, 4> cornerOrder{{
    {{1, 2, 3}},
    {{0, 3, 2}},
    {{0, 1, 3}},
    {{0, 2, 1}},
  }};
  double minJac = 1.0;
  const double sqrt2 = std::sqrt(2.0);
  for (std::size_t corner = 0; corner < 4; ++corner)
  {
    const auto& ord = cornerOrder[corner];
    const Vec3 e1 = pts[ord[0]] - pts[corner];
    const Vec3 e2 = pts[ord[1]] - pts[corner];
    const Vec3 e3 = pts[ord[2]] - pts[corner];
    const double denom = length(e1) * length(e2) * length(e3);
    if (!(denom > 0.0) || !std::isfinite(denom))
    {
      return m;
    }
    const double jac = sqrt2 * dot(e1, cross(e2, e3)) / denom;
    if (!std::isfinite(jac))
    {
      return m;
    }
    minJac = (std::min)(minJac, std::clamp(jac, -1.0, 1.0));
  }
  if (!(minJac > 0.0))
  {
    return m;
  }

  // Minimum dihedral angle and face areas
  constexpr std::array<std::array<std::size_t, 4>, 4> faces{{
    {{0, 1, 2, 3}},
    {{0, 3, 1, 2}},
    {{0, 2, 3, 1}},
    {{1, 3, 2, 0}},
  }};
  std::array<Vec3, 4> normals;
  std::array<double, 4> normalLens{};
  double totalFaceArea = 0.0;
  for (std::size_t i = 0; i < 4; ++i)
  {
    const auto& f = faces[i];
    Vec3 n = cross(pts[f[1]] - pts[f[0]], pts[f[2]] - pts[f[0]]);
    if (dot(n, pts[f[3]] - pts[f[0]]) > 0.0)
    {
      n = -n;
    }
    const double len = length(n);
    if (!(len > 0.0) || !std::isfinite(len))
    {
      return m;
    }
    normals[i] = n;
    normalLens[i] = len;
    totalFaceArea += 0.5 * len;
  }

  double minDihedral = 180.0;
  for (std::size_t i = 0; i < 4; ++i)
  {
    for (std::size_t j = i + 1; j < 4; ++j)
    {
      const double cosVal = dot(normals[i], normals[j]) / (normalLens[i] * normalLens[j]);
      if (!std::isfinite(cosVal))
      {
        return m;
      }
      const double angle = (Pi - std::acos(std::clamp(cosVal, -1.0, 1.0))) * RadiansToDegrees;
      minDihedral = (std::min)(minDihedral, angle);
    }
  }

  double longestEdge = 0.0;
  for (std::size_t i = 0; i < 4; ++i)
  {
    for (std::size_t j = i + 1; j < 4; ++j)
    {
      longestEdge = (std::max)(longestEdge, length(pts[j] - pts[i]));
    }
  }
  const double inradius = 3.0 * vol / totalFaceArea;
  const double aspect = longestEdge / (2.0 * std::sqrt(6.0) * inradius);
  if (!std::isfinite(aspect) || !(aspect > 0.0) || !std::isfinite(minDihedral))
  {
    return m;
  }

  m.valid = true;
  m.scaledJacobian = minJac;
  m.minDihedralDeg = minDihedral;
  m.aspectRatio = aspect;
  m.score = 0.55 * minJac
    + 0.35 * (minDihedral / EquilateralDihedralDeg)
    + 0.10 * (1.0 / (std::max)(1.0, aspect));
  return m;
}

struct ClusterQuality
{
  bool allValid = true;
  double minScore = std::numeric_limits<double>::infinity();
  double meanScore = 0.0;
  double minScaledJacobian = std::numeric_limits<double>::infinity();
  double minDihedralDeg = std::numeric_limits<double>::infinity();
  double maxAspectRatio = 0.0;
};

ClusterQuality summarizeCluster(const std::vector<TetMetrics>& metrics) noexcept
{
  ClusterQuality q;
  if (metrics.empty())
  {
    q.allValid = false;
    return q;
  }
  double scoreSum = 0.0;
  for (const auto& m : metrics)
  {
    if (!m.valid)
    {
      q.allValid = false;
      return q;
    }
    q.minScore = (std::min)(q.minScore, m.score);
    scoreSum += m.score;
    q.minScaledJacobian = (std::min)(q.minScaledJacobian, m.scaledJacobian);
    q.minDihedralDeg = (std::min)(q.minDihedralDeg, m.minDihedralDeg);
    q.maxAspectRatio = (std::max)(q.maxAspectRatio, m.aspectRatio);
  }
  q.meanScore = scoreSum / static_cast<double>(metrics.size());
  return q;
}

bool isClusterImprovement(
  const ClusterQuality& before,
  const ClusterQuality& after,
  double tol) noexcept
{
  if (!after.allValid)
  {
    return false;
  }
  if (!before.allValid)
  {
    return true;
  }
  // Never cross into MeshOptimizationSettings issue thresholds.
  if (before.minDihedralDeg >= DihedralIssueThresholdDeg
    && after.minDihedralDeg < DihedralIssueThresholdDeg)
  {
    return false;
  }
  if (before.maxAspectRatio <= AspectIssueThreshold
    && after.maxAspectRatio > AspectIssueThreshold)
  {
    return false;
  }
  // Guard individual worst metrics against regression.
  if (after.minScaledJacobian + 1e-6 < before.minScaledJacobian)
  {
    return false;
  }
  if (after.minDihedralDeg + 1e-4 < before.minDihedralDeg)
  {
    return false;
  }
  if (after.maxAspectRatio > before.maxAspectRatio * 1.02 + 1e-5
    && after.maxAspectRatio > 2.0)
  {
    return false;
  }
  if (after.minScore > before.minScore + tol)
  {
    return true;
  }
  if (after.minScore >= before.minScore - 1e-7
    && after.meanScore > before.meanScore + tol)
  {
    return true;
  }
  return false;
}

struct EdgeKey
{
  std::uint32_t a = 0;
  std::uint32_t b = 0;

  bool operator==(const EdgeKey& other) const noexcept
  {
    return a == other.a && b == other.b;
  }
};

struct EdgeKeyHash
{
  std::size_t operator()(const EdgeKey& k) const noexcept
  {
    const std::uint64_t packed =
      (static_cast<std::uint64_t>(k.a) << 32U) | static_cast<std::uint64_t>(k.b);
    return std::hash<std::uint64_t>{}(packed);
  }
};

EdgeKey makeEdgeKey(std::uint32_t u, std::uint32_t v) noexcept
{
  return u < v ? EdgeKey{u, v} : EdgeKey{v, u};
}

struct FaceKey
{
  std::uint32_t a = 0;
  std::uint32_t b = 0;
  std::uint32_t c = 0;

  bool operator==(const FaceKey& other) const noexcept
  {
    return a == other.a && b == other.b && c == other.c;
  }
};

struct FaceKeyHash
{
  std::size_t operator()(const FaceKey& k) const noexcept
  {
    std::size_t h = std::hash<std::uint32_t>{}(k.a);
    h ^= std::hash<std::uint32_t>{}(k.b) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
    h ^= std::hash<std::uint32_t>{}(k.c) + 0x9e3779b9U + (h << 6U) + (h >> 2U);
    return h;
  }
};

FaceKey makeFaceKey(std::uint32_t u, std::uint32_t v, std::uint32_t w) noexcept
{
  if (u > v) { std::swap(u, v); }
  if (v > w) { std::swap(v, w); }
  if (u > v) { std::swap(u, v); }
  return {u, v, w};
}

struct TetRecord
{
  std::array<std::uint32_t, 4> v{};
  domain::MeshElementId originalId = 0;
  domain::MeshRegionId regionId = 0;
  domain::MeshGeometryIdIndex geometryIdIndex = domain::NoMeshGeometryId;
  bool alive = true;
};

constexpr std::array<std::array<std::size_t, 3>, 4> TetFaceSlots{{
  {{0, 1, 2}},
  {{0, 1, 3}},
  {{0, 2, 3}},
  {{1, 2, 3}},
}};

constexpr std::array<std::array<std::size_t, 2>, 6> TetEdgeSlots{{
  {{0, 1}},
  {{0, 2}},
  {{0, 3}},
  {{1, 2}},
  {{1, 3}},
  {{2, 3}},
}};

class TetMeshTopology
{
public:
  std::vector<Vec3> positions;
  std::vector<domain::MeshNodeId> nodeIds;
  std::vector<bool> pinned;
  std::vector<TetRecord> tets;
  std::unordered_set<FaceKey, FaceKeyHash> boundaryFaces;
  std::unordered_map<FaceKey, std::vector<std::uint32_t>, FaceKeyHash> faceToTets;
  std::unordered_map<EdgeKey, std::vector<std::uint32_t>, EdgeKeyHash> edgeToTets;
  std::vector<std::vector<std::uint32_t>> nodeToTets;

  void addTetTopology(std::uint32_t tetIdx)
  {
    const auto& tet = tets[tetIdx];
    for (std::size_t i = 0; i < 4; ++i)
    {
      nodeToTets[tet.v[i]].push_back(tetIdx);
    }
    for (const auto& f : TetFaceSlots)
    {
      faceToTets[makeFaceKey(tet.v[f[0]], tet.v[f[1]], tet.v[f[2]])].push_back(tetIdx);
    }
    for (const auto& e : TetEdgeSlots)
    {
      edgeToTets[makeEdgeKey(tet.v[e[0]], tet.v[e[1]])].push_back(tetIdx);
    }
  }

  void removeTetTopology(std::uint32_t tetIdx)
  {
    const auto& tet = tets[tetIdx];
    const auto eraseOne = [](std::vector<std::uint32_t>& vec, std::uint32_t target) {
      for (std::size_t i = 0; i < vec.size(); ++i)
      {
        if (vec[i] == target)
        {
          vec[i] = vec.back();
          vec.pop_back();
          return;
        }
      }
    };
    for (std::size_t i = 0; i < 4; ++i)
    {
      eraseOne(nodeToTets[tet.v[i]], tetIdx);
    }
    for (const auto& f : TetFaceSlots)
    {
      const FaceKey key = makeFaceKey(tet.v[f[0]], tet.v[f[1]], tet.v[f[2]]);
      auto it = faceToTets.find(key);
      if (it != faceToTets.end())
      {
        eraseOne(it->second, tetIdx);
        if (it->second.empty())
        {
          faceToTets.erase(it);
        }
      }
    }
    for (const auto& e : TetEdgeSlots)
    {
      const EdgeKey key = makeEdgeKey(tet.v[e[0]], tet.v[e[1]]);
      auto it = edgeToTets.find(key);
      if (it != edgeToTets.end())
      {
        eraseOne(it->second, tetIdx);
        if (it->second.empty())
        {
          edgeToTets.erase(it);
        }
      }
    }
  }

  TetMetrics evalTet(std::uint32_t tetIdx) const noexcept
  {
    const auto& t = tets[tetIdx];
    return evaluateTet(
      positions[t.v[0]], positions[t.v[1]], positions[t.v[2]], positions[t.v[3]]);
  }

  bool hasEdge(std::uint32_t u, std::uint32_t v) const noexcept
  {
    const auto it = edgeToTets.find(makeEdgeKey(u, v));
    return it != edgeToTets.end() && !it->second.empty();
  }

  bool hasFace(std::uint32_t a, std::uint32_t b, std::uint32_t c) const noexcept
  {
    const FaceKey key = makeFaceKey(a, b, c);
    if (boundaryFaces.count(key) > 0)
    {
      return true;
    }
    const auto it = faceToTets.find(key);
    return it != faceToTets.end() && !it->second.empty();
  }
};

bool tryFlip23OnFace(
  TetMeshTopology& topo,
  const FaceKey& faceKey,
  double minImprovementTol)
{
  if (topo.boundaryFaces.count(faceKey) > 0)
  {
    return false;
  }
  const auto it = topo.faceToTets.find(faceKey);
  if (it == topo.faceToTets.end() || it->second.size() != 2)
  {
    return false;
  }
  const std::uint32_t t1Idx = it->second[0];
  const std::uint32_t t2Idx = it->second[1];
  if (t1Idx == t2Idx || !topo.tets[t1Idx].alive || !topo.tets[t2Idx].alive)
  {
    return false;
  }
  const TetRecord& t1 = topo.tets[t1Idx];
  const TetRecord& t2 = topo.tets[t2Idx];
  if (t1.regionId != t2.regionId || t1.geometryIdIndex != t2.geometryIdIndex)
  {
    return false;
  }

  const auto findOpposite = [&](const TetRecord& t) -> std::uint32_t {
    for (const std::uint32_t idx : t.v)
    {
      if (idx != faceKey.a && idx != faceKey.b && idx != faceKey.c)
      {
        return idx;
      }
    }
    return (std::numeric_limits<std::uint32_t>::max)();
  };
  const std::uint32_t d = findOpposite(t1);
  const std::uint32_t e = findOpposite(t2);
  if (d == (std::numeric_limits<std::uint32_t>::max)()
    || e == (std::numeric_limits<std::uint32_t>::max)()
    || d == e)
  {
    return false;
  }
  if (topo.hasEdge(d, e))
  {
    return false;
  }

  const TetMetrics old1 = topo.evalTet(t1Idx);
  const TetMetrics old2 = topo.evalTet(t2Idx);
  if (!old1.valid || !old2.valid)
  {
    return false;
  }
  const double oldVolume = old1.signedVolume + old2.signedVolume;

  // Orient face (a, b, c) so that signedDeterminant(a, b, c, d) > 0.
  std::uint32_t a = faceKey.a;
  std::uint32_t b = faceKey.b;
  std::uint32_t c = faceKey.c;
  const double detD = signedDeterminant(
    topo.positions[a], topo.positions[b], topo.positions[c], topo.positions[d]);
  if (detD < 0.0)
  {
    std::swap(b, c);
  }
  else if (!(detD > 0.0))
  {
    return false;
  }
  const double detE = signedDeterminant(
    topo.positions[a], topo.positions[b], topo.positions[c], topo.positions[e]);
  if (!(detE < 0.0))
  {
    return false;
  }

  const std::array<std::array<std::uint32_t, 4>, 3> candidates{{
    {{a, b, e, d}},
    {{b, c, e, d}},
    {{c, a, e, d}},
  }};
  std::vector<TetMetrics> newMetrics;
  newMetrics.reserve(3);
  double newVolume = 0.0;
  for (const auto& cand : candidates)
  {
    const TetMetrics m = evaluateTet(
      topo.positions[cand[0]], topo.positions[cand[1]],
      topo.positions[cand[2]], topo.positions[cand[3]]);
    if (!m.valid)
    {
      return false;
    }
    newVolume += m.signedVolume;
    newMetrics.push_back(m);
  }
  if (std::abs(newVolume - oldVolume) > VolumeConservationRelativeTol * oldVolume)
  {
    return false;
  }

  const ClusterQuality beforeQ = summarizeCluster({old1, old2});
  const ClusterQuality afterQ = summarizeCluster(newMetrics);
  if (!isClusterImprovement(beforeQ, afterQ, minImprovementTol))
  {
    return false;
  }

  const domain::MeshRegionId regionId = t1.regionId;
  const domain::MeshGeometryIdIndex geomIdx = t1.geometryIdIndex;
  topo.removeTetTopology(t1Idx);
  topo.removeTetTopology(t2Idx);
  topo.tets[t1Idx].alive = false;
  topo.tets[t2Idx].alive = false;

  for (const auto& cand : candidates)
  {
    const auto newIdx = static_cast<std::uint32_t>(topo.tets.size());
    topo.tets.push_back({cand, 0, regionId, geomIdx, true});
    topo.addTetTopology(newIdx);
  }
  return true;
}

bool tryFlip32OnEdge(
  TetMeshTopology& topo,
  const EdgeKey& edgeKey,
  double minImprovementTol)
{
  const auto it = topo.edgeToTets.find(edgeKey);
  if (it == topo.edgeToTets.end() || it->second.size() != 3)
  {
    return false;
  }
  const std::array<std::uint32_t, 3> tetIndices{
    it->second[0], it->second[1], it->second[2]};
  if (tetIndices[0] == tetIndices[1] || tetIndices[1] == tetIndices[2]
    || tetIndices[0] == tetIndices[2])
  {
    return false;
  }

  const domain::MeshRegionId regionId = topo.tets[tetIndices[0]].regionId;
  const domain::MeshGeometryIdIndex geomIdx = topo.tets[tetIndices[0]].geometryIdIndex;
  std::array<std::pair<std::uint32_t, std::uint32_t>, 3> oppEdges;
  std::vector<TetMetrics> oldMetrics;
  oldMetrics.reserve(3);
  double oldVolume = 0.0;

  for (std::size_t k = 0; k < 3; ++k)
  {
    const TetRecord& t = topo.tets[tetIndices[k]];
    if (!t.alive || t.regionId != regionId || t.geometryIdIndex != geomIdx)
    {
      return false;
    }
    std::array<std::uint32_t, 2> other{};
    std::size_t found = 0;
    for (const std::uint32_t idx : t.v)
    {
      if (idx != edgeKey.a && idx != edgeKey.b)
      {
        if (found >= 2) { return false; }
        other[found++] = idx;
      }
    }
    if (found != 2 || other[0] == other[1])
    {
      return false;
    }
    oppEdges[k] = {other[0], other[1]};
    const TetMetrics m = topo.evalTet(tetIndices[k]);
    if (!m.valid)
    {
      return false;
    }
    oldVolume += m.signedVolume;
    oldMetrics.push_back(m);
  }

  // Verify the 3 opposite edges form one closed triangle (a, b, c) of 3 unique vertices.
  std::array<std::uint32_t, 6> ringVerts{
    oppEdges[0].first, oppEdges[0].second,
    oppEdges[1].first, oppEdges[1].second,
    oppEdges[2].first, oppEdges[2].second,
  };
  std::sort(ringVerts.begin(), ringVerts.end());
  if (ringVerts[0] != ringVerts[1]
    || ringVerts[2] != ringVerts[3]
    || ringVerts[4] != ringVerts[5]
    || ringVerts[0] == ringVerts[2]
    || ringVerts[2] == ringVerts[4])
  {
    return false;
  }
  std::uint32_t a = ringVerts[0];
  std::uint32_t b = ringVerts[2];
  std::uint32_t c = ringVerts[4];
  const std::uint32_t d = edgeKey.a;
  const std::uint32_t e = edgeKey.b;

  // Interior faces around edge (d, e) must not be boundary/interface faces.
  if (topo.boundaryFaces.count(makeFaceKey(d, e, a)) > 0
    || topo.boundaryFaces.count(makeFaceKey(d, e, b)) > 0
    || topo.boundaryFaces.count(makeFaceKey(d, e, c)) > 0)
  {
    return false;
  }
  // Target face (a, b, c) must not already exist.
  if (topo.hasFace(a, b, c))
  {
    return false;
  }

  const double detD = signedDeterminant(
    topo.positions[a], topo.positions[b], topo.positions[c], topo.positions[d]);
  if (detD < 0.0)
  {
    std::swap(b, c);
  }
  else if (!(detD > 0.0))
  {
    return false;
  }

  const std::array<std::array<std::uint32_t, 4>, 2> candidates{{
    {{a, b, c, d}},
    {{b, a, c, e}},
  }};
  std::vector<TetMetrics> newMetrics;
  newMetrics.reserve(2);
  double newVolume = 0.0;
  for (const auto& cand : candidates)
  {
    const TetMetrics m = evaluateTet(
      topo.positions[cand[0]], topo.positions[cand[1]],
      topo.positions[cand[2]], topo.positions[cand[3]]);
    if (!m.valid)
    {
      return false;
    }
    newVolume += m.signedVolume;
    newMetrics.push_back(m);
  }
  if (std::abs(newVolume - oldVolume) > VolumeConservationRelativeTol * oldVolume)
  {
    return false;
  }

  const ClusterQuality beforeQ = summarizeCluster(oldMetrics);
  const ClusterQuality afterQ = summarizeCluster(newMetrics);
  if (!isClusterImprovement(beforeQ, afterQ, minImprovementTol))
  {
    return false;
  }

  for (const std::uint32_t idx : tetIndices)
  {
    topo.removeTetTopology(idx);
    topo.tets[idx].alive = false;
  }
  for (const auto& cand : candidates)
  {
    const auto newIdx = static_cast<std::uint32_t>(topo.tets.size());
    topo.tets.push_back({cand, 0, regionId, geomIdx, true});
    topo.addTetTopology(newIdx);
  }
  return true;
}

bool smoothInteriorVertex(
  TetMeshTopology& topo,
  std::uint32_t nodeIdx,
  double minImprovementTol)
{
  const auto& incident = topo.nodeToTets[nodeIdx];
  if (incident.empty())
  {
    return false;
  }

  std::vector<TetMetrics> metricsBuf;
  metricsBuf.reserve(incident.size());
  const auto evalAt = [&](const Vec3& candidatePos,
                          std::size_t* worstTetSlotOut = nullptr) -> ClusterQuality {
    metricsBuf.clear();
    double worstScore = std::numeric_limits<double>::infinity();
    std::size_t worstSlot = 0;
    for (std::size_t i = 0; i < incident.size(); ++i)
    {
      const TetRecord& t = topo.tets[incident[i]];
      std::array<Vec3, 4> pts{
        t.v[0] == nodeIdx ? candidatePos : topo.positions[t.v[0]],
        t.v[1] == nodeIdx ? candidatePos : topo.positions[t.v[1]],
        t.v[2] == nodeIdx ? candidatePos : topo.positions[t.v[2]],
        t.v[3] == nodeIdx ? candidatePos : topo.positions[t.v[3]],
      };
      const TetMetrics m = evaluateTet(pts[0], pts[1], pts[2], pts[3]);
      if (m.score < worstScore)
      {
        worstScore = m.score;
        worstSlot = i;
      }
      metricsBuf.push_back(m);
    }
    if (worstTetSlotOut != nullptr)
    {
      *worstTetSlotOut = worstSlot;
    }
    return summarizeCluster(metricsBuf);
  };

  Vec3 bestPos = topo.positions[nodeIdx];
  std::size_t worstSlot = 0;
  ClusterQuality bestQ = evalAt(bestPos, &worstSlot);
  if (!bestQ.allValid)
  {
    return false;
  }
  const ClusterQuality initialQ = bestQ;
  bool moved = false;

  // Step 1: Smart Laplacian (neighbor centroid with damped line search).
  std::vector<std::uint32_t> neighbors;
  neighbors.reserve(incident.size() * 3);
  for (const std::uint32_t tetIdx : incident)
  {
    const TetRecord& t = topo.tets[tetIdx];
    for (const std::uint32_t v : t.v)
    {
      if (v != nodeIdx)
      {
        neighbors.push_back(v);
      }
    }
  }
  std::sort(neighbors.begin(), neighbors.end());
  neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
  if (!neighbors.empty())
  {
    Vec3 centroid{0.0, 0.0, 0.0};
    double edgeLenSum = 0.0;
    for (const std::uint32_t nb : neighbors)
    {
      centroid = centroid + topo.positions[nb];
      edgeLenSum += length(topo.positions[nb] - bestPos);
    }
    const double invN = 1.0 / static_cast<double>(neighbors.size());
    centroid = centroid * invN;
    const double meanEdge = edgeLenSum * invN;

    for (const double alpha : {1.0, 0.5, 0.25})
    {
      const Vec3 cand = bestPos + (centroid - bestPos) * alpha;
      std::size_t candWorst = 0;
      const ClusterQuality candQ = evalAt(cand, &candWorst);
      if (isClusterImprovement(bestQ, candQ, minImprovementTol * 0.5))
      {
        bestPos = cand;
        bestQ = candQ;
        worstSlot = candWorst;
        moved = true;
      }
    }

    // Step 2: Non-smooth max-min directional search targeting the worst incident tet.
    if (std::isfinite(meanEdge) && meanEdge > 0.0)
    {
      constexpr std::array<Vec3, 6> AxisDirs{{
        {1.0, 0.0, 0.0},
        {-1.0, 0.0, 0.0},
        {0.0, 1.0, 0.0},
        {0.0, -1.0, 0.0},
        {0.0, 0.0, 1.0},
        {0.0, 0.0, -1.0},
      }};
      for (const double scale : {0.18, 0.07, 0.025, 0.008})
      {
        const double step = meanEdge * scale;
        std::vector<Vec3> candidates;
        candidates.reserve(9);

        // Direction away from opposite face of worst incident tetrahedron.
        const TetRecord& worstTet = topo.tets[incident[worstSlot]];
        std::array<Vec3, 3> opp{};
        std::size_t oppCount = 0;
        for (const std::uint32_t v : worstTet.v)
        {
          if (v != nodeIdx && oppCount < 3)
          {
            opp[oppCount++] = topo.positions[v];
          }
        }
        if (oppCount == 3)
        {
          const Vec3 oppCenter = (opp[0] + opp[1] + opp[2]) * (1.0 / 3.0);
          Vec3 n = cross(opp[1] - opp[0], opp[2] - opp[0]);
          const double nLen = length(n);
          if (nLen > 0.0 && std::isfinite(nLen))
          {
            n = n * (1.0 / nLen);
            if (dot(n, bestPos - oppCenter) < 0.0)
            {
              n = -n;
            }
            candidates.push_back(bestPos + n * step);
            // Move toward the ideal equilateral apex above the opposite face.
            const double oppEdgeAvg =
              (length(opp[1] - opp[0]) + length(opp[2] - opp[1]) + length(opp[0] - opp[2])) / 3.0;
            const Vec3 idealApex = oppCenter + n * (oppEdgeAvg * std::sqrt(2.0 / 3.0));
            const Vec3 toIdeal = idealApex - bestPos;
            const double toIdealLen = length(toIdeal);
            if (toIdealLen > 1e-12 && std::isfinite(toIdealLen))
            {
              candidates.push_back(bestPos + toIdeal * (std::min)(1.0, step / toIdealLen));
            }
          }
        }

        for (const Vec3& dir : AxisDirs)
        {
          candidates.push_back(bestPos + dir * step);
        }

        Vec3 roundBestPos = bestPos;
        ClusterQuality roundBestQ = bestQ;
        std::size_t roundBestWorst = worstSlot;
        bool roundImproved = false;
        for (const Vec3& cand : candidates)
        {
          std::size_t candWorst = 0;
          const ClusterQuality candQ = evalAt(cand, &candWorst);
          if (isClusterImprovement(roundBestQ, candQ, minImprovementTol * 0.25))
          {
            roundBestPos = cand;
            roundBestQ = candQ;
            roundBestWorst = candWorst;
            roundImproved = true;
          }
        }
        if (roundImproved)
        {
          bestPos = roundBestPos;
          bestQ = roundBestQ;
          worstSlot = roundBestWorst;
          moved = true;
        }
      }
    }
  }

  if (moved && isClusterImprovement(initialQ, bestQ, minImprovementTol * 0.5))
  {
    topo.positions[nodeIdx] = bestPos;
    return true;
  }
  return false;
}
} // namespace

NativeOptimizationResult optimizeTetrahedralMesh(
  const domain::MeshModel& input,
  const NativeOptimizationOptions& options,
  const CancellationCallback& isCancelled)
{
  NativeOptimizationResult result;
  const domain::MeshValidationMode inputMode = input.meshRevision > 0
    ? domain::MeshValidationMode::CommittedMesh
    : domain::MeshValidationMode::WorkerArtifact;
  const domain::MeshValidationReport validation =
    domain::validateMeshModel(input, inputMode);
  if (!validation.valid())
  {
    result.errorDetail = "Input mesh failed structural validation before native optimization";
    return result;
  }
  if (options.passCount == 0 || options.passCount > 64
    || !std::isfinite(options.minImprovementTolerance)
    || options.minImprovementTolerance < 0.0)
  {
    result.errorDetail = "Invalid native optimization options";
    return result;
  }

  TetMeshTopology topo;
  const std::size_t nodeCount = input.nodes.size();
  topo.positions.reserve(nodeCount);
  topo.nodeIds.reserve(nodeCount);
  topo.pinned.assign(nodeCount, false);
  topo.nodeToTets.resize(nodeCount);

  std::unordered_map<domain::MeshNodeId, std::uint32_t> nodeIdToIdx;
  nodeIdToIdx.reserve(nodeCount);
  for (std::size_t i = 0; i < nodeCount; ++i)
  {
    const auto& n = input.nodes[i];
    nodeIdToIdx.emplace(n.id, static_cast<std::uint32_t>(i));
    topo.positions.push_back({n.x, n.y, n.z});
    topo.nodeIds.push_back(n.id);
  }

  std::vector<domain::MeshElement> preservedTriangles;
  domain::MeshElementId maxElementId = 0;
  for (const auto& elem : input.elements)
  {
    maxElementId = (std::max)(maxElementId, elem.id);
    if (elem.type == domain::MeshElementType::Triangle3)
    {
      preservedTriangles.push_back(elem);
      const std::uint32_t i0 = nodeIdToIdx.at(elem.nodeIds[0]);
      const std::uint32_t i1 = nodeIdToIdx.at(elem.nodeIds[1]);
      const std::uint32_t i2 = nodeIdToIdx.at(elem.nodeIds[2]);
      topo.boundaryFaces.insert(makeFaceKey(i0, i1, i2));
      topo.pinned[i0] = true;
      topo.pinned[i1] = true;
      topo.pinned[i2] = true;
    }
    else if (elem.type == domain::MeshElementType::Tetrahedron4)
    {
      TetRecord rec;
      rec.v = {
        nodeIdToIdx.at(elem.nodeIds[0]),
        nodeIdToIdx.at(elem.nodeIds[1]),
        nodeIdToIdx.at(elem.nodeIds[2]),
        nodeIdToIdx.at(elem.nodeIds[3]),
      };
      rec.originalId = elem.id;
      rec.regionId = elem.regionId;
      rec.geometryIdIndex = elem.geometryIdIndex;
      rec.alive = true;
      const auto tetIdx = static_cast<std::uint32_t>(topo.tets.size());
      topo.tets.push_back(rec);
      topo.addTetTopology(tetIdx);
    }
  }

  // Also pin any tetrahedron face that is exterior, multi-region interface, or non-manifold.
  for (const auto& [faceKey, tetList] : topo.faceToTets)
  {
    bool isBoundary = tetList.size() != 2;
    if (!isBoundary)
    {
      const TetRecord& a = topo.tets[tetList[0]];
      const TetRecord& b = topo.tets[tetList[1]];
      if (a.regionId != b.regionId || a.geometryIdIndex != b.geometryIdIndex)
      {
        isBoundary = true;
      }
    }
    if (isBoundary)
    {
      topo.boundaryFaces.insert(faceKey);
      topo.pinned[faceKey.a] = true;
      topo.pinned[faceKey.b] = true;
      topo.pinned[faceKey.c] = true;
    }
  }

  const auto checkCancelled = [&]() -> bool {
    return isCancelled && isCancelled();
  };

  for (std::uint32_t pass = 0; pass < options.passCount; ++pass)
  {
    if (checkCancelled())
    {
      result.stats.cancelled = true;
      result.errorDetail = "Native mesh optimization cancelled";
      return result;
    }

    std::uint64_t passChanges = 0;

    // Phase A: 2-3 and 3-2 Bistellar Flips (deterministic key order).
    if (options.enableTopologicalFlips)
    {
      std::vector<FaceKey> candidateFaces;
      candidateFaces.reserve(topo.faceToTets.size());
      for (const auto& [key, tetList] : topo.faceToTets)
      {
        if (tetList.size() == 2 && topo.boundaryFaces.count(key) == 0)
        {
          candidateFaces.push_back(key);
        }
      }
      std::sort(candidateFaces.begin(), candidateFaces.end(),
        [](const FaceKey& l, const FaceKey& r) {
          return std::tie(l.a, l.b, l.c) < std::tie(r.a, r.b, r.c);
        });
      for (std::size_t i = 0; i < candidateFaces.size(); ++i)
      {
        if ((i & 255U) == 0 && checkCancelled())
        {
          result.stats.cancelled = true;
          result.errorDetail = "Native mesh optimization cancelled";
          return result;
        }
        if (tryFlip23OnFace(topo, candidateFaces[i], options.minImprovementTolerance))
        {
          ++result.stats.flips23Applied;
          ++passChanges;
        }
      }

      std::vector<EdgeKey> candidateEdges;
      candidateEdges.reserve(topo.edgeToTets.size());
      for (const auto& [key, tetList] : topo.edgeToTets)
      {
        if (tetList.size() == 3)
        {
          candidateEdges.push_back(key);
        }
      }
      std::sort(candidateEdges.begin(), candidateEdges.end(),
        [](const EdgeKey& l, const EdgeKey& r) {
          return std::tie(l.a, l.b) < std::tie(r.a, r.b);
        });
      for (std::size_t i = 0; i < candidateEdges.size(); ++i)
      {
        if ((i & 255U) == 0 && checkCancelled())
        {
          result.stats.cancelled = true;
          result.errorDetail = "Native mesh optimization cancelled";
          return result;
        }
        if (tryFlip32OnEdge(topo, candidateEdges[i], options.minImprovementTolerance))
        {
          ++result.stats.flips32Applied;
          ++passChanges;
        }
      }
    }

    // Phase B: Quality-driven interior vertex smoothing.
    if (options.enableSmoothing)
    {
      for (std::uint32_t nodeIdx = 0; nodeIdx < static_cast<std::uint32_t>(nodeCount); ++nodeIdx)
      {
        if ((nodeIdx & 127U) == 0 && checkCancelled())
        {
          result.stats.cancelled = true;
          result.errorDetail = "Native mesh optimization cancelled";
          return result;
        }
        if (topo.pinned[nodeIdx] || topo.nodeToTets[nodeIdx].empty())
        {
          continue;
        }
        if (smoothInteriorVertex(topo, nodeIdx, options.minImprovementTolerance))
        {
          ++result.stats.nodesSmoothed;
          ++passChanges;
        }
      }
    }

    ++result.stats.passesExecuted;
    if (passChanges == 0)
    {
      break;
    }
  }

  // Reconstruct canonical MeshModel: Triangle3 preserved identically, live Tetrahedron4 emitted.
  domain::MeshModel out = input;
  for (std::size_t i = 0; i < nodeCount; ++i)
  {
    out.nodes[i].x = topo.positions[i].x;
    out.nodes[i].y = topo.positions[i].y;
    out.nodes[i].z = topo.positions[i].z;
  }

  std::size_t liveTets = 0;
  for (const auto& t : topo.tets)
  {
    if (t.alive) { ++liveTets; }
  }
  out.elements.clear();
  out.elements.reserve(preservedTriangles.size() + liveTets);
  for (const auto& tri : preservedTriangles)
  {
    out.elements.push_back(tri);
  }
  domain::MeshElementId nextElementId = maxElementId + 1;
  for (const auto& t : topo.tets)
  {
    if (!t.alive)
    {
      continue;
    }
    domain::MeshElement elem;
    elem.id = t.originalId != 0 ? t.originalId : nextElementId++;
    elem.type = domain::MeshElementType::Tetrahedron4;
    elem.geometryIdIndex = t.geometryIdIndex;
    elem.regionId = t.regionId;
    elem.nodeIds = {
      topo.nodeIds[t.v[0]],
      topo.nodeIds[t.v[1]],
      topo.nodeIds[t.v[2]],
      topo.nodeIds[t.v[3]],
    };
    out.elements.push_back(elem);
  }

  const domain::MeshValidationReport outValidation =
    domain::validateMeshModel(out, inputMode);
  if (!outValidation.valid())
  {
    result.errorDetail = "Native optimizer produced a structurally invalid mesh";
    return result;
  }

  result.mesh = std::move(out);
  result.succeeded = true;
  return result;
}
}
