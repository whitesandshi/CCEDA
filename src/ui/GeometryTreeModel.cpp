#include "GeometryTreeModel.h"

#include <QCoreApplication>

#include <algorithm>
#include <utility>

namespace cceda::ui
{
namespace
{
QString translateMainWindow(const char* text)
{
  return QCoreApplication::translate("cceda::ui::MainWindow", text);
}

QString geometryKindName(domain::GeometryKind kind)
{
  using domain::GeometryKind;
  switch (kind)
  {
  case GeometryKind::Assembly:
    return translateMainWindow("Assembly");
  case GeometryKind::Part:
    return translateMainWindow("Part");
  case GeometryKind::Solid:
    return translateMainWindow("Solid");
  case GeometryKind::Shell:
    return translateMainWindow("Shell");
  case GeometryKind::Face:
    return translateMainWindow("Face");
  case GeometryKind::Wire:
    return translateMainWindow("Wire");
  case GeometryKind::Edge:
    return translateMainWindow("Edge");
  case GeometryKind::Vertex:
    return translateMainWindow("Vertex");
  default:
    return translateMainWindow("Geometry");
  }
}
}

GeometryTreeModel::GeometryTreeModel(QObject* parent, int fetchBatchSize)
  : QAbstractItemModel(parent),
    fetchBatchSize_(std::max(1, fetchBatchSize))
{
}

void GeometryTreeModel::setDocument(const domain::GeometryDocument& document)
{
  beginResetModel();
  nodes_.clear();
  rootChildren_.clear();
  nodeIndexById_.clear();

  const std::size_t count = document.entities.size();
  nodes_.reserve(count);
  nodeIndexById_.reserve(count);

  for (std::size_t i = 0; i < count; ++i)
  {
    const domain::GeometryEntity& entity = document.entities[i];
    TreeNode node;
    node.entityIndex = static_cast<int>(i);
    node.id = entity.id;
    node.name = entity.name;
    node.kind = entity.kind;
    node.faceCount = entity.faceCount;
    node.edgeCount = entity.edgeCount;
    const int nodeIdx = static_cast<int>(nodes_.size());
    nodes_.push_back(std::move(node));
    nodeIndexById_.emplace(nodes_.back().id, nodeIdx);
  }

  for (std::size_t i = 0; i < count; ++i)
  {
    const domain::GeometryEntity& entity = document.entities[i];
    const int nodeIdx = static_cast<int>(i);
    int parentIdx = -1;
    if (!entity.parentId.empty())
    {
      const auto it = nodeIndexById_.find(entity.parentId);
      if (it != nodeIndexById_.end() && it->second != nodeIdx)
      {
        parentIdx = it->second;
      }
    }

    nodes_[static_cast<std::size_t>(nodeIdx)].parentNodeIndex = parentIdx;
    if (parentIdx >= 0)
    {
      auto& siblings = nodes_[static_cast<std::size_t>(parentIdx)].children;
      nodes_[static_cast<std::size_t>(nodeIdx)].rowInParent = static_cast<int>(siblings.size());
      siblings.push_back(nodeIdx);
    }
    else
    {
      nodes_[static_cast<std::size_t>(nodeIdx)].rowInParent =
        static_cast<int>(rootChildren_.size());
      rootChildren_.push_back(nodeIdx);
    }
  }

  endResetModel();
}

void GeometryTreeModel::clear()
{
  beginResetModel();
  nodes_.clear();
  rootChildren_.clear();
  nodeIndexById_.clear();
  endResetModel();
}

int GeometryTreeModel::nodeIndexFromModelIndex(const QModelIndex& index) const
{
  if (!index.isValid() || index.model() != this)
  {
    return -1;
  }
  const auto id = static_cast<std::size_t>(index.internalId());
  return id < nodes_.size() ? static_cast<int>(id) : -1;
}

QModelIndex GeometryTreeModel::ensureNodeLoaded(int nodeIndex)
{
  if (nodeIndex < 0 || static_cast<std::size_t>(nodeIndex) >= nodes_.size())
  {
    return {};
  }

  std::vector<std::pair<int, int>> path;
  int current = nodeIndex;
  std::size_t guard = 0;
  while (current >= 0 && guard <= nodes_.size())
  {
    const TreeNode& node = nodes_[static_cast<std::size_t>(current)];
    if (node.parentNodeIndex >= 0)
    {
      path.emplace_back(node.parentNodeIndex, node.rowInParent);
    }
    current = node.parentNodeIndex;
    ++guard;
  }
  if (current >= 0)
  {
    return {};
  }

  for (auto it = path.rbegin(); it != path.rend(); ++it)
  {
    const int parentIdx = it->first;
    const int childRow = it->second;
    TreeNode& parentNode = nodes_[static_cast<std::size_t>(parentIdx)];
    if (childRow >= parentNode.loadedChildCount)
    {
      const int total = static_cast<int>(parentNode.children.size());
      const int targetLoaded = std::min(
        total, std::max(childRow + 1, parentNode.loadedChildCount + fetchBatchSize_));
      const QModelIndex parentModelIndex =
        createIndex(parentNode.rowInParent, 0, static_cast<quintptr>(parentIdx));
      beginInsertRows(parentModelIndex, parentNode.loadedChildCount, targetLoaded - 1);
      parentNode.loadedChildCount = targetLoaded;
      endInsertRows();
    }
  }

  const TreeNode& target = nodes_[static_cast<std::size_t>(nodeIndex)];
  return createIndex(target.rowInParent, 0, static_cast<quintptr>(nodeIndex));
}

QModelIndex GeometryTreeModel::indexForGeometryId(const std::string& geometryId)
{
  if (geometryId.empty())
  {
    return {};
  }
  const auto it = nodeIndexById_.find(geometryId);
  if (it == nodeIndexById_.end())
  {
    return {};
  }
  return ensureNodeLoaded(it->second);
}

QModelIndex GeometryTreeModel::indexForGeometryId(const QString& geometryId)
{
  if (geometryId.isEmpty())
  {
    return {};
  }
  return indexForGeometryId(geometryId.toStdString());
}

int GeometryTreeModel::totalChildCount(const QModelIndex& parent) const
{
  if (!parent.isValid())
  {
    return static_cast<int>(rootChildren_.size());
  }
  if (parent.column() != 0)
  {
    return 0;
  }
  const int parentIdx = nodeIndexFromModelIndex(parent);
  if (parentIdx < 0)
  {
    return 0;
  }
  return static_cast<int>(nodes_[static_cast<std::size_t>(parentIdx)].children.size());
}

QModelIndex GeometryTreeModel::index(int row, int column, const QModelIndex& parent) const
{
  if (column < 0 || column >= 3 || row < 0)
  {
    return {};
  }
  if (!parent.isValid())
  {
    if (static_cast<std::size_t>(row) >= rootChildren_.size())
    {
      return {};
    }
    const int nodeIdx = rootChildren_[static_cast<std::size_t>(row)];
    return createIndex(row, column, static_cast<quintptr>(nodeIdx));
  }
  if (parent.column() != 0)
  {
    return {};
  }
  const int parentIdx = nodeIndexFromModelIndex(parent);
  if (parentIdx < 0)
  {
    return {};
  }
  const TreeNode& parentNode = nodes_[static_cast<std::size_t>(parentIdx)];
  if (row >= parentNode.loadedChildCount
      || static_cast<std::size_t>(row) >= parentNode.children.size())
  {
    return {};
  }
  const int childIdx = parentNode.children[static_cast<std::size_t>(row)];
  return createIndex(row, column, static_cast<quintptr>(childIdx));
}

QModelIndex GeometryTreeModel::parent(const QModelIndex& child) const
{
  const int childIdx = nodeIndexFromModelIndex(child);
  if (childIdx < 0)
  {
    return {};
  }
  const int parentIdx = nodes_[static_cast<std::size_t>(childIdx)].parentNodeIndex;
  if (parentIdx < 0 || static_cast<std::size_t>(parentIdx) >= nodes_.size())
  {
    return {};
  }
  return createIndex(
    nodes_[static_cast<std::size_t>(parentIdx)].rowInParent, 0, static_cast<quintptr>(parentIdx));
}

int GeometryTreeModel::rowCount(const QModelIndex& parent) const
{
  if (!parent.isValid())
  {
    return static_cast<int>(rootChildren_.size());
  }
  if (parent.column() != 0)
  {
    return 0;
  }
  const int parentIdx = nodeIndexFromModelIndex(parent);
  if (parentIdx < 0)
  {
    return 0;
  }
  return nodes_[static_cast<std::size_t>(parentIdx)].loadedChildCount;
}

int GeometryTreeModel::columnCount(const QModelIndex&) const
{
  return 3;
}

bool GeometryTreeModel::hasChildren(const QModelIndex& parent) const
{
  if (!parent.isValid())
  {
    return !rootChildren_.empty();
  }
  if (parent.column() != 0)
  {
    return false;
  }
  const int parentIdx = nodeIndexFromModelIndex(parent);
  if (parentIdx < 0)
  {
    return false;
  }
  return !nodes_[static_cast<std::size_t>(parentIdx)].children.empty();
}

bool GeometryTreeModel::canFetchMore(const QModelIndex& parent) const
{
  if (!parent.isValid() || parent.column() != 0)
  {
    return false;
  }
  const int parentIdx = nodeIndexFromModelIndex(parent);
  if (parentIdx < 0)
  {
    return false;
  }
  const TreeNode& node = nodes_[static_cast<std::size_t>(parentIdx)];
  return node.loadedChildCount < static_cast<int>(node.children.size());
}

void GeometryTreeModel::fetchMore(const QModelIndex& parent)
{
  if (!parent.isValid() || parent.column() != 0)
  {
    return;
  }
  const int parentIdx = nodeIndexFromModelIndex(parent);
  if (parentIdx < 0)
  {
    return;
  }
  TreeNode& node = nodes_[static_cast<std::size_t>(parentIdx)];
  const int total = static_cast<int>(node.children.size());
  if (node.loadedChildCount >= total)
  {
    return;
  }
  const int toFetch = std::min(fetchBatchSize_, total - node.loadedChildCount);
  const int first = node.loadedChildCount;
  const int last = first + toFetch - 1;
  beginInsertRows(parent, first, last);
  node.loadedChildCount += toFetch;
  endInsertRows();
}

QVariant GeometryTreeModel::data(const QModelIndex& index, int role) const
{
  const int nodeIdx = nodeIndexFromModelIndex(index);
  if (nodeIdx < 0)
  {
    return {};
  }
  const TreeNode& node = nodes_[static_cast<std::size_t>(nodeIdx)];

  if (role == Qt::DisplayRole)
  {
    switch (index.column())
    {
    case 0:
      return QString::fromUtf8(node.name.c_str());
    case 1:
      return geometryKindName(node.kind);
    case 2:
      return translateMainWindow("%1 F / %2 E").arg(node.faceCount).arg(node.edgeCount);
    default:
      return {};
    }
  }
  if (index.column() == 0)
  {
    if (role == EntityIndexRole)
    {
      return node.entityIndex;
    }
    if (role == GeometryIdRole)
    {
      return QString::fromStdString(node.id);
    }
  }
  return {};
}

QVariant GeometryTreeModel::headerData(int section, Qt::Orientation orientation, int role) const
{
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
  {
    return {};
  }
  switch (section)
  {
  case 0:
    return translateMainWindow("Name");
  case 1:
    return translateMainWindow("Type");
  case 2:
    return translateMainWindow("Topology");
  default:
    return {};
  }
}

Qt::ItemFlags GeometryTreeModel::flags(const QModelIndex& index) const
{
  if (!index.isValid())
  {
    return Qt::NoItemFlags;
  }
  return Qt::ItemIsEnabled | Qt::ItemIsSelectable;
}
}
