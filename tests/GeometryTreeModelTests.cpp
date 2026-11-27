#include "ui/GeometryTreeModel.h"

#include <QApplication>
#include <QModelIndex>
#include <QTreeView>

#include <cstdlib>
#include <iostream>
#include <string>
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

cceda::domain::GeometryDocument makeLargeSyntheticDocument(int faceCount)
{
  using namespace cceda::domain;
  GeometryDocument doc;
  doc.revision = 1;
  doc.sourceName = "synthetic_assembly.step";

  GeometryEntity asmEntity;
  asmEntity.id = "0:1:1:1";
  asmEntity.name = "Root Assembly";
  asmEntity.kind = GeometryKind::Assembly;
  asmEntity.solidCount = 1;
  asmEntity.faceCount = static_cast<std::size_t>(faceCount);
  asmEntity.edgeCount = static_cast<std::size_t>(faceCount * 2);
  doc.entities.push_back(asmEntity);

  GeometryEntity partEntity;
  partEntity.id = "0:1:1:1/0:1:1:2";
  partEntity.parentId = asmEntity.id;
  partEntity.name = "Package Part";
  partEntity.kind = GeometryKind::Part;
  partEntity.solidCount = 1;
  partEntity.faceCount = static_cast<std::size_t>(faceCount);
  partEntity.edgeCount = static_cast<std::size_t>(faceCount * 2);
  doc.entities.push_back(partEntity);

  GeometryEntity solidEntity;
  solidEntity.id = "geometry/1/0:1:1:1/0:1:1:2/solid/1";
  solidEntity.parentId = partEntity.id;
  solidEntity.name = "Solid 1";
  solidEntity.kind = GeometryKind::Solid;
  solidEntity.solidCount = 1;
  solidEntity.faceCount = static_cast<std::size_t>(faceCount);
  solidEntity.edgeCount = static_cast<std::size_t>(faceCount * 2);
  doc.entities.push_back(solidEntity);

  for (int f = 1; f <= faceCount; ++f)
  {
    GeometryEntity face;
    face.id = "geometry/1/0:1:1:1/0:1:1:2/face/" + std::to_string(f);
    face.parentId = solidEntity.id;
    face.name = "Face " + std::to_string(f);
    face.kind = GeometryKind::Face;
    face.faceCount = 1;
    face.edgeCount = 2;
    doc.entities.push_back(face);

    GeometryEntity edge;
    edge.id = "geometry/1/0:1:1:1/0:1:1:2/edge/" + std::to_string(f);
    edge.parentId = face.id;
    edge.name = "Edge " + std::to_string(f);
    edge.kind = GeometryKind::Edge;
    edge.edgeCount = 1;
    edge.vertexCount = 2;
    doc.entities.push_back(edge);

    GeometryEntity vertex;
    vertex.id = "geometry/1/0:1:1:1/0:1:1:2/vertex/" + std::to_string(f);
    vertex.parentId = edge.id;
    vertex.name = "Vertex " + std::to_string(f);
    vertex.kind = GeometryKind::Vertex;
    vertex.vertexCount = 1;
    doc.entities.push_back(vertex);
  }
  return doc;
}
}

int main(int argc, char** argv)
{
  QApplication app(argc, argv);

  using cceda::ui::GeometryTreeModel;
  constexpr int kBatchSize = 64;
  constexpr int kFaceCount = 500;

  GeometryTreeModel model(nullptr, kBatchSize);
  expect(model.rowCount() == 0 && !model.hasChildren(),
         "empty model has zero root rows and no children");
  expect(model.columnCount() == 3, "model exposes Name, Type, Topology columns");
  expect(model.headerData(0, Qt::Horizontal).toString() == QStringLiteral("Name"),
         "column 0 header is Name");
  expect(model.headerData(1, Qt::Horizontal).toString() == QStringLiteral("Type"),
         "column 1 header is Type");
  expect(model.headerData(2, Qt::Horizontal).toString() == QStringLiteral("Topology"),
         "column 2 header is Topology");

  const auto doc = makeLargeSyntheticDocument(kFaceCount);
  model.setDocument(doc);

  expect(model.rowCount() == 1 && model.hasChildren(),
         "root assembly row is immediately available");
  const QModelIndex asmIdx = model.index(0, 0);
  expect(asmIdx.isValid(), "root assembly index is valid");
  expect(model.data(asmIdx, Qt::DisplayRole).toString() == QStringLiteral("Root Assembly"),
         "root assembly display name matches");
  expect(model.data(model.index(0, 1), Qt::DisplayRole).toString() == QStringLiteral("Assembly"),
         "root assembly kind name matches");
  expect(model.data(model.index(0, 2), Qt::DisplayRole).toString() == QStringLiteral("500 F / 1000 E"),
         "root assembly topology summary matches");
  expect(model.data(asmIdx, GeometryTreeModel::EntityIndexRole).toInt() == 0,
         "root entity index role matches");
  expect(model.data(asmIdx, GeometryTreeModel::GeometryIdRole).toString() == QStringLiteral("0:1:1:1"),
         "root geometry ID role matches");

  // Children of root assembly are lazy until fetched.
  expect(model.hasChildren(asmIdx) && model.rowCount(asmIdx) == 0 && model.canFetchMore(asmIdx),
         "assembly children are lazy before fetchMore");
  model.fetchMore(asmIdx);
  expect(model.rowCount(asmIdx) == 1 && !model.canFetchMore(asmIdx),
         "fetchMore loads the single Part child");

  const QModelIndex partIdx = model.index(0, 0, asmIdx);
  expect(partIdx.isValid() && model.parent(partIdx) == asmIdx,
         "part index links back to assembly parent");
  expect(model.rowCount(partIdx) == 0 && model.canFetchMore(partIdx),
         "part children remain lazy before fetchMore");
  model.fetchMore(partIdx);
  expect(model.rowCount(partIdx) == 1, "part loads Solid 1");

  const QModelIndex solidIdx = model.index(0, 0, partIdx);
  expect(solidIdx.isValid() && model.totalChildCount(solidIdx) == kFaceCount,
         "solid reports total child count without loading them eagerly");
  expect(model.rowCount(solidIdx) == 0 && model.canFetchMore(solidIdx),
         "solid subshapes are completely unloaded before expansion");

  // Incremental batched fetchMore.
  model.fetchMore(solidIdx);
  expect(model.rowCount(solidIdx) == kBatchSize && model.canFetchMore(solidIdx),
         "first fetchMore loads exactly one batch of faces");

  // O(1) lookup for a deep vertex under Face 450 (not yet loaded in solidIdx!).
  const std::string deepVertexId = "geometry/1/0:1:1:1/0:1:1:2/vertex/450";
  const QModelIndex deepVertexIdx = model.indexForGeometryId(deepVertexId);
  expect(deepVertexIdx.isValid(), "O(1) indexForGeometryId materializes path to deep vertex");
  expect(model.data(deepVertexIdx, GeometryTreeModel::GeometryIdRole).toString().toStdString()
           == deepVertexId,
         "deep vertex index carries exact geometry ID");
  expect(model.rowCount(solidIdx) >= 450 && model.rowCount(solidIdx) <= kFaceCount,
         "solid loaded enough rows to include Face 450");

  // Verify full parent chain from deep vertex up to root.
  const QModelIndex deepEdgeIdx = model.parent(deepVertexIdx);
  const QModelIndex deepFaceIdx = model.parent(deepEdgeIdx);
  expect(deepEdgeIdx.isValid() && deepFaceIdx.isValid(),
         "deep vertex parent chain resolves Edge and Face");
  expect(model.parent(deepFaceIdx) == solidIdx,
         "deep face parent resolves back to Solid 1");
  expect(model.data(deepFaceIdx, Qt::DisplayRole).toString() == QStringLiteral("Face 450"),
         "deep face display name is Face 450");
  // Unvisited faces remain unloaded!
  const QModelIndex unvisitedFaceIdx = model.index(0, 0, solidIdx);
  expect(model.rowCount(unvisitedFaceIdx) == 0 && model.canFetchMore(unvisitedFaceIdx),
         "unvisited sibling faces remain lazily unloaded");

  // QTreeView integration check.
  QTreeView view;
  view.setModel(&model);
  view.setCurrentIndex(deepVertexIdx);
  view.scrollTo(deepVertexIdx);
  expect(view.currentIndex() == deepVertexIdx,
         "QTreeView accepts lazily materialized index as current index");

  // Unknown and empty IDs return invalid index.
  expect(!model.indexForGeometryId(std::string{}).isValid(),
         "empty std::string geometry ID returns invalid index");
  expect(!model.indexForGeometryId(QString{}).isValid(),
         "empty QString geometry ID returns invalid index");
  expect(!model.indexForGeometryId(std::string{"missing/id"}).isValid(),
         "missing geometry ID returns invalid index");

  // Clear resets the model cleanly.
  model.clear();
  expect(model.rowCount() == 0 && !model.hasChildren()
           && !model.indexForGeometryId(deepVertexId).isValid(),
         "clear resets all nodes and lookup index");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
