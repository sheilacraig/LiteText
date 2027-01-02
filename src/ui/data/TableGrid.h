#pragma once

#include "core/data/Table.h"
#include <QAbstractTableModel>

namespace litetext::data {
class TableGrid final : public QAbstractTableModel {
  public:
    Table table;
    bool dirty = false, locked = true;
    mutable bool readFailed = false;
    mutable int previous = -1;
    mutable Row cache;
    void reset(Table value) {
        beginResetModel();
        previous = -1;
        readFailed = false;
        table = std::move(value);
        endResetModel();
    }
    int rowCount(const QModelIndex& p = {}) const override { return p.isValid() ? 0 : int(table.order.size()); }
    int columnCount(const QModelIndex& p = {}) const override { return p.isValid() ? 0 : int(table.header.size()); }
    QVariant headerData(int i, Qt::Orientation axis, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (axis == Qt::Horizontal)
            return table.header.value(i);
        return table.order.value(i) + 1;
    }
    QVariant data(const QModelIndex& idx, int role) const override {
        if (!idx.isValid() || (role != Qt::DisplayRole && role != Qt::EditRole && role != Qt::ToolTipRole))
            return {};
        try {
            int id = table.order.at(idx.row());
            if (previous != id) {
                cache = table.row(id);
                previous = id;
            }
            return cache.value(idx.column());
        } catch (...) {
            readFailed = true;
            return role == Qt::EditRole ? QVariant{} : QVariant(QString("读取失败，请重新打开"));
        }
    }
    Qt::ItemFlags flags(const QModelIndex& idx) const override {
        auto f = QAbstractTableModel::flags(idx);
        return (locked || readFailed) ? f : f | Qt::ItemIsEditable;
    }
    bool setData(const QModelIndex& idx, const QVariant& v, int role) override {
        if (locked || readFailed || role != Qt::EditRole || idx.model() != this || !hasIndex(idx.row(), idx.column()))
            return false;
        if (!table.edit(table.order.at(idx.row()), idx.column(), v.toString())) return false;
        previous = -1;
        dirty = true;
        emit dataChanged(idx, idx);
        return true;
    }
};

} // namespace litetext::data
