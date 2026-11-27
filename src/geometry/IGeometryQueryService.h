#pragma once

#include "domain/GeometryProperties.h"

#include <string>

namespace cceda::geometry
{
class IGeometryQueryService
{
public:
  virtual ~IGeometryQueryService() = default;

  [[nodiscard]] virtual domain::GeometryQueryResult queryProperties(
    domain::GeometryRevision revision,
    const std::string& geometryId) const = 0;
};
}
