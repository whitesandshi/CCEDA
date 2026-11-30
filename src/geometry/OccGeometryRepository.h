#pragma once

#include "domain/GeometryDocument.h"

#include <Quantity_Color.hxx>
#include <TDocStd_Document.hxx>
#include <TopoDS_Shape.hxx>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cceda::geometry
{
struct OccShapeRecord
{
  std::string id;
  TopoDS_Shape shape;
  Quantity_Color color = Quantity_Color(0.72, 0.76, 0.82, Quantity_TOC_sRGB);
};

enum class OccShapeLookupStatus
{
  Found,
  RevisionMismatch,
  NotFound,
};

struct OccShapeLookupResult
{
  OccShapeLookupStatus status = OccShapeLookupStatus::NotFound;
  TopoDS_Shape shape;
};

using TopologyShapeMap = std::unordered_map<std::string, TopoDS_Shape>;

struct OccTopologySnapshot
{
  OccShapeLookupStatus status = OccShapeLookupStatus::NotFound;
  std::shared_ptr<const domain::GeometryDocument> document;
  std::shared_ptr<const TopologyShapeMap> topologyShapes;
  bool precheckedSolidValidity = false;
};

struct OccGeometryDocumentSnapshot
{
  occ::handle<TDocStd_Document> xcaf;
  std::shared_ptr<const domain::GeometryDocument> document;
};

class OccGeometryRepository
{
public:
  OccGeometryRepository();

  [[nodiscard]] domain::GeometryRevision nextRevision() const;
  void replace(const occ::handle<TDocStd_Document>& document,
               domain::GeometryDocument domainDocument,
               std::vector<OccShapeRecord> shapes,
               TopologyShapeMap topologyShapes,
               bool precheckedSolidValidity = false);

  [[nodiscard]] domain::GeometryDocument domainDocument() const;
  [[nodiscard]] std::shared_ptr<const domain::GeometryDocument> domainDocumentPtr() const;
  [[nodiscard]] OccGeometryDocumentSnapshot xcafDocument(
    domain::GeometryRevision revision) const;
  [[nodiscard]] std::vector<OccShapeRecord> displayShapes() const;
  [[nodiscard]] OccShapeLookupResult lookupTopologyShape(
    domain::GeometryRevision revision,
    const std::string& geometryId) const;
  [[nodiscard]] OccTopologySnapshot topologySnapshot(
    domain::GeometryRevision revision) const;

private:
  mutable std::mutex mutex_;
  occ::handle<TDocStd_Document> document_;
  std::shared_ptr<const domain::GeometryDocument> domainDocument_;
  std::vector<OccShapeRecord> shapes_;
  std::shared_ptr<const TopologyShapeMap> topologyShapes_;
  bool precheckedSolidValidity_ = false;
};
}
