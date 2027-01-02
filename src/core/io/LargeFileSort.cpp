#include "LargeFileStream.h"
#include "core/text/DecimalKey.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <algorithm>
#include <memory>
#include <optional>
#include <queue>
#include <vector>
#include <cmath>

namespace litetext {

using namespace largefile;

namespace {

// 行长上限为 64 MiB，临时记录长度的高两位可保存换行类型。
enum class Ending : quint32 { None, Lf, Cr, CrLf };

Ending endingOf(QByteArrayView eol) {
    if (eol.isEmpty()) return Ending::None;
    if (eol.size() == 2) return Ending::CrLf;
    return eol[0] == '\r' ? Ending::Cr : Ending::Lf;
}

void appendEnding(QByteArray& buf, Ending eol) {
    if (eol == Ending::Cr || eol == Ending::CrLf) buf += '\r';
    if (eol == Ending::Lf || eol == Ending::CrLf) buf += '\n';
}

bool readBinRecord(TempInput& f, QByteArray& out, Ending& ending, bool& ioError) {
    quint32 len = 0;
    const qint64 gotLen = f.read(reinterpret_cast<char*>(&len), sizeof(len));
    if (gotLen == 0 && f.complete()) return false;
    ending = Ending(len >> 30);
    len &= 0x3fffffff;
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

bool writeBinRecord(QFile& f, QByteArrayView data, Ending ending) {
    const quint32 header = quint32(data.size()) | (quint32(ending) << 30);
    return f.write(reinterpret_cast<const char*>(&header), sizeof(header)) == sizeof(header) &&
           (data.isEmpty() || f.write(data.data(), data.size()) == data.size());
}

struct SortKey {
    QByteArray raw;
    DecimalKey num;
    bool numValid = false;
    Ending ending = Ending::None;
    QString folded;
};

SortKey makeSortKey(QByteArray raw, Ending ending, const ExternalSortOptions& opts) {
    SortKey k;
    k.ending = ending;
    k.raw = std::move(raw);
    if (opts.numeric) {
        bool ok = false;
        const QString text = decodeBody(k.raw).trimmed();
        const double v = text.toDouble(&ok);
        k.numValid = ok && std::isfinite(v);
        if (k.numValid) {
            k.num = parseDecimalKey(text);
            if (!k.num.valid)
                k.num = parseDecimalKey(QString::number(v, 'g', 17));
            k.numValid = k.num.valid;
        }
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
            cmp = a.num.compare(b.num);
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
        Ending ending;
        bool ioErr = false;
        if (readBinRecord(*f, rec, ending, ioErr)) heap.push({r - start, makeSortKey(std::move(rec), ending, options)});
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
            if (!writeRecord(top.key)) return false;
            if (options.unique) {
                prevKey = std::move(top.key);
                hasPrev = true;
            }
        }
        QByteArray nextRec;
        Ending ending;
        bool ioErr = false;
        if (readBinRecord(*inputs[size_t(top.idx)], nextRec, ending, ioErr))
            heap.push({top.idx, makeSortKey(std::move(nextRec), ending, options)});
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
    if (FileIO::isSameFile(file.path, outputPath)) {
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

    std::unique_ptr<QTemporaryDir> tempDir;
    auto ensureTempDir = [&]() -> bool {
        if (tempDir) return tempDir->isValid();
        tempDir = std::make_unique<QTemporaryDir>(QDir(tempBase).filePath(QStringLiteral("litetext_sort_XXXXXX")));
        return tempDir->isValid();
    };
    std::optional<SortKey> lastKey;
    bool hadTrailingEol = false;
    qint64 emptyRows = 0;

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
        if (!run.empty()) {
            const int order = lastKey ? compareKeys(*lastKey, run.back(), options) : -1;
            // 等价键去重时保留首次出现的行，否则最后一条才是最终输出的末行。
            if (order < 0 || (order == 0 && !options.unique)) lastKey = run.back();
        }
    };

    auto spillRun = [&]() -> bool {
        if (run.empty()) return true;
        if (!ensureTempDir()) {
            res.error = QStringLiteral("无法创建临时排序目录。");
            return false;
        }
        sortRun();
        const QString runPath = tempDir->filePath(QStringLiteral("run_%1.bin").arg(runFiles.size()));
        QFile out(runPath);
        if (!out.open(QIODevice::WriteOnly)) {
            res.error = QStringLiteral("无法写入临时排序分块：%1").arg(out.errorString());
            return false;
        }
        for (const auto& k : run) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            if (!writeBinRecord(out, k.raw, k.ending)) {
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
        hadTrailingEol = !lv.eol.isEmpty();
        if (lv.body.isEmpty() && (!options.unique || emptyRows == 0)) ++emptyRows;
        SortKey k = makeSortKey(lv.body.toByteArray(), endingOf(lv.eol), options);
        const qint64 recordBytes = k.raw.size() + k.folded.size() * 2 + qint64(sizeof(SortKey));
        largestRecord = std::max(largestRecord, recordBytes);
        runBytes += recordBytes;
        run.push_back(std::move(k));
        if (runBytes >= budget) return spillRun();
        return true;
    });
    if (!readOk) return res;

    // 延后一行输出分隔符。连续 CR 空行同样暂缓写出，防止后方 LF 空行交换时与前序 CR 融合成 CRLF。
    Ending pending = Ending::None;
    qint64 deferredCr = 0;
    auto flushDeferredCr = [&](QByteArray& buf, const std::function<bool()>& flush) -> bool {
        while (deferredCr > 0) {
            const qint64 n = std::min<qint64>(deferredCr, 64 * 1024);
            buf.append(qsizetype(n), '\r');
            deferredCr -= n;
            if (buf.size() >= 256 * 1024 && !flush()) return false;
        }
        return true;
    };
    auto appendRow = [&](QByteArray& buf, const SortKey& key, const std::function<bool()>& flush) -> bool {
        auto ending = key.ending == Ending::None ? lastKey->ending : key.ending;
        if (key.raw.isEmpty()) {
            const bool writeEnding = --emptyRows > 0 || hadTrailingEol || !lastKey->raw.isEmpty();
            if (pending == Ending::Cr && ending == Ending::Cr) {
                ++deferredCr;
                ++res.outputLines;
                return true;
            }
            if (writeEnding && pending == Ending::Cr && ending == Ending::Lf) {
                appendEnding(buf, Ending::Lf);
                ++res.outputLines;
                return true;
            }
        }
        if (!flushDeferredCr(buf, flush)) return false;
        appendEnding(buf, pending);
        buf.append(key.raw);
        pending = ending;
        ++res.outputLines;
        return true;
    };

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
                if (!appendRow(buf, run[i], flush)) return false;
                if (buf.size() >= 256 * 1024 && !flush()) return false;
            }
            if (!flushDeferredCr(buf, flush)) return false;
            if (hadTrailingEol) appendEnding(buf, pending);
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
            if (!ensureTempDir()) {
                res.error = QStringLiteral("无法创建临时排序目录。");
                return res;
            }
            const QString mergedPath = tempDir->filePath(QStringLiteral("pass_%1_%2.bin").arg(passId).arg(start));
            QFile merged(mergedPath);
            if (!merged.open(QIODevice::WriteOnly)) {
                res.error = QStringLiteral("无法创建中间归并文件：%1").arg(merged.errorString());
                return res;
            }
            const bool ok = mergeRuns(runFiles, start, end, options, stop, res, [&](const SortKey& key) {
                if (writeBinRecord(merged, key.raw, key.ending)) return true;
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
        const bool ok = mergeRuns(runFiles, 0, int(runFiles.size()), options, stop, res, [&](const SortKey& key) {
            if (!appendRow(outBuf, key, flush)) return false;
            return outBuf.size() < 256 * 1024 || flush();
        });
        if (!ok) return false;
        if (!options.unique && res.outputLines != res.inputLines) {
            res.error = QStringLiteral("排序前后行数不一致，已取消输出。");
            return false;
        }
        if (!flushDeferredCr(outBuf, flush)) return false;
        if (hadTrailingEol) appendEnding(outBuf, pending);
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
