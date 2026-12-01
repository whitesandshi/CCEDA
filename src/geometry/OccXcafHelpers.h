#pragma once

#include "geometry/IProjectGeometryStorage.h"
#include "geometry/OccGeometryRepository.h"

#include <TDocStd_Document.hxx>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace cceda::geometry
{
struct OccPreparedGeometry final : PreparedProjectGeometry
{
  occ::handle<TDocStd_Document> xcaf;
  std::vector<OccShapeRecord> records;
  std::unordered_map<std::string, TopoDS_Shape> topologyShapes;
};

[[nodiscard]] std::shared_ptr<OccPreparedGeometry> describeOccXcafDocument(
  const occ::handle<TDocStd_Document>& document,
  domain::GeometryRevision revision,
  const std::string& sourceName,
  std::vector<domain::GeometryDocument::SourceLengthUnit> sourceLengthUnits = {},
  bool checkSourceUnits = false,
  domain::GeometryImportTimings* timings = nullptr);

[[nodiscard]] bool serializeOccXcafToBytes(
  const occ::handle<TDocStd_Document>& document,
  std::vector<std::uint8_t>& outBytes);

[[nodiscard]] occ::handle<TDocStd_Document> deserializeOccXcafFromBytes(
  const std::vector<std::uint8_t>& bytes);
}
