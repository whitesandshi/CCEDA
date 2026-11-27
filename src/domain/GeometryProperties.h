#pragma once

#include "domain/Revisions.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>

namespace cceda::domain
{
struct GeometryBounds
{
  double minX = 0.0;
  double minY = 0.0;
  double minZ = 0.0;
  double maxX = 0.0;
  double maxY = 0.0;
  double maxZ = 0.0;
  bool valid = false;
};

template <typename T>
struct PropertyField
{
  bool available = false;
  T value{};
  std::string errorCode;
};

enum class GeometrySurfaceType
{
  Plane,
  Cylinder,
  Cone,
  Sphere,
  Torus,
  BezierSurface,
  BSplineSurface,
  SurfaceOfRevolution,
  SurfaceOfExtrusion,
  OffsetSurface,
  OtherSurface,
};

enum class GeometryCurveType
{
  Line,
  Circle,
  Ellipse,
  Hyperbola,
  Parabola,
  BezierCurve,
  BSplineCurve,
  OffsetCurve,
  OtherCurve,
};

enum class GeometryOrientation
{
  Forward,
  Reversed,
  Internal,
  External,
};

struct SolidProperties
{
  std::size_t uniqueFaceCount = 0;
  std::size_t uniqueEdgeCount = 0;
  std::size_t uniqueVertexCount = 0;
  PropertyField<double> volumeMm3;
  PropertyField<GeometryBounds> boundsMm;
  PropertyField<bool> closed;
  bool valid = false;
};

struct ShellProperties
{
  std::size_t faceCount = 0;
  std::size_t edgeCount = 0;
  std::size_t vertexCount = 0;
  PropertyField<double> areaMm2;
  PropertyField<std::size_t> openEdgeCount;
  PropertyField<bool> closed;
  PropertyField<GeometryBounds> boundsMm;
};

struct FaceProperties
{
  std::size_t uniqueEdgeCount = 0;
  std::size_t usageEdgeCount = 0;
  std::size_t uniqueVertexCount = 0;
  std::size_t usageVertexCount = 0;
  PropertyField<double> areaMm2;
  PropertyField<GeometrySurfaceType> surfaceType;
  GeometryOrientation orientation = GeometryOrientation::Forward;
  PropertyField<GeometryBounds> boundsMm;
};

struct WireProperties
{
  std::size_t edgeCount = 0;
  std::size_t vertexCount = 0;
  PropertyField<double> totalLengthMm;
  PropertyField<bool> closed;
};

struct EdgeProperties
{
  std::size_t endpointCount = 0;
  PropertyField<double> lengthMm;
  PropertyField<GeometryCurveType> curveType;
  bool degenerated = false;
};

struct VertexProperties
{
  PropertyField<std::array<double, 3>> positionMm;
  PropertyField<double> toleranceMm;
};

enum class GeometryQueryStatus
{
  Unavailable,
  InvalidRequest,
  RevisionMismatch,
  NotFound,
  UnsupportedTarget,
  Found,
};

struct GeometryObjectProperties
{
  GeometryRevision revision = 0;
  std::string geometryId;
  std::optional<SolidProperties> solid;
  std::optional<ShellProperties> shell;
  std::optional<FaceProperties> face;
  std::optional<WireProperties> wire;
  std::optional<EdgeProperties> edge;
  std::optional<VertexProperties> vertex;
};

struct GeometryQueryResult
{
  GeometryQueryStatus status = GeometryQueryStatus::Unavailable;
  std::optional<GeometryObjectProperties> properties;
};
}
