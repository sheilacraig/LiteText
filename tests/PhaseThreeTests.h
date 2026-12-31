#pragma once

#include "core/data/Table.h"
#include <QObject>
#include <QFile>

namespace litetext::data {

class PhaseThreeTests : public QObject {
    Q_OBJECT
    Stop stop{false};
    static bool writeFile(QString path, QByteArray bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }
    QByteArray output(const Table& table, Export spec = {}, const Table* right = nullptr) {
        QByteArray bytes;
        if (!table.write(
                spec,
                [&](const char* p, int n) {
                    bytes.append(p, n);
                    return true;
                },
                stop, right))
            return {};
        return bytes;
    }

private slots:
    void crossBlockRoundTrip();
    void validation();
    void pageIndexAndConflicts();
    void editSortFilterFill();
    void transformations();
    void queries();
    void matchingLinesStream();
    void batchFiles();
    void structured();
    void fileAndWebPermission();
    void menusAndUndo();
    void gridWindow();
    void controlledReplacement();
    void dualService();
    void reviewFixes();
};

} // namespace litetext::data
