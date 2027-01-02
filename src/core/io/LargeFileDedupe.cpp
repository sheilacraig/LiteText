#include "LargeFileStream.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <algorithm>
#include <memory>
#include <queue>
#include <vector>

namespace litetext {

using namespace largefile;

namespace {

constexpr qint64 kMaxKeyBytes = 3 * kMaxLineBytes;

struct DedupeBuckets {
    const QTemporaryDir& tempDir;
    const std::atomic<bool>& stop;
    ExternalOpResult& res;
    const qint64 budget;
    const qint64 tempBytes;
    const qint64 totalLines;
    uint64_t* dupBits;
    int subSeq = 0;

    // 深度上限兜底：按 (key, lineIdx) 外部归并排序去重，确保即便极端哈希碰撞也严格遵守内存预算。
    bool dedupeBucketByExternalSort(TempInput& bf) {
        if (!bf.seek(0)) {
            res.error = QStringLiteral("临时哈希桶重读失败。");
            return false;
        }
        struct Rec {
            quint64 lineIdx = 0;
            QByteArray key;
        };
        auto recLess = [](const Rec& a, const Rec& b) {
            const int c = a.key.compare(b.key);
            return c != 0 ? (c < 0) : (a.lineIdx < b.lineIdx);
        };
        QVector<TempChunk> sortRuns;
        std::vector<Rec> batch;
        qint64 largestKey = 1;
        qint64 batchBytes = 0;
        auto spillBatch = [&]() -> bool {
            if (batch.empty()) return true;
            std::sort(batch.begin(), batch.end(), recLess);
            const QString rp = tempDir.filePath(QStringLiteral("fb_%1_%2.bin").arg(++subSeq).arg(sortRuns.size()));
            QFile out(rp);
            if (!out.open(QIODevice::WriteOnly)) {
                res.error = QStringLiteral("无法写入去重兜底分块：%1").arg(out.errorString());
                return false;
            }
            for (const auto& rec : batch) {
                const quint32 l = quint32(rec.key.size());
                if (out.write(reinterpret_cast<const char*>(&rec.lineIdx), sizeof(rec.lineIdx)) != sizeof(rec.lineIdx) ||
                    out.write(reinterpret_cast<const char*>(&l), sizeof(l)) != sizeof(l) ||
                    (l > 0 && out.write(rec.key.constData(), qint64(l)) != qint64(l))) {
                    res.error = QStringLiteral("写入去重兜底分块失败：%1").arg(out.errorString());
                    return false;
                }
            }
            TempChunk chunk;
            if (!chunk.finish(out, res.error)) return false;
            res.tempPeakBytes = std::max(res.tempPeakBytes, tempBytes + chunk.bytes);
            sortRuns.append(chunk);
            batch.clear();
            batchBytes = 0;
            return true;
        };
        quint64 lineIdx = 0;
        quint32 len = 0;
        while (true) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            const qint64 nIdx = bf.read(reinterpret_cast<char*>(&lineIdx), sizeof(lineIdx));
            if (nIdx == 0 && bf.complete()) break;
            if (nIdx != sizeof(lineIdx) || bf.read(reinterpret_cast<char*>(&len), sizeof(len)) != sizeof(len) ||
                qint64(len) > kMaxKeyBytes) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            QByteArray k(qsizetype(len), Qt::Uninitialized);
            if (len > 0 && bf.read(k.data(), qint64(len)) != qint64(len)) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            largestKey = std::max<qint64>(largestKey, k.size());
            batchBytes += k.size() + qint64(sizeof(Rec)) + 32;
            batch.push_back({lineIdx, std::move(k)});
            if (batchBytes >= budget && !spillBatch()) return false;
        }
        if (!spillBatch()) return false;
        // 守卫早于各轮输入句柄构造，失败或取消时先关闭所有句柄，再删除临时文件。
        const auto cleanupRuns = qScopeGuard([&] {
            for (const auto& rp : sortRuns) QFile::remove(rp.path);
        });
        auto readRec = [&](TempInput& rf, Rec& out, bool& ioErr) -> bool {
            const qint64 nIdx = rf.read(reinterpret_cast<char*>(&out.lineIdx), sizeof(out.lineIdx));
            if (nIdx == 0 && rf.complete()) return false;
            quint32 l = 0;
            if (nIdx != sizeof(out.lineIdx) || rf.read(reinterpret_cast<char*>(&l), sizeof(l)) != sizeof(l) ||
                qint64(l) > kMaxKeyBytes) {
                ioErr = true;
                return false;
            }
            out.key.resize(qsizetype(l));
            if (l > 0 && rf.read(out.key.data(), qint64(l)) != qint64(l)) {
                ioErr = true;
                return false;
            }
            return true;
        };
        // 若分块数超 64，先分轮归并缩减路数。
        const int kMaxFan = int(std::clamp<qint64>(budget / largestKey, 2, 64));
        while (sortRuns.size() > kMaxFan) {
            QVector<TempChunk> next;
            for (int st = 0; st < sortRuns.size(); st += kMaxFan) {
                const int ed = std::min<int>(int(sortRuns.size()), st + kMaxFan);
                if (ed - st == 1) { next.append(sortRuns[st]); continue; }
                const QString mp = tempDir.filePath(QStringLiteral("fbm_%1.bin").arg(++subSeq));
                QFile mout(mp);
                if (!mout.open(QIODevice::WriteOnly)) { res.error = QStringLiteral("无法创建去重归并分块。"); return false; }
                struct HItem { int idx; Rec rec; };
                auto hcmp = [&](const HItem& a, const HItem& b) { return recLess(b.rec, a.rec); };
                std::priority_queue<HItem, std::vector<HItem>, decltype(hcmp)> pq(hcmp);
                std::vector<std::unique_ptr<TempInput>> ins;
                for (int r = st; r < ed; ++r) {
                    auto f = std::make_unique<TempInput>(sortRuns[r]);
                    if (!f->openChecked()) { res.error = QStringLiteral("无法读取去重归并分块。"); return false; }
                    Rec rec;
                    bool ioErr = false;
                    if (readRec(*f, rec, ioErr)) pq.push({r - st, std::move(rec)});
                    if (ioErr) { res.error = QStringLiteral("去重归并分块损坏。"); return false; }
                    ins.push_back(std::move(f));
                }
                while (!pq.empty()) {
                    if (stop) { res.error = QStringLiteral("已取消"); return false; }
                    HItem top = pq.top();
                    pq.pop();
                    const quint32 l = quint32(top.rec.key.size());
                    if (mout.write(reinterpret_cast<const char*>(&top.rec.lineIdx), sizeof(top.rec.lineIdx)) != sizeof(top.rec.lineIdx) ||
                        mout.write(reinterpret_cast<const char*>(&l), sizeof(l)) != sizeof(l) ||
                        (l > 0 && mout.write(top.rec.key.constData(), qint64(l)) != qint64(l))) {
                        res.error = QStringLiteral("写入去重归并分块失败。"); return false;
                    }
                    Rec nr;
                    bool ioErr = false;
                    if (readRec(*ins[size_t(top.idx)], nr, ioErr)) pq.push({top.idx, std::move(nr)});
                    if (ioErr) { res.error = QStringLiteral("去重归并分块损坏。"); return false; }
                }
                TempChunk chunk;
                if (!chunk.finish(mout, res.error)) return false;
                ins.clear();
                for (int r = st; r < ed; ++r) QFile::remove(sortRuns[r].path);
                next.append(chunk);
            }
            sortRuns = std::move(next);
        }
        struct HItem { int idx; Rec rec; };
        auto hcmp = [&](const HItem& a, const HItem& b) { return recLess(b.rec, a.rec); };
        std::priority_queue<HItem, std::vector<HItem>, decltype(hcmp)> pq(hcmp);
        std::vector<std::unique_ptr<TempInput>> ins;
        for (int r = 0; r < sortRuns.size(); ++r) {
            auto f = std::make_unique<TempInput>(sortRuns[r]);
            if (!f->openChecked()) { res.error = QStringLiteral("无法读取去重兜底分块。"); return false; }
            Rec rec;
            bool ioErr = false;
            if (readRec(*f, rec, ioErr)) pq.push({r, std::move(rec)});
            if (ioErr) { res.error = QStringLiteral("去重兜底分块损坏。"); return false; }
            ins.push_back(std::move(f));
        }
        bool hasPrev = false;
        QByteArray prevKey;
        while (!pq.empty()) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            HItem top = pq.top();
            pq.pop();
            if (hasPrev && prevKey == top.rec.key) {
                if (top.rec.lineIdx < quint64(totalLines))
                    dupBits[size_t(top.rec.lineIdx >> 6)] |= (uint64_t{1} << (top.rec.lineIdx & 63));
            } else {
                prevKey = std::move(top.rec.key);
                hasPrev = true;
            }
            Rec nr;
            bool ioErr = false;
            if (readRec(*ins[size_t(top.idx)], nr, ioErr)) pq.push({top.idx, std::move(nr)});
            if (ioErr) { res.error = QStringLiteral("去重兜底分块损坏。"); return false; }
        }
        ins.clear();
        return true;
    }

    bool processBucket(const TempChunk& bucket, int depth, size_t seed) {
        if (stop) { res.error = QStringLiteral("已取消"); return false; }
        TempInput bf(bucket);
        if (!bf.openChecked()) {
            res.error = QStringLiteral("临时哈希桶缺失、长度不符或无法读取。");
            return false;
        }
        QSet<QByteArray> bucketSeen;
        qint64 seenBytes = 0;
        bool exceeded = false;
        quint64 lineIdx = 0;
        quint32 len = 0;
        quint32 exceededLen = 0;
        while (true) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            const qint64 nIdx = bf.read(reinterpret_cast<char*>(&lineIdx), sizeof(lineIdx));
            if (nIdx == 0 && bf.complete()) break;
            if (nIdx != sizeof(lineIdx) || bf.read(reinterpret_cast<char*>(&len), sizeof(len)) != sizeof(len) ||
                qint64(len) > kMaxKeyBytes) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            // 每行按真实长度分配紧凑缓冲，避免复用大缓冲把超额容量钉入 bucketSeen 绕过内存预算。
            QByteArray key(qsizetype(len), Qt::Uninitialized);
            if (len > 0 && bf.read(key.data(), qint64(len)) != qint64(len)) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            if (!bucketSeen.contains(key)) {
                seenBytes += key.size() + 48;
                if (seenBytes > budget) {
                    exceeded = true;
                    exceededLen = len;
                    break;
                }
                bucketSeen.insert(std::move(key));
            } else if (lineIdx < quint64(totalLines)) {
                dupBits[size_t(lineIdx >> 6)] |= (uint64_t{1} << (lineIdx & 63));
            }
        }
        if (!exceeded) {
            bf.close();
            QFile::remove(bucket.path);
            return true;
        }
        bucketSeen.clear();
        bucketSeen.squeeze();
        if (depth >= 4 || qint64(exceededLen) + 48 > budget) {
            res.usedExternalBucketFallback = true;
            const bool fbOk = dedupeBucketByExternalSort(bf);
            bf.close();
            QFile::remove(bucket.path);
            return fbOk;
        }
        ++res.subBucketSplits;
        if (!bf.seek(0)) {
            res.error = QStringLiteral("临时哈希桶重读失败。");
            return false;
        }
        constexpr int kSubBuckets = 32;
        std::vector<std::unique_ptr<QFile>> subFiles(static_cast<size_t>(kSubBuckets));
        QVector<TempChunk> subChunks(kSubBuckets);
        const int groupId = ++subSeq;
        for (int s = 0; s < kSubBuckets; ++s) {
            const QString sp = tempDir.filePath(QStringLiteral("sub_%1_%2.bin").arg(groupId).arg(s));
            auto f = std::make_unique<QFile>(sp);
            if (!f->open(QIODevice::WriteOnly)) {
                res.error = QStringLiteral("无法创建临时子桶文件：%1").arg(f->errorString());
                return false;
            }
            subFiles[size_t(s)] = std::move(f);
        }
        QByteArray subKey;
        while (true) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            const qint64 nIdx = bf.read(reinterpret_cast<char*>(&lineIdx), sizeof(lineIdx));
            if (nIdx == 0 && bf.complete()) break;
            if (nIdx != sizeof(lineIdx) || bf.read(reinterpret_cast<char*>(&len), sizeof(len)) != sizeof(len) ||
                qint64(len) > kMaxKeyBytes) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            subKey.resize(qsizetype(len));
            if (len > 0 && bf.read(subKey.data(), qint64(len)) != qint64(len)) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            const size_t s = size_t(qHash(subKey, seed) % size_t(kSubBuckets));
            auto& sf = *subFiles[s];
            if (sf.write(reinterpret_cast<const char*>(&lineIdx), sizeof(lineIdx)) != sizeof(lineIdx) ||
                sf.write(reinterpret_cast<const char*>(&len), sizeof(len)) != sizeof(len) ||
                (len > 0 && sf.write(subKey.constData(), qint64(len)) != qint64(len))) {
                res.error = QStringLiteral("写入临时子桶失败：%1").arg(sf.errorString());
                return false;
            }
        }
        bf.close();
        qint64 subTotal = 0;
        for (int s = 0; s < kSubBuckets; ++s) {
            if (!subChunks[s].finish(*subFiles[size_t(s)], res.error)) return false;
            subTotal += subChunks[s].bytes;
        }
        subFiles.clear();
        if (subTotal != bucket.bytes) {
            res.error = QStringLiteral("临时哈希桶重新分区后长度不符。");
            return false;
        }
        QFile::remove(bucket.path);
        res.tempPeakBytes = std::max(res.tempPeakBytes, tempBytes + subTotal);
        for (int s = 0; s < kSubBuckets; ++s) {
            if (!processBucket(subChunks[s], depth + 1, seed * 1315423911u + 2654435761u))
                return false;
        }
        return true;
    }
};

} // namespace

ExternalOpResult LargeFileOps::dedupeExternal(const PagedFile& file,
                                              const QString& outputPath,
                                              const ExternalDedupeOptions& options,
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
    const QString outDir = QFileInfo(outputPath).absolutePath();
    if (const QString err = checkDiskSpace(outDir, file.size + 4 * 1024 * 1024); !err.isEmpty()) {
        res.error = err;
        return res;
    }

    const qint64 budget = std::max<qint64>(4 * 1024, options.memoryBudgetBytes);
    auto makeKey = [&](QByteArrayView body) -> QByteArray {
        return options.caseSensitive ? body.toByteArray() : decodeBody(body).toCaseFolded().toUtf8();
    };

    // 快速路径：先尝试在内存预算内单遍保序去重；一旦超过预算则平滑切换到外部哈希分桶。
    bool spilled = false;
    {
        QSet<QByteArray> seen;
        qint64 approxBytes = 0;
        qint64 inLines = 0, outLines = 0;
        const auto saved = output.save(file, [&](const auto& writeChunk) {
            QByteArray outBuf;
            outBuf.reserve(512 * 1024);
            auto flush = [&] {
                if (outBuf.isEmpty()) return true;
                const bool ok = writeChunk(outBuf.constData(), int(outBuf.size()));
                outBuf.clear();
                return ok;
            };
            bool prevEndedWithCr = false;
            const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
                ++inLines;
                QByteArray key = makeKey(lv.body);
                if (!seen.contains(key)) {
                    approxBytes += key.size() + 48;
                    if (approxBytes > budget) {
                        spilled = true;
                        return false;
                    }
                    seen.insert(std::move(key));
                    ++outLines;
                    outBuf.append(lv.body.constData(), lv.body.size());
                    if (prevEndedWithCr && lv.body.isEmpty() && lv.eol == "\n") {
                        outBuf.append("\r\n", 2);
                        prevEndedWithCr = false;
                    } else {
                        outBuf.append(lv.eol.constData(), lv.eol.size());
                        prevEndedWithCr = lv.eol == "\r";
                    }
                    if (outBuf.size() >= 256 * 1024 && !flush()) return false;
                }
                return true;
            });
            return ok && flush();
        });
        if (!spilled) {
            res.inputLines = inLines;
            res.outputLines = outLines;
            if (saved.error != SaveError::None || !res.error.isEmpty()) {
                if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
                return res;
            }
            res.ok = true;
            return res;
        }
    }

    // 外部两遍哈希分桶去重：保持 100% 原始行序与原始行尾，内存有界。
    res.error.clear();
    const QString tempBase = resolveTempBase(options.tempDir, outputPath);
    const bool sameVol = QStorageInfo(tempBase).rootPath().compare(QStorageInfo(outDir).rootPath(), Qt::CaseInsensitive) == 0;
    const qint64 needTemp = sameVol ? (file.size * 2 + 8 * 1024 * 1024) : (file.size + file.size / 4 + 4 * 1024 * 1024);
    if (const QString err = checkDiskSpace(tempBase, needTemp); !err.isEmpty()) {
        res.error = err;
        return res;
    }
    QTemporaryDir tempDir(QDir(tempBase).filePath(QStringLiteral("litetext_dedupe_XXXXXX")));
    if (!tempDir.isValid()) {
        res.error = QStringLiteral("无法创建临时去重目录。");
        return res;
    }
    const int buckets = int(std::clamp<qint64>(file.size / std::max<qint64>(1, budget / 2) + 16, 16, 128));
    std::vector<std::unique_ptr<QFile>> bucketFiles(static_cast<size_t>(buckets));
    QVector<TempChunk> bucketChunks(buckets);
    for (int b = 0; b < buckets; ++b) {
        const QString bp = tempDir.filePath(QStringLiteral("bucket_%1.bin").arg(b));
        auto f = std::make_unique<QFile>(bp);
        if (!f->open(QIODevice::WriteOnly)) {
            res.error = QStringLiteral("无法创建临时哈希桶文件：%1").arg(f->errorString());
            return res;
        }
        bucketFiles[size_t(b)] = std::move(f);
    }

    qint64 totalLines = 0;
    const bool pass1Ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
        const quint64 lineIdx = quint64(lv.lineNumber - 1);
        ++totalLines;
        const QByteArray key = makeKey(lv.body);
        if (key.size() > kMaxKeyBytes) {
            res.error = QStringLiteral("去重键过长，已取消操作。");
            return false;
        }
        const size_t b = size_t(qHash(key) % size_t(buckets));
        auto& bf = *bucketFiles[b];
        const quint32 len = quint32(key.size());
        if (bf.write(reinterpret_cast<const char*>(&lineIdx), sizeof(lineIdx)) != sizeof(lineIdx) ||
            bf.write(reinterpret_cast<const char*>(&len), sizeof(len)) != sizeof(len) ||
            (len > 0 && bf.write(key.constData(), qint64(len)) != qint64(len))) {
            res.error = QStringLiteral("写入临时哈希桶失败：%1").arg(bf.errorString());
            return false;
        }
        return true;
    });
    if (!pass1Ok) return res;
    qint64 tempBytes = 0;
    for (int b = 0; b < buckets; ++b) {
        if (!bucketChunks[b].finish(*bucketFiles[size_t(b)], res.error)) return res;
        tempBytes += bucketChunks[b].bytes;
    }
    bucketFiles.clear();
    res.tempPeakBytes = tempBytes;

    // 逐桶识别重复行号并记录在紧凑位图中（每 1 亿行仅占 12.5 MiB）。
    // 若单桶唯一键超出内存预算，自动用新哈希种子递归再分区（最多 4 层），保证 20–50 GB 高基数仍严守内存上限。
    const qint64 words = (totalLines + 63) / 64;
    const qint64 bitBytes = words * qint64(sizeof(uint64_t));
    std::vector<uint64_t> small;
    QTemporaryFile backing(tempDir.filePath("lines-XXXXXX"));
    uchar* mappedBits = nullptr;
    uint64_t* dupBits = nullptr;
    const auto unmapBacking = qScopeGuard([&] {
        if (mappedBits) backing.unmap(mappedBits);
    });
    if (bitBytes <= std::min<qint64>(budget, 64 * 1024 * 1024)) {
        small.resize(size_t(words));
        dupBits = small.data();
    } else {
        // 超大位图由磁盘文件承载，避免为每一行提交匿名内存。
        if (!backing.open() || !backing.resize(bitBytes) ||
            !(mappedBits = backing.map(0, bitBytes))) {
            res.error = QStringLiteral("无法创建去重位图，请检查临时目录可用空间。");
            return res;
        }
        dupBits = reinterpret_cast<uint64_t*>(mappedBits);
        res.tempPeakBytes += bitBytes;
    }
    DedupeBuckets dedupe{tempDir, stop, res, budget, tempBytes, totalLines, dupBits};
    for (int b = 0; b < buckets; ++b) {
        if (!dedupe.processBucket(bucketChunks[b], 0, 0x9e3779b9u)) return res;
    }

    // Pass 3: 按原顺序流式写出所有非重复行。
    res.inputLines = totalLines;
    const auto saved = output.save(file, [&](const auto& writeChunk) {
        QByteArray outBuf;
        outBuf.reserve(512 * 1024);
        auto flush = [&] {
            if (outBuf.isEmpty()) return true;
            const bool ok = writeChunk(outBuf.constData(), int(outBuf.size()));
            outBuf.clear();
            return ok;
        };
        bool prevEndedWithCr = false;
        const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
            const quint64 idx = quint64(lv.lineNumber - 1);
            if (idx < quint64(totalLines) && ((dupBits[size_t(idx >> 6)] >> (idx & 63)) & 1u)) return true;
            ++res.outputLines;
            outBuf.append(lv.body.constData(), lv.body.size());
            if (prevEndedWithCr && lv.body.isEmpty() && lv.eol == "\n") {
                outBuf.append("\r\n", 2);
                prevEndedWithCr = false;
            } else {
                outBuf.append(lv.eol.constData(), lv.eol.size());
                prevEndedWithCr = lv.eol == "\r";
            }
            return outBuf.size() < 256 * 1024 || flush();
        });
        return ok && flush();
    });
    if (saved.error != SaveError::None || !res.error.isEmpty()) {
        if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
        return res;
    }
    res.ok = true;
    return res;
}

} // namespace litetext
