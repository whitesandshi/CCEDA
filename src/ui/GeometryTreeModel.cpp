#include "GeometryTreeModel.h"

#include <QCoreApplication>

#include <algorithm>
#include <cstdint>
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

std::uint64_t hashStringView(std::string_view text) noexcept
{
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char ch : text)
  {
    h ^= static_cast<std::uint64_t>(ch);
    h *= 1099511628211ULL;
  }
  return h;
}
}

GeometryTreeModel::GeometryTreeModel(QObject* parent, int fetchBatchSize)
  : QAbstractItemModel(parent),
    fetchBatchSize_(std::max(1, fetchBatchSize))
{
}

std::size_t GeometryTreeModel::nodeCount() const noexcept
{
  return document_ ? document_->entities.size() : 0;
}

int GeometryTreeModel::childCountOf(int nodeIndex) const noexcept
{
  const auto idx = static_cast<std::size_t>(nodeIndex);
  return childOffset_[idx + 1] - childOffset_[idx];
}

int GeometryTreeModel::childAt(int parentNodeIndex, int row) const noexcept
{
  const auto offset = static_cast<std::size_t>(
    childOffset_[static_cast<std::size_t>(parentNodeIndex)] + row);
  return childIndices_[offset];
}

int GeometryTreeModel::findNodeIndexById(std::string_view geometryId) const noexcept
{
  if (!document_ || idHashSlots_.empty() || geometryId.empty())
  {
    return -1;
  }
  const auto& entities = document_->entities;
  std::size_t slot = static_cast<std::size_t>(hashStringView(geometryId)) & idHashMask_;
  while (true)
  {
    const int candidate = idHashSlots_[slot];
    if (candidate < 0)
    {
      return -1;
    }
    if (entities[static_cast<std::size_t>(candidate)].id == geometryId)
    {
      return candidate;
    }
    slot = (slot + 1) & idHashMask_;
  }
}

void GeometryTreeModel::setDocument(const domain::GeometryDocument& document)
{
  setDocument(std::make_shared<const domain::GeometryDocument>(document));
}

void GeometryTreeModel::setDocument(std::shared_ptr<const domain::GeometryDocument> document)
{
  beginResetModel();
  document_ = std::move(document);
  parentNode_.clear();
  rowInParent_.clear();
  childOffset_.clear();
  childIndices_.clear();
  loadedChildCount_.clear();
  rootChildren_.clear();
  idHashSlots_.clear();
  idHashMask_ = 0;

  const std::size_t count = nodeCount();
  if (count == 0)
  {
    endResetModel();
    return;
  }

  const auto& entities = document_->entities;

  // Build flat power-of-two open-addressed index (zero string copies or node allocations).
  std::size_t tableCapacity = 16;
  while (tableCapacity < count * 2)
  {
    tableCapacity <<= 1;
  }
  idHashSlots_.assign(tableCapacity, -1);
  idHashMask_ = tableCapacity - 1;

  for (std::size_t i = 0; i < count; ++i)
  {
    const std::string_view id = entities[i].id;
    std::size_t slot = static_cast<std::size_t>(hashStringView(id)) & idHashMask_;
    while (idHashSlots_[slot] >= 0)
    {
      if (entities[static_cast<std::size_t>(idHashSlots_[slot])].id == id)
      {
        break;
      }
      slot = (slot + 1) & idHashMask_;
    }
    if (idHashSlots_[slot] < 0)
    {
      idHashSlots_[slot] = static_cast<int>(i);
    }
  }

  // Pass 1: resolve parent index and count direct children per node.
  parentNode_.assign(count, -1);
  rowInParent_.assign(count, 0);
  std::vector<int> childCounts(count, 0);
  std::size_t totalNonRoot = 0;

  for (std::size_t i = 0; i < count; ++i)
  {
    const int nodeIdx = static_cast<int>(i);
    const std::string_view parentId = entities[i].parentId;
    int parentIdx = -1;
    if (!parentId.empty())
    {
      const int found = findNodeIndexById(parentId);
      if (found >= 0 && found != nodeIdx)
      {
        parentIdx = found;
      }
    }
    parentNode_[i] = parentIdx;
    if (parentIdx >= 0)
    {
      ++childCounts[static_cast<std::size_t>(parentIdx)];
      ++totalNonRoot;
    }
    else
    {
      rowInParent_[i] = static_cast<int>(rootChildren_.size());
      rootChildren_.push_back(nodeIdx);
    }
  }

  // Pass 2: build CSR child adjacency arrays in one contiguous allocation.
  childOffset_.resize(count + 1);
  int runningOffset = 0;
  for (std::size_t i = 0; i < count; ++i)
  {
    childOffset_[i] = runningOffset;
    runningOffset += childCounts[i];
  }
  childOffset_[count] = runningOffset;

  childIndices_.resize(totalNonRoot);
  std::fill(childCounts.begin(), childCounts.end(), 0);
  for (std::size_t i = 0; i < count; ++i)
  {
    const int parentIdx = parentNode_[i];
    if (parentIdx >= 0)
    {
      const auto p = static_cast<std::size_t>(parentIdx);
      const int localRow = childCounts[p]++;
      rowInParent_[i] = localRow;
      childIndices_[static_cast<std::size_t>(childOffset_[p] + localRow)] = static_cast<int>(i);
    }
  }

  loadedChildCount_.assign(count, 0);
  endResetModel();
}

void GeometryTreeModel::clear()
{
  beginResetModel();
  document_.reset();
  parentNode_.clear();
  rowInParent_.clear();
  childOffset_.clear();
  childIndices_.clear();
  loadedChildCount_.clear();
  rootChildren_.clear();
  idHashSlots_.clear();
  idHashMask_ = 0;
  endResetModel();
}

int GeometryTreeModel::nodeIndexFromModelIndex(const QModelIndex& index) const
{
  if (!index.isValid() || index.model() != this)
  {
    return -1;
  }
  const auto id = static_cast<std::size_t>(index.internalId());
  return id < nodeCount() ? static_cast<int>(id) : -1;
}

QModelIndex GeometryTreeModel::ensureNodeLoaded(int nodeIndex)
{
  const std::size_t count = nodeCount();
  if (nodeIndex < 0 || static_cast<std::size_t>(nodeIndex) >= count)
  {
    return {};
  }

  std::vector<std::pair<int, int>> path;
  int current = nodeIndex;
  std::size_t guard = 0;
  while (current >= 0 && guard <= count)
  {
    const auto curIdx = static_cast<std::size_t>(current);
    const int parentIdx = parentNode_[curIdx];
    if (parentIdx >= 0)
    {
      path.emplace_back(parentIdx, rowInParent_[curIdx]);
    }
    current = parentIdx;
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
    const auto p = static_cast<std::size_t>(parentIdx);
    if (childRow >= loadedChildCount_[p])
    {
      const int total = childCountOf(parentIdx);
      const int targetLoaded = std::min(
        total, std::max(childRow + 1, loadedChildCount_[p] + fetchBatchSize_));
      const QModelIndex parentModelIndex =
        createIndex(rowInParent_[p], 0, static_cast<quintptr>(parentIdx));
      beginInsertRows(parentModelIndex, loadedChildCount_[p], targetLoaded - 1);
      loadedChildCount_[p] = targetLoaded;
      endInsertRows();
    }
  }

  return createIndex(rowInParent_[static_cast<std::size_t>(nodeIndex)], 0,
                     static_cast<quintptr>(nodeIndex));
}

QModelIndex GeometryTreeModel::indexForGeometryId(const std::string& geometryId)
{
  if (geometryId.empty())
  {
    return {};
  }
  const int found = findNodeIndexById(geometryId);
  if (found < 0)
  {
    return {};
  }
  return ensureNodeLoaded(found);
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
  return childCountOf(parentIdx);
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
  const auto p = static_cast<std::size_t>(parentIdx);
  if (row >= loadedChildCount_[p] || row >= childCountOf(parentIdx))
  {
    return {};
  }
  const int childIdx = childAt(parentIdx, row);
  return createIndex(row, column, static_cast<quintptr>(childIdx));
}

QModelIndex GeometryTreeModel::parent(const QModelIndex& child) const
{
  const int childIdx = nodeIndexFromModelIndex(child);
  if (childIdx < 0)
  {
    return {};
  }
  const int parentIdx = parentNode_[static_cast<std::size_t>(childIdx)];
  if (parentIdx < 0 || static_cast<std::size_t>(parentIdx) >= nodeCount())
  {
    return {};
  }
  return createIndex(
    rowInParent_[static_cast<std::size_t>(parentIdx)], 0, static_cast<quintptr>(parentIdx));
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
  return loadedChildCount_[static_cast<std::size_t>(parentIdx)];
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
  return childCountOf(parentIdx) > 0;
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
  return loadedChildCount_[static_cast<std::size_t>(parentIdx)] < childCountOf(parentIdx);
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
  const auto p = static_cast<std::size_t>(parentIdx);
  const int total = childCountOf(parentIdx);
  if (loadedChildCount_[p] >= total)
  {
    return;
  }
  const int toFetch = std::min(fetchBatchSize_, total - loadedChildCount_[p]);
  const int first = loadedChildCount_[p];
  const int last = first + toFetch - 1;
  beginInsertRows(parent, first, last);
  loadedChildCount_[p] += toFetch;
  endInsertRows();
}

QVariant GeometryTreeModel::data(const QModelIndex& index, int role) const
{
  const int nodeIdx = nodeIndexFromModelIndex(index);
  if (nodeIdx < 0 || !document_)
  {
    return {};
  }
  const domain::GeometryEntity& entity = document_->entities[static_cast<std::size_t>(nodeIdx)];

  if (role == Qt::DisplayRole)
  {
    switch (index.column())
    {
    case 0:
      return QString::fromUtf8(entity.name.c_str());
    case 1:
      return geometryKindName(entity.kind);
    case 2:
      return translateMainWindow("%1 F / %2 E").arg(entity.faceCount).arg(entity.edgeCount);
    default:
      return {};
    }
  }
  if (index.column() == 0)
  {
    if (role == EntityIndexRole)
    {
      return nodeIdx;
    }
    if (role == GeometryIdRole)
    {
      return QString::fromStdString(entity.id);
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
