#pragma once

#include "domain/GeometryDocument.h"

#include <QAbstractItemModel>
#include <QString>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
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
  void setDocument(std::shared_ptr<const domain::GeometryDocument> document);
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
  [[nodiscard]] bool canFetchMore(const QModelIndex& parent = QModelIndex()) const override;
  void fetchMore(const QModelIndex& parent) override;
  [[nodiscard]] QVariant data(const QModelIndex& index,
                              int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;

private:
  [[nodiscard]] std::size_t nodeCount() const noexcept;
  [[nodiscard]] int childCountOf(int nodeIndex) const noexcept;
  [[nodiscard]] int childAt(int parentNodeIndex, int row) const noexcept;
  [[nodiscard]] int findNodeIndexById(std::string_view geometryId) const noexcept;
  [[nodiscard]] int nodeIndexFromModelIndex(const QModelIndex& index) const;
  [[nodiscard]] QModelIndex ensureNodeLoaded(int nodeIndex);

  int fetchBatchSize_ = DefaultFetchBatchSize;
  std::shared_ptr<const domain::GeometryDocument> document_;
  std::vector<int> parentNode_;
  std::vector<int> rowInParent_;
  std::vector<int> childOffset_;
  std::vector<int> childIndices_;
  std::vector<int> loadedChildCount_;
  std::vector<int> rootChildren_;
  std::vector<int> idHashSlots_;
  std::size_t idHashMask_ = 0;
};
}
