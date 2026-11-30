#include "OccGeometryRepository.h"

#include <utility>

namespace cceda::geometry
{
OccGeometryRepository::OccGeometryRepository()
  : domainDocument_(std::make_shared<const domain::GeometryDocument>()),
    topologyShapes_(std::make_shared<const TopologyShapeMap>())
{
}

domain::GeometryRevision OccGeometryRepository::nextRevision() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return domainDocument_->revision + 1;
}

void OccGeometryRepository::replace(const occ::handle<TDocStd_Document>& document,
                                    domain::GeometryDocument domainDocument,
                                    std::vector<OccShapeRecord> shapes,
                                    TopologyShapeMap topologyShapes,
                                    bool precheckedSolidValidity)
{
  auto nextDoc = std::make_shared<const domain::GeometryDocument>(std::move(domainDocument));
  auto nextTopo = std::make_shared<const TopologyShapeMap>(std::move(topologyShapes));
  {
    std::lock_guard<std::mutex> lock(mutex_);
    document_ = document;
    std::swap(domainDocument_, nextDoc);
    std::swap(shapes_, shapes);
    std::swap(topologyShapes_, nextTopo);
    precheckedSolidValidity_ = precheckedSolidValidity;
  }
}

domain::GeometryDocument OccGeometryRepository::domainDocument() const
{
  std::shared_ptr<const domain::GeometryDocument> snapshot;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot = domainDocument_;
  }
  return snapshot ? *snapshot : domain::GeometryDocument{};
}

std::shared_ptr<const domain::GeometryDocument> OccGeometryRepository::domainDocumentPtr() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return domainDocument_;
}

OccGeometryDocumentSnapshot OccGeometryRepository::xcafDocument(
  domain::GeometryRevision revision) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return domainDocument_->revision == revision
    ? OccGeometryDocumentSnapshot{document_, domainDocument_} : OccGeometryDocumentSnapshot{};
}

std::vector<OccShapeRecord> OccGeometryRepository::displayShapes() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return shapes_;
}

OccShapeLookupResult OccGeometryRepository::lookupTopologyShape(
  domain::GeometryRevision revision,
  const std::string& geometryId) const
{
  std::shared_ptr<const TopologyShapeMap> topo;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (revision != domainDocument_->revision)
    {
      return {OccShapeLookupStatus::RevisionMismatch, {}};
    }
    topo = topologyShapes_;
  }
  const auto shape = topo->find(geometryId);
  if (shape == topo->end())
  {
    return {};
  }
  return {OccShapeLookupStatus::Found, shape->second};
}

OccTopologySnapshot OccGeometryRepository::topologySnapshot(
  domain::GeometryRevision revision) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (revision != domainDocument_->revision)
  {
    return {OccShapeLookupStatus::RevisionMismatch, {}, {}, false};
  }
  return {OccShapeLookupStatus::Found, domainDocument_, topologyShapes_, precheckedSolidValidity_};
}
}
