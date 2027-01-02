#include "LargeFileStream.h"
#include "core/text/LiteralMatcher.h"
#include <QRegularExpression>
#include <algorithm>

namespace litetext {

using namespace largefile;

namespace {

constexpr qint64 kMaxPatchAddedBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxPatchEdits = 200'000;

// 顺序拼接原文区间与替换内容，最后统一绑定共享字节池并重建索引。
class ReplacementPatch {
public:
    ReplacementPatch(const PagedFile& source, LargeReplaceResult& result) : file(source), res(result) {}

    void appendOriginalRange(qint64 from, qint64 to) {
        if (to <= from) return;
        while (srcIdx < file.pieces.size() && srcStart + file.pieces[srcIdx].length <= from) {
            srcStart += file.pieces[srcIdx].length;
            ++srcIdx;
        }
        qint64 cursor = from;
        while (cursor < to && srcIdx < file.pieces.size()) {
            const auto& p = file.pieces[srcIdx];
            const qint64 pEnd = srcStart + p.length;
            const qint64 a = std::max(cursor, srcStart);
            const qint64 b = std::min(to, pEnd);
            if (a < b) {
                const qint64 len = b - a;
                const qint64 off = p.offset + (a - srcStart);
                if (!outPieces.isEmpty() && outPieces.last().added.isEmpty() && p.added.isEmpty() &&
                    piecePoolIdx.last() < 0 && outPieces.last().offset + outPieces.last().length == off) {
                    outPieces.last().length += len;
                } else {
                    outPieces.append({off, len, p.added});
                    piecePoolIdx.append(-1);
                }
                newSize += len;
                cursor = b;
            }
            if (cursor >= pEnd) {
                srcStart = pEnd;
                ++srcIdx;
            }
        }
    }

    bool appendAddedBytes(const QByteArray& bytes, bool sharedLiteral = false) {
        if (bytes.isEmpty()) return true;
        if (totalAdded + bytes.size() > kMaxPatchAddedBytes) {
            res.exceededInMemoryLimit = true;
            res.error = QStringLiteral("替换新增内容超过 64 MiB，请改用「流式替换并导出到文件」。");
            return false;
        }
        totalAdded += bytes.size();
        if (sharedLiteral) {
            outPieces.append({0, bytes.size(), bytes});
            piecePoolIdx.append(-1);
            newSize += bytes.size();
            return true;
        }
        constexpr qsizetype kPoolCap = 1024 * 1024;
        if (pools.isEmpty() || pools.last().size() + bytes.size() > kPoolCap) {
            QByteArray pool;
            pool.reserve(std::max<qsizetype>(kPoolCap, bytes.size()));
            pools.append(std::move(pool));
        }
        const qsizetype idx = pools.size() - 1;
        const qint64 off = pools[idx].size();
        pools[idx].append(bytes);
        outPieces.append({off, bytes.size(), {}});
        piecePoolIdx.append(idx);
        newSize += bytes.size();
        return true;
    }

    void finish() {
        for (qsizetype i = 0; i < outPieces.size(); ++i) {
            if (piecePoolIdx[i] >= 0) outPieces[i].added = pools[piecePoolIdx[i]];
        }
        res.patched = file;
        res.patched.pieces = std::move(outPieces);
        res.patched.size = newSize;
        res.patched.rebuildPieceIndex();
        res.appliedInMemory = true;
    }

private:
    const PagedFile& file;
    LargeReplaceResult& res;
    QVector<PagedFile::Piece> outPieces;
    QVector<qsizetype> piecePoolIdx;
    QVector<QByteArray> pools;
    qsizetype srcIdx = 0;
    qint64 srcStart = 0;
    qint64 newSize = 0;
    qint64 totalAdded = 0;
};

// 字面量按块扫描，正则按行扫描。两者共用相同的内存上限与流式写出逻辑。
struct ReplacementPass {
    const PagedFile& file;
    const std::atomic<bool>& stop;
    const LargeFileOps::Progress& onProgress;
    LargeReplaceResult& res;
    ReplacementPatch& patch;
    const PagedFile::Sink& sink;
    QByteArray outBuf;

    bool recordMatch() {
        ++res.replacedCount;
        if (sink || res.replacedCount <= kMaxPatchEdits) return true;
        res.exceededInMemoryLimit = true;
        res.error = QStringLiteral("命中超过 20 万处，请改用「流式替换并导出到文件」。");
        return false;
    }

    bool flushOut() {
        if (outBuf.isEmpty()) return true;
        const bool ok = sink(outBuf.constData(), int(outBuf.size()));
        outBuf.clear();
        return ok;
    }

    bool writeOut(const char* ptr, qint64 len) {
        if (len <= 0) return true;
        if (outBuf.size() + len < 256 * 1024) {
            outBuf.append(ptr, qsizetype(len));
            return true;
        }
        if (!flushOut()) return false;
        while (len > 0) {
            const int chunk = int(std::min<qint64>(len, FileIO::kStreamChunkSize));
            if (!sink(ptr, chunk)) return false;
            ptr += chunk;
            len -= chunk;
        }
        return true;
    }

    bool finish(qint64 lastOrig) {
        if (sink) return flushOut();
        patch.appendOriginalRange(lastOrig, file.size);
        return true;
    }

    bool replaceLiteral(const QByteArray& needleUtf8, const QByteArray& replUtf8, bool matchCase) {
        // 任意行长均支持：4 MiB 重叠块扫描，逐块匹配并输出或构建 Piece Table。
        const qint64 overlap = matchCase ? needleUtf8.size() : needleUtf8.size() * 12 + 4;
        constexpr qint64 kBlock = 4 * 1024 * 1024;
        Utf8StreamValidator validator;
        qint64 cursor = 0, consumed = 0, lastOrig = 0;
        while (!stop && cursor < file.size) {
            const qint64 blockEnd = std::min<qint64>(file.size, cursor + kBlock);
            const qint64 readEnd = std::min<qint64>(file.size, blockEnd + overlap);
            const auto bytes = file.read(cursor, readEnd - cursor);
            if (bytes.size() != readEnd - cursor) {
                res.error = QStringLiteral("源文件已变化或读取失败。");
                return false;
            }
            const int n = int(blockEnd - cursor);
            if (std::memchr(bytes.constData(), 0, size_t(n)) ||
                !validator.feed(reinterpret_cast<const uint8_t*>(bytes.constData()), n, cursor)) {
                res.error = QStringLiteral("源文件含非法 UTF-8 或空字节，替换已取消。");
                return false;
            }
            qsizetype skip = qsizetype(std::max<qint64>(0, consumed - cursor));
            if (!matchCase)
                while (skip < bytes.size() && (static_cast<unsigned char>(bytes.at(skip)) & 0xc0) == 0x80) ++skip;
            if (skip < bytes.size()) {
                bool okScan = true;
                scanLiteralMatches(QByteArrayView(bytes).sliced(skip), needleUtf8, matchCase,
                    [&](int64_t a, int64_t b) {
                        const qint64 mStart = cursor + skip + a;
                        const qint64 mEnd = cursor + skip + b;
                        if (mStart >= blockEnd) return false;
                        okScan = recordMatch();
                        if (!okScan) return false;
                        if (sink) {
                            if (mStart > lastOrig)
                                okScan = writeOut(bytes.constData() + (lastOrig - cursor), mStart - lastOrig);
                            if (okScan) okScan = writeOut(replUtf8.constData(), replUtf8.size());
                        } else {
                            patch.appendOriginalRange(lastOrig, mStart);
                            okScan = patch.appendAddedBytes(replUtf8, true);
                        }
                        if (!okScan) return false;
                        lastOrig = mEnd;
                        consumed = mEnd;
                        return true;
                    }, &stop);
                if (!okScan) return false;
            }
            if (sink && lastOrig < blockEnd) {
                if (!writeOut(bytes.constData() + (lastOrig - cursor), blockEnd - lastOrig)) return false;
                lastOrig = blockEnd;
            }
            cursor = blockEnd;
            if (onProgress) onProgress(cursor, file.size);
        }
        if (stop) { res.error = QStringLiteral("已取消"); return false; }
        if (!validator.finish(cursor)) {
            res.error = QStringLiteral("源文件尾部 UTF-8 字符不完整。");
            return false;
        }
        return finish(lastOrig);
    }

    bool replaceRegex(const QRegularExpression& re, const QString& replacement) {
        qint64 lastOrig = 0;
        auto writeText = [&](QStringView part) {
            while (!part.isEmpty()) {
                if (stop) { res.error = QStringLiteral("已取消"); return false; }
                auto n = std::min<qsizetype>(part.size(), 64 * 1024);
                if (n < part.size() && part[n - 1].isHighSurrogate()) --n;
                const auto bytes = part.left(n).toUtf8();
                if (!writeOut(bytes.constData(), bytes.size())) return false;
                part = part.sliced(n);
            }
            return true;
        };
        const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
            const QString lineStr = decodeBody(lv.body);
            auto it = re.globalMatch(lineStr);
            if (!it.isValid()) {
                res.error = QStringLiteral("正则匹配中止，请简化表达式");
                return false;
            }
            if (!it.hasNext()) {
                if (sink) {
                    if (!writeOut(lv.body.constData(), lv.body.size())) return false;
                    if (!writeOut(lv.eol.constData(), lv.eol.size())) return false;
                }
                return true;
            }
            qsizetype lastChar = 0;
            qint64 bytePos = lv.byteStart;
            while (it.hasNext()) {
                if (stop) { res.error = QStringLiteral("已取消"); return false; }
                const auto m = it.next();
                const auto begin = m.capturedStart(), end = m.capturedEnd();
                if (!recordMatch()) return false;
                if (sink) {
                    if (!writeText(QStringView(lineStr).sliced(lastChar, begin - lastChar)) ||
                        !data::streamReplacement(replacement, m, res.error, writeText)) return false;
                } else {
                    const QString repl = data::expandReplacement(replacement, m, res.error);
                    if (!res.error.isEmpty()) return false;
                    const qint64 gapBytes = QStringView(lineStr).sliced(lastChar, begin - lastChar).toUtf8().size();
                    const qint64 matchBytes = m.capturedView().toUtf8().size();
                    const qint64 mStart = bytePos + gapBytes;
                    const qint64 mEnd = mStart + matchBytes;
                    patch.appendOriginalRange(lastOrig, mStart);
                    if (!patch.appendAddedBytes(repl.toUtf8())) return false;
                    lastOrig = mEnd;
                    bytePos = mEnd;
                }
                lastChar = end;
            }
            if (!it.isValid()) {
                res.error = QStringLiteral("正则匹配中止，请简化表达式");
                return false;
            }
            if (sink) {
                if (!writeText(QStringView(lineStr).mid(lastChar))) return false;
                if (!writeOut(lv.eol.constData(), lv.eol.size())) return false;
            }
            return true;
        });
        return ok && finish(lastOrig);
    }
};

} // namespace

LargeReplaceResult LargeFileOps::replaceAll(const PagedFile& file,
                                            const QString& pattern,
                                            const QString& replacement,
                                            bool regex,
                                            bool matchCase,
                                            const QString& outputPath,
                                            const std::atomic<bool>& stop,
                                            const Progress& onProgress) {
    LargeReplaceResult res;
    const GuardedOutput output(outputPath, stop);
    if (pattern.isEmpty()) {
        res.error = QStringLiteral("查找内容不能为空。");
        return res;
    }
    if (replacement.contains(QChar::Null) || !replacement.isValidUtf16()) {
        res.error = QStringLiteral("替换内容包含空字符或无效 Unicode 代理对。");
        return res;
    }
    if (!file.unchanged()) {
        res.error = QStringLiteral("源文件已变化，请重新加载。");
        return res;
    }
    const bool toFile = !outputPath.isEmpty();
    if (toFile && FileIO::canonicalPathKey(file.path) == FileIO::canonicalPathKey(outputPath)) {
        res.error = QStringLiteral("导出目标不能与源文件相同。");
        return res;
    }

    QRegularExpression re;
    if (regex) {
        QRegularExpression::PatternOptions opts =
            QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
        if (!matchCase) opts |= QRegularExpression::CaseInsensitiveOption;
        re = QRegularExpression(pattern, opts);
        if (!re.isValid()) {
            res.error = QStringLiteral("正则位置 %1 · %2").arg(re.patternErrorOffset()).arg(re.errorString());
            return res;
        }
    }

    ReplacementPatch patch(file, res);
    auto runPipeline = [&](const PagedFile::Sink& sink) {
        ReplacementPass pass{file, stop, onProgress, res, patch, sink, {}};
        if (sink) pass.outBuf.reserve(512 * 1024);
        if (regex) return pass.replaceRegex(re, replacement);
        return pass.replaceLiteral(pattern.toUtf8(), replacement.toUtf8(), matchCase);
    };

    if (toFile) {
        const auto saved = output.save(file, runPipeline);
        if (saved.error != SaveError::None && res.error.isEmpty())
            res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
        return res;
    }

    if (!runPipeline({})) return res;
    if (!file.unchanged()) {
        res.error = QStringLiteral("源文件已变化，未应用替换。");
        return res;
    }
    patch.finish();
    return res;
}

} // namespace litetext
