#pragma once

#include "domain/GeometryDocument.h"

#include <QAbstractItemModel>
#include <QString>

#include <string>
#include <unordered_map>
#include <vector>

namespace cceda::ui
{
class GeometryTreeModel final : public QAbstractItemModel
{
  Q_OBJECT

public:
  static constexpr int EntityIndexRole = Qt::UserRole;
  static constexpr int GeometryIdRole = Qt::UserRole + 1;
  static constexpr int DefaultFetchBatchSize = 512;

  explicit GeometryTreeModel(QObject* parent = nullptr,
                             int fetchBatchSize = DefaultFetchBatchSize);

  void setDocument(const domain::GeometryDocument& document);
  void clear();

  [[nodiscard]] QModelIndex indexForGeometryId(const std::string& geometryId);
  [[nodiscard]] QModelIndex indexForGeometryId(const QString& geometryId);
  [[nodiscard]] int totalChildCount(const QModelIndex& parent) const;

  [[nodiscard]] QModelIndex index(int row, int column,
                                  const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QModelIndex parent(const QModelIndex& child) const override;
  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] bool hasChildren(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] bool canFetchMore(const QModelIndex& parent) const override;
  void fetchMore(const QModelIndex& parent) override;
  [[nodiscard]] QVariant data(const QModelIndex& index,
                              int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;

private:
  struct TreeNode
  {
    int entityIndex = -1;
    int parentNodeIndex = -1;
    int rowInParent = 0;
    std::string id;
    std::string name;
    domain::GeometryKind kind = domain::GeometryKind::Other;
    std::size_t faceCount = 0;
    std::size_t edgeCount = 0;
    std::vector<int> children;
    int loadedChildCount = 0;
  };

  [[nodiscard]] int nodeIndexFromModelIndex(const QModelIndex& index) const;
  [[nodiscard]] QModelIndex ensureNodeLoaded(int nodeIndex);

  int fetchBatchSize_ = DefaultFetchBatchSize;
  std::vector<TreeNode> nodes_;
  std::vector<int> rootChildren_;
  std::unordered_map<std::string, int> nodeIndexById_;
};
}
