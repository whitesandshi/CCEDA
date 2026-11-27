#pragma once

#include "geometry/IGeometryQueryService.h"

#include <memory>

namespace cceda::geometry
{
class OccGeometryRepository;

class OccGeometryQueryService final : public IGeometryQueryService
{
public:
  explicit OccGeometryQueryService(
    std::shared_ptr<const OccGeometryRepository> repository);

  [[nodiscard]] domain::GeometryQueryResult queryProperties(
    domain::GeometryRevision revision,
    const std::string& geometryId) const override;

private:
  std::shared_ptr<const OccGeometryRepository> repository_;
};
}
