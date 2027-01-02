#pragma once

#include "LargeFileOps.h"
#include <QDir>
#include <QDebug>
#include <QDataStream>
#include <QFile>
#include <QHash>
#include <QTemporaryDir>
#include <algorithm>
#include <memory>

namespace litetext {

// 先按词条归并计数，再按频次降序、词条升序归并。每次只打开两个输入，
// 单轮内存随批次字节预算变化，不随全文匹配数或不同词条总长度增长。
class FrequencyCounter {
    struct Entry {
        QString key;
        qint64 count;
    };
    struct Run {
        QString path;
        qint64 rows = 0;
    };
    static constexpr qint64 budget = 16 * 1024 * 1024;
    const std::atomic<bool>& stop;
    LargeQueryResult& result;
    QHash<QString, qint64> counts;
    QVector<Entry> batch;
    QVector<Run> runs;
    QString tempBase;
    std::unique_ptr<QTemporaryDir> dir;
    qint64 bytes = 0, serial = 0;
    bool ranking = false;

    bool before(const Entry& a, const Entry& b) const {
        if (ranking && a.count != b.count) return a.count > b.count;
        return a.key < b.key;
    }
    bool fail() {
        if (result.error.isEmpty())
            result.error = stop ? QStringLiteral("已取消") : QStringLiteral("高频统计临时文件读写失败，请检查剩余空间。");
        return false;
    }
    QString nextPath(qint64 required) {
        if (!dir) {
            auto createIn = [](const QString& base) -> std::unique_ptr<QTemporaryDir> {
                if (base.isEmpty() || !QDir().mkpath(base)) return {};
                auto d = std::make_unique<QTemporaryDir>(QDir(base).filePath(QStringLiteral("litetext_freq_XXXXXX")));
                return d->isValid() ? std::move(d) : std::unique_ptr<QTemporaryDir>{};
            };
            dir = createIn(tempBase);
            if (!dir) {
                tempBase = QDir::tempPath();
                dir = createIn(tempBase);
            }
        }
        if (!dir || !dir->isValid()) return {};
        const auto error = LargeFileOps::checkDiskSpace(dir->path(), required);
        if (!error.isEmpty()) {
            result.error = error;
            return {};
        }
        return dir->filePath(QString::number(serial++));
    }
    static void discard(const Run& run) {
        QFile file(run.path);
        if (!file.remove() && file.exists())
            qWarning() << "高频统计临时文件清理失败，任务结束时重试" << file.errorString();
    }
    struct Reader {
        QFile file;
        QDataStream stream{&file};
        qint64 remaining;
        Entry item;
        explicit Reader(const Run& run) : file(run.path), remaining(run.rows) {}
        bool next() {
            if (remaining == 0) return file.atEnd() && file.error() == QFile::NoError;
            stream >> item.key >> item.count;
            --remaining;
            return stream.status() == QDataStream::Ok && !item.key.isEmpty() && item.count > 0;
        }
    };
    bool merge(Run left, Run right, Run& merged) {
        Reader a(left), b(right);
        merged = {nextPath(a.file.size() + b.file.size()), 0};
        QFile file(merged.path);
        if (merged.path.isEmpty() || !a.file.open(QIODevice::ReadOnly) || !b.file.open(QIODevice::ReadOnly) ||
            !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail();
        QDataStream out(&file);
        qint64 na = left.rows, nb = right.rows;
        if (!a.next() || !b.next()) return fail();
        while (na || nb) {
            if (stop) return fail();
            if (na && nb && !ranking && a.item.key == b.item.key) {
                a.item.count += b.item.count;
                --nb;
                if (!b.next()) return fail();
            }
            const bool takeA = !nb || (na && before(a.item, b.item));
            auto& reader = takeA ? a : b;
            out << reader.item.key << reader.item.count;
            ++merged.rows;
            if (takeA) --na;
            else --nb;
            if (out.status() != QDataStream::Ok || !reader.next()) return fail();
        }
        a.file.close();
        b.file.close();
        if (!file.flush()) return fail();
        discard(left);
        discard(right);
        return true;
    }
    void sortedBatch() {
        if (!ranking) {
            batch.reserve(counts.size());
            for (auto it = counts.cbegin(); it != counts.cend(); ++it)
                batch.append({it.key(), it.value()});
            counts = {};
        }
        std::sort(batch.begin(), batch.end(), [this](const Entry& a, const Entry& b) { return before(a, b); });
        bytes = 0;
    }
    bool spill() {
        if (batch.isEmpty() && counts.isEmpty()) return true;
        const qint64 required = bytes;
        sortedBatch();
        Run run{nextPath(required), batch.size()};
        QFile file(run.path);
        if (run.path.isEmpty() || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return fail();
        QDataStream out(&file);
        for (const auto& entry : std::as_const(batch)) {
            if (stop) return fail();
            out << entry.key << entry.count;
            if (out.status() != QDataStream::Ok) return fail();
        }
        if (!file.flush()) return fail();
        file.close();
        batch.clear();
        runs.append(run);
        return true;
    }
    bool consolidate(Run& run) {
        if (!spill()) return false;
        while (runs.size() > 1) {
            QVector<Run> next;
            for (qsizetype i = 0; i < runs.size(); i += 2) {
                if (i + 1 == runs.size()) next.append(runs[i]);
                else {
                    Run merged;
                    if (!merge(runs[i], runs[i+1], merged)) return false;
                    next.append(merged);
                }
            }
            runs.swap(next);
        }
        run = runs.takeFirst();
        return true;
    }
public:
    FrequencyCounter(const std::atomic<bool>& token, LargeQueryResult& out, const QString& tempDir)
        : stop(token), result(out), tempBase(tempDir) {}
    bool add(const QString& key) {
        if (key.isEmpty()) return true;
        auto it = counts.find(key);
        if (it != counts.end()) {
            ++it.value();
            return true;
        }
        const qint64 cost = key.size() * 2 + 128;
        if (cost > budget) {
            result.error = QStringLiteral("单个匹配词条超出统计内存预算，请缩小正则匹配范围。");
            return false;
        }
        if (bytes + cost > budget && !spill()) return false;
        counts.insert(key, 1);
        bytes += cost;
        return true;
    }
    void finish(qint64 limit) {
        if (limit <= 0 || limit > FileLimits::regularBytes) limit = FileLimits::regularBytes;
        auto append = [&](const Entry& e) {
            if (stop) return fail();
            const auto line = QByteArray::number(e.count) + '\t' + e.key.toUtf8() + '\n';
            if (result.extracted.size() + line.size() > limit) {
                result.truncated = true;
                return false;
            }
            result.extracted.append(line);
            return true;
        };
        if (runs.isEmpty()) {
            result.count = counts.size();
            ranking = true;
            for (auto it = counts.cbegin(); it != counts.cend(); ++it) batch.append({it.key(), it.value()});
            counts = {};
            sortedBatch();
            for (const auto& e : std::as_const(batch)) if (!append(e)) break;
            return;
        }
        Run terms;
        if (!consolidate(terms)) return;
        result.count = terms.rows;
        ranking = true;
        Reader reader(terms);
        if (!reader.file.open(QIODevice::ReadOnly)) { fail(); return; }
        while (reader.remaining) {
            if (stop || !reader.next()) { fail(); return; }
            const qint64 cost = reader.item.key.size() * 2 + 128;
            if (bytes + cost > budget && !spill()) return;
            batch.append(reader.item);
            bytes += cost;
        }
        if (!reader.next()) { fail(); return; }
        reader.file.close();
        discard(terms);
        Run ranked;
        if (!consolidate(ranked)) return;
        Reader sorted(ranked);
        if (!sorted.file.open(QIODevice::ReadOnly)) { fail(); return; }
        while (sorted.remaining) {
            if (!sorted.next()) { fail(); return; }
            if (!append(sorted.item)) return;
        }
        if (!sorted.next()) fail();
    }
};

} // namespace litetext
