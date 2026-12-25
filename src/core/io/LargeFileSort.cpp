#include "LargeFileStream.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <algorithm>
#include <memory>
#include <queue>
#include <vector>
#include <cmath>

namespace litetext {

using namespace largefile;

namespace {

bool readBinRecord(TempInput& f, QByteArray& out, bool& ioError) {
    quint32 len = 0;
    const qint64 gotLen = f.read(reinterpret_cast<char*>(&len), sizeof(len));
    if (gotLen == 0 && f.complete()) return false;
    if (gotLen != sizeof(len) || qint64(len) > kMaxLineBytes) {
        ioError = true;
        return false;
    }
    out.resize(qsizetype(len));
    if (len == 0) return true;
    if (f.read(out.data(), qint64(len)) != qint64(len)) {
        ioError = true;
        return false;
    }
    return true;
}

bool writeBinRecord(QFile& f, QByteArrayView data) {
    const quint32 len = quint32(data.size());
    return f.write(reinterpret_cast<const char*>(&len), sizeof(len)) == sizeof(len) &&
           (len == 0 || f.write(data.constData(), qint64(len)) == qint64(len));
}

struct SortKey {
    QByteArray raw;
    double num = 0.0;
    bool numValid = false;
    QString folded;
};

SortKey makeSortKey(QByteArray raw, const ExternalSortOptions& opts) {
    SortKey k;
    k.raw = std::move(raw);
    if (opts.numeric) {
        bool ok = false;
        const double v = decodeBody(k.raw).trimmed().toDouble(&ok);
        k.numValid = ok && std::isfinite(v);
        k.num = k.numValid ? v : -INFINITY;
    }
    if (!opts.caseSensitive) {
        k.folded = decodeBody(k.raw).toCaseFolded();
    }
    return k;
}

int compareKeys(const SortKey& a, const SortKey& b, const ExternalSortOptions& opts) {
    int cmp = 0;
    if (opts.numeric) {
        if (a.numValid != b.numValid) {
            cmp = a.numValid ? 1 : -1;
        } else if (a.numValid) {
            cmp = (a.num < b.num) ? -1 : (a.num > b.num) ? 1 : 0;
        }
        // 数值相等或双侧均非数值时回落到文本比较，绝不把不同非数字行或 "1"/"1.0" 静默合并。
        if (cmp == 0) {
            cmp = opts.caseSensitive ? a.raw.compare(b.raw) : a.folded.compare(b.folded);
        }
    } else if (!opts.caseSensitive) {
        cmp = a.folded.compare(b.folded);
    } else {
        cmp = a.raw.compare(b.raw);
    }
    return opts.descending ? -cmp : cmp;
}

// 中间归并与最终输出共用相同的键比较、稳定排序和去重规则。
template <typename WriteRecord>
bool mergeRuns(const QVector<TempChunk>& runFiles, int start, int end, const ExternalSortOptions& options,
               const std::atomic<bool>& stop, ExternalOpResult& res, WriteRecord writeRecord) {
    std::vector<std::unique_ptr<TempInput>> inputs;
    struct HeapItem {
        int idx;
        SortKey key;
    };
    auto cmp = [&](const HeapItem& a, const HeapItem& b) {
        const int c = compareKeys(a.key, b.key, options);
        return c != 0 ? (c > 0) : (a.idx > b.idx);
    };
    std::priority_queue<HeapItem, std::vector<HeapItem>, decltype(cmp)> heap(cmp);
    for (int r = start; r < end; ++r) {
        auto f = std::make_unique<TempInput>(runFiles[r]);
        if (!f->openChecked()) {
            res.error = QStringLiteral("临时归并分块缺失、长度不符或无法读取。");
            return false;
        }
        QByteArray rec;
        bool ioErr = false;
        if (readBinRecord(*f, rec, ioErr)) heap.push({r - start, makeSortKey(std::move(rec), options)});
        if (ioErr) {
            res.error = QStringLiteral("临时排序分块数据损坏或读取失败。");
            return false;
        }
        inputs.push_back(std::move(f));
    }
    bool hasPrev = false;
    SortKey prevKey;
    while (!heap.empty()) {
        if (stop) { res.error = QStringLiteral("已取消"); return false; }
        HeapItem top = heap.top();
        heap.pop();
        if (!options.unique || !hasPrev || compareKeys(prevKey, top.key, options) != 0) {
            if (!writeRecord(top.key.raw)) return false;
            if (options.unique) {
                prevKey = std::move(top.key);
                hasPrev = true;
            }
        }
        QByteArray nextRec;
        bool ioErr = false;
        if (readBinRecord(*inputs[size_t(top.idx)], nextRec, ioErr))
            heap.push({top.idx, makeSortKey(std::move(nextRec), options)});
        if (ioErr) {
            res.error = QStringLiteral("临时排序分块数据损坏或读取失败。");
            return false;
        }
    }
    return true;
}

} // namespace

ExternalOpResult LargeFileOps::sortExternal(const PagedFile& file,
                                            const QString& outputPath,
                                            const ExternalSortOptions& options,
                                            const std::atomic<bool>& stop,
                                            const Progress& onProgress) {
    ExternalOpResult res;
    const GuardedOutput output(outputPath, stop);
    if (FileIO::canonicalPathKey(file.path) == FileIO::canonicalPathKey(outputPath)) {
        res.error = QStringLiteral("输出文件不能与源文件相同。");
        return res;
    }
    if (!file.unchanged()) {
        res.error = QStringLiteral("源文件已变化，请重新加载。");
        return res;
    }
    const qint64 budget = std::max<qint64>(64 * 1024, options.runBudgetBytes);
    const QString tempBase = resolveTempBase(options.tempDir, outputPath);
    const QString outDir = QFileInfo(outputPath).absolutePath();
    if (file.size > budget) {
        const bool sameVol = QStorageInfo(tempBase).rootPath().compare(QStorageInfo(outDir).rootPath(), Qt::CaseInsensitive) == 0;
        const qint64 needTemp = sameVol ? (file.size * 2 + 8 * 1024 * 1024) : (file.size + file.size / 4 + 4 * 1024 * 1024);
        if (const QString err = checkDiskSpace(tempBase, needTemp); !err.isEmpty()) {
            res.error = err;
            return res;
        }
    }
    if (const QString err = checkDiskSpace(outDir, file.size + 4 * 1024 * 1024); !err.isEmpty()) {
        res.error = err;
        return res;
    }

    QTemporaryDir tempDir(QDir(tempBase).filePath(QStringLiteral("litetext_sort_XXXXXX")));
    QByteArray defaultEol = "\n";
    bool seenEol = false;
    bool hadTrailingEol = false;

    std::vector<SortKey> run;
    qint64 largestRecord = 1;
    qint64 runBytes = 0;
    QVector<TempChunk> runFiles;
    qint64 currentTempBytes = 0;

    auto sortRun = [&] {
        std::stable_sort(run.begin(), run.end(), [&](const SortKey& a, const SortKey& b) {
            return compareKeys(a, b, options) < 0;
        });
        if (options.unique && !run.empty()) {
            std::vector<SortKey> deduped;
            deduped.reserve(run.size());
            deduped.push_back(std::move(run[0]));
            for (size_t i = 1; i < run.size(); ++i) {
                if (compareKeys(deduped.back(), run[i], options) != 0)
                    deduped.push_back(std::move(run[i]));
            }
            run.swap(deduped);
        }
    };

    auto spillRun = [&]() -> bool {
        if (run.empty()) return true;
        if (!tempDir.isValid()) {
            res.error = QStringLiteral("无法创建临时排序目录。");
            return false;
        }
        sortRun();
        const QString runPath = tempDir.filePath(QStringLiteral("run_%1.bin").arg(runFiles.size()));
        QFile out(runPath);
        if (!out.open(QIODevice::WriteOnly)) {
            res.error = QStringLiteral("无法写入临时排序分块：%1").arg(out.errorString());
            return false;
        }
        for (const auto& k : run) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            if (!writeBinRecord(out, k.raw)) {
                res.error = QStringLiteral("写入临时排序分块失败：%1").arg(out.errorString());
                return false;
            }
        }
        TempChunk chunk;
        if (!chunk.finish(out, res.error)) return false;
        currentTempBytes += chunk.bytes;
        res.tempPeakBytes = std::max(res.tempPeakBytes, currentTempBytes);
        runFiles.append(chunk);
        run.clear();
        runBytes = 0;
        return true;
    };

    const bool readOk = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
        ++res.inputLines;
        if (!seenEol && !lv.eol.isEmpty()) {
            defaultEol = lv.eol.toByteArray();
            seenEol = true;
        }
        hadTrailingEol = !lv.eol.isEmpty();
        SortKey k = makeSortKey(lv.body.toByteArray(), options);
        const qint64 recordBytes = k.raw.size() + k.folded.size() * 2 + qint64(sizeof(SortKey));
        largestRecord = std::max(largestRecord, recordBytes);
        runBytes += recordBytes;
        run.push_back(std::move(k));
        if (runBytes >= budget) return spillRun();
        return true;
    });
    if (!readOk) return res;

    // 全部数据在单个内存批次内：零临时文件直接写出。
    if (runFiles.isEmpty()) {
        sortRun();
        const auto saved = output.save(file, [&](const auto& writeChunk) {
            QByteArray buf;
            buf.reserve(512 * 1024);
            auto flush = [&] {
                if (buf.isEmpty()) return true;
                const bool ok = writeChunk(buf.constData(), int(buf.size()));
                buf.clear();
                return ok;
            };
            for (size_t i = 0; i < run.size(); ++i) {
                if (stop) { res.error = QStringLiteral("已取消"); return false; }
                if (i > 0) buf.append(defaultEol);
                buf.append(run[i].raw);
                ++res.outputLines;
                if (buf.size() >= 256 * 1024 && !flush()) return false;
            }
            if (!run.empty() && hadTrailingEol) buf.append(defaultEol);
            return flush();
        });
        if (saved.error != SaveError::None || !res.error.isEmpty()) {
            if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
            return res;
        }
        res.ok = true;
        return res;
    }

    if (!run.empty() && !spillRun()) return res;

    // 多路归并（超过 64 路时分轮归并，避免突破句柄数限制）。
    const int kMaxFanIn = int(std::clamp<qint64>(budget / largestRecord, 2, 64));
    int passId = 0;
    while (runFiles.size() > kMaxFanIn) {
        QVector<TempChunk> nextPass;
        for (int start = 0; start < runFiles.size(); start += kMaxFanIn) {
            const int end = std::min<int>(int(runFiles.size()), start + kMaxFanIn);
            if (end - start == 1) {
                nextPass.append(runFiles[start]);
                continue;
            }
            const QString mergedPath = tempDir.filePath(QStringLiteral("pass_%1_%2.bin").arg(passId).arg(start));
            QFile merged(mergedPath);
            if (!merged.open(QIODevice::WriteOnly)) {
                res.error = QStringLiteral("无法创建中间归并文件：%1").arg(merged.errorString());
                return res;
            }
            const bool ok = mergeRuns(runFiles, start, end, options, stop, res, [&](const QByteArray& raw) {
                if (writeBinRecord(merged, raw)) return true;
                res.error = QStringLiteral("写入中间归并文件失败。");
                return false;
            });
            if (!ok) return res;
            TempChunk chunk;
            if (!chunk.finish(merged, res.error)) return res;
            currentTempBytes += chunk.bytes;
            res.tempPeakBytes = std::max(res.tempPeakBytes, currentTempBytes);
            for (int r = start; r < end; ++r) {
                currentTempBytes -= runFiles[r].bytes;
                QFile::remove(runFiles[r].path);
            }
            nextPass.append(chunk);
        }
        runFiles = std::move(nextPass);
        ++passId;
    }

    const auto saved = output.save(file, [&](const auto& writeChunk) {
        QByteArray outBuf;
        outBuf.reserve(512 * 1024);
        auto flush = [&] {
            if (outBuf.isEmpty()) return true;
            const bool ok = writeChunk(outBuf.constData(), int(outBuf.size()));
            outBuf.clear();
            return ok;
        };
        const bool ok = mergeRuns(runFiles, 0, int(runFiles.size()), options, stop, res, [&](const QByteArray& raw) {
            if (res.outputLines > 0) outBuf.append(defaultEol);
            outBuf.append(raw);
            ++res.outputLines;
            return outBuf.size() < 256 * 1024 || flush();
        });
        if (!ok) return false;
        if (!options.unique && res.outputLines != res.inputLines) {
            res.error = QStringLiteral("排序前后行数不一致，已取消输出。");
            return false;
        }
        if (res.outputLines > 0 && hadTrailingEol) outBuf.append(defaultEol);
        return flush();
    });
    if (saved.error != SaveError::None || !res.error.isEmpty()) {
        if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
        return res;
    }
    res.ok = true;
    return res;
}

} // namespace litetext
