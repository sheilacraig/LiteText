#include "LargeFileOps.h"
#include "FileIO.h"
#include "FrequencyCounter.h"
#include "Utf8Validator.h"
#include "core/text/LiteralMatcher.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QStorageInfo>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <queue>
#include <vector>

namespace litetext {
namespace {

constexpr qint64 kMaxLineBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxPatchAddedBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxPatchEdits = 200'000;
constexpr int kMaxSplitParts = 10'000;

// PagedFile 已剥离文件头。正文中任何位置的 U+FEFF 都必须保留，否则命中的字节位置会偏移。
QString decodeBody(QByteArrayView bytes) {
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom |
                                                 QStringConverter::Flag::Stateless);
    return decoder.decode(bytes);
}

// 开始处理时锁定目标版本。写临时文件前、提交前都验证取消信号和输入版本。
class GuardedOutput {
public:
    GuardedOutput(const QString& path, const std::atomic<bool>& stop)
        : path_(path), expected_(FileIO::queryDiskMeta(path)), stop_(stop) {}

    template<class Provider, class Check>
    SaveResult save(bool bom, Provider&& provide, Check&& unchanged) const {
        return FileIO::atomicSave(path_, bom, &expected_, provide, [&](SaveResult& err) {
            if (!stop_ && unchanged() && !stop_) return true;
            err.error = stop_ ? SaveError::Aborted : SaveError::ExternallyModified;
            err.errorMessage = stop_ ? QStringLiteral("已取消") : QStringLiteral("源文件发生变化，未提交输出。");
            return false;
        });
    }

    template<class Provider>
    SaveResult save(const PagedFile& file, Provider&& provide) const {
        return save(file.bom, provide, [&] { return file.unchanged(); });
    }
private:
    QString path_;
    FileDiskMeta expected_;
    const std::atomic<bool>& stop_;
};

struct LineView {
    qint64 byteStart = 0;
    qint64 lineNumber = 1; // 1-based
    QByteArrayView body;
    QByteArrayView eol;
};

// 流式按行读取 PagedFile，正确处理跨 2 MiB 块的 CRLF、单独 CR 与无尾换行。
template <typename OnLine>
bool streamLines(const PagedFile& file,
                 const std::atomic<bool>& stop,
                 QString& errorOut,
                 const LargeFileOps::Progress& onProgress,
                 OnLine&& onLine) {
    QByteArray carry;
    qint64 carryStart = 0;
    qint64 lineNo = 1;
    qint64 processed = 0;
    bool pendingCr = false;
    bool aborted = false;
    Utf8StreamValidator utf8;

    auto emitLine = [&](qint64 startByte, QByteArrayView body, QByteArrayView eol) -> bool {
        LineView lv{startByte, lineNo++, body, eol};
        if (!onLine(lv)) {
            aborted = true;
            return false;
        }
        return true;
    };

    const bool ok = file.stream(0, file.size, [&](const char* data, int n) {
        if (stop) return false;
        // 严格校验全文件 UTF-8 与二进制 NUL，绝不在中途静默替换损字。
        if (n > 0) {
            if (std::memchr(data, '\0', size_t(n)) != nullptr) {
                errorOut = QStringLiteral("偏移 %1 附近检测到二进制 NUL 字节，已中止操作以防静默损字。").arg(processed);
                aborted = true;
                return false;
            }
            if (!utf8.feed(reinterpret_cast<const uint8_t*>(data), size_t(n), processed)) {
                errorOut = QStringLiteral("偏移 %1 检测到无效 UTF-8 字节序列，已中止操作以防静默损字。").arg(utf8.errorOffset());
                aborted = true;
                return false;
            }
        }
        int i = 0;
        if (pendingCr) {
            pendingCr = false;
            if (n > 0 && data[0] == '\n') {
                if (!emitLine(carryStart, carry, "\r\n")) return false;
                carry.clear();
                carryStart = processed + 1;
                i = 1;
            } else {
                if (!emitLine(carryStart, carry, "\r")) return false;
                carry.clear();
                carryStart = processed;
            }
        }
        while (i < n) {
            if (stop) return false;
            const char* segStart = data + i;
            const int rem = n - i;
            // 寻找下一个 \r 或 \n
            int rel = -1;
            for (int k = 0; k < rem; ++k) {
                if (segStart[k] == '\n' || segStart[k] == '\r') {
                    rel = k;
                    break;
                }
            }
            if (rel < 0) {
                if (carry.size() + rem > kMaxLineBytes) {
                    errorOut = QStringLiteral("检测到超过 64 MiB 的超长单行，请先拆分文件或使用字面量查找。");
                    aborted = true;
                    return false;
                }
                if (carry.isEmpty()) carryStart = processed + i;
                carry.append(segStart, rem);
                i = n;
                break;
            }
            const char eolChar = segStart[rel];
            const qint64 lineStart = carry.isEmpty() ? (processed + i) : carryStart;
            if (eolChar == '\r' && i + rel + 1 == n) {
                if (carry.size() + rel > kMaxLineBytes) {
                    errorOut = QStringLiteral("检测到超过 64 MiB 的超长单行，请先拆分文件或使用字面量查找。");
                    aborted = true;
                    return false;
                }
                if (carry.isEmpty()) carryStart = processed + i;
                carry.append(segStart, rel);
                pendingCr = true;
                i = n;
                break;
            }
            const bool isCrLf = (eolChar == '\r' && segStart[rel + 1] == '\n');
            const QByteArrayView eolView = isCrLf ? QByteArrayView("\r\n", 2)
                                                  : (eolChar == '\r' ? QByteArrayView("\r", 1) : QByteArrayView("\n", 1));
            if (carry.isEmpty()) {
                if (!emitLine(lineStart, QByteArrayView(segStart, rel), eolView)) return false;
            } else {
                if (carry.size() + rel > kMaxLineBytes) {
                    errorOut = QStringLiteral("检测到超过 64 MiB 的超长单行，请先拆分文件或使用字面量查找。");
                    aborted = true;
                    return false;
                }
                carry.append(segStart, rel);
                if (!emitLine(lineStart, carry, eolView)) return false;
                carry.clear();
            }
            i += rel + (isCrLf ? 2 : 1);
            carryStart = processed + i;
        }
        processed += n;
        if (onProgress) onProgress(processed, file.size);
        return true;
    });

    if (stop) {
        errorOut = QStringLiteral("已取消");
        return false;
    }
    if (aborted) return false;
    if (!ok) {
        if (errorOut.isEmpty()) errorOut = QStringLiteral("源文件已变化或读取失败。");
        return false;
    }
    if (!utf8.finish(processed)) {
        errorOut = QStringLiteral("文件末尾（偏移 %1）存在不完整的 UTF-8 字节序列，已中止操作以防静默损字。").arg(utf8.errorOffset());
        return false;
    }
    if (pendingCr) {
        if (!emitLine(carryStart, carry, "\r")) return false;
        carry.clear();
    } else if (!carry.isEmpty()) {
        if (!emitLine(carryStart, carry, {})) return false;
        carry.clear();
    }
    return true;
}

bool readBinRecord(QFile& f, QByteArray& out, bool& ioError) {
    quint32 len = 0;
    const qint64 gotLen = f.read(reinterpret_cast<char*>(&len), sizeof(len));
    if (gotLen == 0 && f.atEnd() && f.error() == QFileDevice::NoError) return false;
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

QString resolveTempBase(const QString& preferred, const QString& fallbackFile) {
    if (!preferred.isEmpty()) return preferred;
    const QString parent = QFileInfo(fallbackFile).absolutePath();
    if (!parent.isEmpty() && QFileInfo::exists(parent)) return parent;
    return QDir::tempPath();
}

} // namespace

QString LargeFileOps::checkDiskSpace(const QString& dirPath, qint64 requiredBytes) {
    if (requiredBytes <= 0) return {};
    const QString target = dirPath.isEmpty() ? QDir::tempPath() : dirPath;
    QStorageInfo storage(target);
    if (!storage.isValid() || !storage.isReady()) return {};
    const qint64 avail = storage.bytesAvailable();
    if (avail >= 0 && avail < requiredBytes) {
        const QLocale loc(QLocale::Chinese, QLocale::China);
        return QStringLiteral("目录「%1」剩余磁盘空间不足（需要约 %2，当前可用 %3）。")
            .arg(target,
                 loc.formattedDataSize(requiredBytes, 2, QLocale::DataSizeSIFormat),
                 loc.formattedDataSize(avail, 2, QLocale::DataSizeSIFormat));
    }
    return {};
}

LargeQueryResult LargeFileOps::queryPaged(const PagedFile& file,
                                          const data::Query& query,
                                          const std::atomic<bool>& stop,
                                          int hitLimit,
                                          qint64 extractByteLimit,
                                          const FirstHit& onFirst,
                                          const Progress& onProgress) {
    LargeQueryResult result;
    if (query.pattern.isEmpty()) {
        result.error = QStringLiteral("请输入检索条件");
        return result;
    }
    if (!file.unchanged()) {
        result.error = QStringLiteral("源文件已变化，请重新加载。");
        return result;
    }
    if (query.mode == data::Mode::Filter) {
        data::CompiledFilter levels;
        if (!data::compileFilter(query, levels, result.error)) return result;
        streamLines(file, stop, result.error, onProgress, [&](const LineView& lv) {
            const QString lineStr = decodeBody(lv.body);
            const bool matched = data::matchFilter(lineStr, levels, query.any, result.error);
            if (!result.error.isEmpty()) return false;
            if (matched != query.exclude) {
                if (result.count < hitLimit) {
                    LargeHit hit{lv.byteStart, lv.byteStart + lv.body.size(), lv.lineNumber, lineStr.left(256), {}};
                    result.hits.append(hit);
                    if (result.count == 0 && onFirst) onFirst(hit);
                }
                ++result.count;
                if (extractByteLimit > 0 && !result.truncated) {
                    const qint64 need = lv.body.size() + lv.eol.size();
                    if (result.extracted.size() + need <= extractByteLimit) {
                        result.extracted.append(lv.body.constData(), lv.body.size());
                        result.extracted.append(lv.eol.constData(), lv.eol.size());
                    } else {
                        result.truncated = true;
                    }
                }
            }
            return true;
        });
        return result;
    }

    if (query.mode != data::Mode::Regex && query.mode != data::Mode::Extract && query.mode != data::Mode::Frequency) {
        result.error = QStringLiteral("大文件流式查询不支持该模式，请改用正则、筛选、提取或高频统计。");
        return result;
    }

    QRegularExpression::PatternOptions options =
        QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
    if (!query.sensitive) options |= QRegularExpression::CaseInsensitiveOption;
    QRegularExpression re(query.pattern, options);
    if (!re.isValid()) {
        result.error = QStringLiteral("正则位置 %1 · %2").arg(re.patternErrorOffset()).arg(re.errorString());
        return result;
    }
    FrequencyCounter counts(stop, result);
    streamLines(file, stop, result.error, onProgress, [&](const LineView& lv) {
        const QString lineStr = decodeBody(lv.body);
        auto it = re.globalMatch(lineStr);
        qsizetype lastChar = 0;
        qint64 bytePos = lv.byteStart;
        while (it.hasNext()) {
            if (stop) {
                result.error = QStringLiteral("已取消");
                return false;
            }
            const auto m = it.next();
            const auto begin = m.capturedStart(), end = m.capturedEnd();
            if (query.mode == data::Mode::Frequency) {
                const QString key = m.captured();
                if (!counts.add(query.sensitive ? key : key.toCaseFolded())) return false;
                continue;
            }
            bytePos += QStringView(lineStr).sliced(lastChar, begin - lastChar).toUtf8().size();
            const qint64 matchBytes = m.capturedView().toUtf8().size();
            const QString repl = query.mode == data::Mode::Extract
                                     ? m.captured()
                                     : data::expandReplacement(query.replacement, m, result.error);
            if (!result.error.isEmpty()) return false;
            if (query.mode == data::Mode::Regex)
                result.changed |= (m.capturedView() != repl);
            if (result.count < hitLimit) {
                LargeHit hit{bytePos, bytePos + matchBytes, lv.lineNumber, m.capturedView().left(256).toString(),
                             repl.left(256)};
                result.hits.append(hit);
                if (result.count == 0 && onFirst) onFirst(hit);
            }
            ++result.count;
            if (query.mode == data::Mode::Extract && extractByteLimit > 0 && !result.truncated) {
                const QByteArray outLine = repl.toUtf8() + '\n';
                if (result.extracted.size() + outLine.size() <= extractByteLimit)
                    result.extracted.append(outLine);
                else
                    result.truncated = true;
            }
            bytePos += matchBytes;
            lastChar = end;
        }
        if (!it.isValid()) {
            result.error = QStringLiteral("正则匹配中止，请简化表达式");
            return false;
        }
        return true;
    });
    if (!result.error.isEmpty()) return result;
    if (query.mode == data::Mode::Frequency) counts.finish(extractByteLimit);
    return result;
}

ExternalOpResult LargeFileOps::filterToFile(const PagedFile& file,
                                            const data::Query& query,
                                            const QString& outputPath,
                                            const std::atomic<bool>& stop,
                                            const Progress& onProgress) {
    ExternalOpResult res;
    const GuardedOutput output(outputPath, stop);
    if (FileIO::canonicalPathKey(file.path) == FileIO::canonicalPathKey(outputPath)) {
        res.error = QStringLiteral("导出目标不能与源文件相同。");
        return res;
    }
    if (!file.unchanged()) {
        res.error = QStringLiteral("源文件已变化，请重新加载。");
        return res;
    }
    data::CompiledFilter levels;
    QRegularExpression extractRe;
    if (query.mode == data::Mode::Filter) {
        if (!data::compileFilter(query, levels, res.error)) return res;
    } else if (query.mode == data::Mode::Extract) {
        QRegularExpression::PatternOptions options =
            QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
        if (!query.sensitive) options |= QRegularExpression::CaseInsensitiveOption;
        extractRe = QRegularExpression(query.pattern, options);
        if (!extractRe.isValid()) {
            res.error = QStringLiteral("正则位置 %1 · %2").arg(extractRe.patternErrorOffset()).arg(extractRe.errorString());
            return res;
        }
    } else {
        res.error = QStringLiteral("不支持该模式的流式导出。");
        return res;
    }

    auto saved = output.save(file, [&](const auto& writeChunk) {
        QByteArray outBuf;
        outBuf.reserve(512 * 1024);
        auto flush = [&] {
            if (outBuf.isEmpty()) return true;
            const bool ok = writeChunk(outBuf.constData(), int(outBuf.size()));
            outBuf.clear();
            return ok;
        };
        const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
            ++res.inputLines;
            const QString lineStr = decodeBody(lv.body);
            if (query.mode == data::Mode::Filter) {
                const bool matched = data::matchFilter(lineStr, levels, query.any, res.error);
                if (!res.error.isEmpty()) return false;
                if (matched != query.exclude) {
                    ++res.outputLines;
                    outBuf.append(lv.body.constData(), lv.body.size());
                    outBuf.append(lv.eol.constData(), lv.eol.size());
                    if (outBuf.size() >= 256 * 1024 && !flush()) return false;
                }
            } else {
                auto it = extractRe.globalMatch(lineStr);
                while (it.hasNext()) {
                    if (stop) { res.error = QStringLiteral("已取消"); return false; }
                    const auto m = it.next();
                    ++res.outputLines;
                    outBuf.append(m.captured().toUtf8());
                    outBuf.append('\n');
                    if (outBuf.size() >= 256 * 1024 && !flush()) return false;
                }
                if (!it.isValid()) {
                    res.error = QStringLiteral("正则匹配中止，请简化表达式");
                    return false;
                }
            }
            return true;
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

    // In-memory piece-table patch builder (O(N) linear pass, bounded to 64 MiB & 200k edits)
    QVector<PagedFile::Piece> outPieces;
    QVector<qsizetype> piecePoolIdx;
    QVector<QByteArray> pools;
    qsizetype srcIdx = 0;
    qint64 srcStart = 0;
    qint64 newSize = 0;
    qint64 totalAdded = 0;
    const QByteArray needleUtf8 = pattern.toUtf8();
    const QByteArray replUtf8 = replacement.toUtf8();
    auto appendOriginalRange = [&](qint64 from, qint64 to) {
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
    };
    auto appendAddedBytes = [&](const QByteArray& bytes, bool sharedLiteral = false) -> bool {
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
    };

    auto runPipeline = [&](const std::function<bool(const char*, int)>& sink) -> bool {
        QByteArray outBuf;
        if (toFile) outBuf.reserve(512 * 1024);
        auto writeOut = [&](const char* ptr, qint64 len) -> bool {
            if (len <= 0) return true;
            if (outBuf.size() + len < 256 * 1024) {
                outBuf.append(ptr, qsizetype(len));
                return true;
            }
            if (!outBuf.isEmpty()) {
                if (!sink(outBuf.constData(), int(outBuf.size()))) return false;
                outBuf.clear();
            }
            while (len > 0) {
                const int chunk = int(std::min<qint64>(len, FileIO::kStreamChunkSize));
                if (!sink(ptr, chunk)) return false;
                ptr += chunk;
                len -= chunk;
            }
            return true;
        };
        auto flushOut = [&] {
            if (outBuf.isEmpty()) return true;
            const bool ok = sink(outBuf.constData(), int(outBuf.size()));
            outBuf.clear();
            return ok;
        };

        if (!regex) {
            // 任意行长均支持：4 MiB 重叠块扫描，逐块匹配并输出或构建 Piece Table。
            const qint64 overlap = matchCase ? needleUtf8.size() : needleUtf8.size() * 12 + 4;
            constexpr qint64 kBlock = 4 * 1024 * 1024;
            qint64 cursor = 0, consumed = 0, lastOrig = 0;
            while (!stop && cursor < file.size) {
                const qint64 blockEnd = std::min<qint64>(file.size, cursor + kBlock);
                const qint64 readEnd = std::min<qint64>(file.size, blockEnd + overlap);
                const auto bytes = file.read(cursor, readEnd - cursor);
                if (bytes.size() != readEnd - cursor) {
                    res.error = QStringLiteral("源文件已变化或读取失败。");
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
                            ++res.replacedCount;
                            if (toFile) {
                                if (mStart > lastOrig) {
                                    if (!writeOut(bytes.constData() + (lastOrig - cursor), mStart - lastOrig)) {
                                        okScan = false;
                                        return false;
                                    }
                                }
                                if (!writeOut(replUtf8.constData(), replUtf8.size())) {
                                    okScan = false;
                                    return false;
                                }
                            } else {
                                if (res.replacedCount > kMaxPatchEdits) {
                                    res.exceededInMemoryLimit = true;
                                    res.error = QStringLiteral("命中超过 20 万处，请改用「流式替换并导出到文件」。");
                                    okScan = false;
                                    return false;
                                }
                                appendOriginalRange(lastOrig, mStart);
                                if (!appendAddedBytes(replUtf8, true)) {
                                    okScan = false;
                                    return false;
                                }
                            }
                            lastOrig = mEnd;
                            consumed = mEnd;
                            return true;
                        }, &stop);
                    if (!okScan) return false;
                }
                if (toFile && lastOrig < blockEnd) {
                    const qint64 safeEnd = std::max(lastOrig, blockEnd);
                    if (safeEnd > lastOrig && !writeOut(bytes.constData() + (lastOrig - cursor), safeEnd - lastOrig))
                        return false;
                    lastOrig = safeEnd;
                }
                cursor = blockEnd;
                if (onProgress) onProgress(cursor, file.size);
            }
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            if (!toFile) appendOriginalRange(lastOrig, file.size);
            return !toFile || flushOut();
        }

        // 正则全文件替换（按行流式执行）
        qint64 lastOrig = 0;
        const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
            const QString lineStr = decodeBody(lv.body);
            auto it = re.globalMatch(lineStr);
            if (!it.isValid()) {
                res.error = QStringLiteral("正则匹配中止，请简化表达式");
                return false;
            }
            if (!it.hasNext()) {
                if (toFile) {
                    if (!writeOut(lv.body.constData(), lv.body.size())) return false;
                    if (!writeOut(lv.eol.constData(), lv.eol.size())) return false;
                }
                return true;
            }
            qsizetype lastChar = 0;
            qint64 bytePos = lv.byteStart;
            QString replacedLine;
            while (it.hasNext()) {
                if (stop) { res.error = QStringLiteral("已取消"); return false; }
                const auto m = it.next();
                const auto begin = m.capturedStart(), end = m.capturedEnd();
                const QString repl = data::expandReplacement(replacement, m, res.error);
                if (!res.error.isEmpty()) return false;
                ++res.replacedCount;
                if (toFile) {
                    replacedLine += QStringView(lineStr).sliced(lastChar, begin - lastChar);
                    replacedLine += repl;
                } else {
                    if (res.replacedCount > kMaxPatchEdits) {
                        res.exceededInMemoryLimit = true;
                        res.error = QStringLiteral("命中超过 20 万处，请改用「流式替换并导出到文件」。");
                        return false;
                    }
                    const qint64 gapBytes = QStringView(lineStr).sliced(lastChar, begin - lastChar).toUtf8().size();
                    const qint64 matchBytes = m.capturedView().toUtf8().size();
                    const qint64 mStart = bytePos + gapBytes;
                    const qint64 mEnd = mStart + matchBytes;
                    appendOriginalRange(lastOrig, mStart);
                    if (!appendAddedBytes(repl.toUtf8())) return false;
                    lastOrig = mEnd;
                    bytePos = mEnd;
                }
                lastChar = end;
            }
            if (!it.isValid()) {
                res.error = QStringLiteral("正则匹配中止，请简化表达式");
                return false;
            }
            if (toFile) {
                replacedLine += QStringView(lineStr).mid(lastChar);
                const QByteArray bytes = replacedLine.toUtf8();
                if (!writeOut(bytes.constData(), bytes.size())) return false;
                if (!writeOut(lv.eol.constData(), lv.eol.size())) return false;
            }
            return true;
        });
        if (!ok) return false;
        if (!toFile) appendOriginalRange(lastOrig, file.size);
        return !toFile || flushOut();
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
    for (qsizetype i = 0; i < outPieces.size(); ++i) {
        if (piecePoolIdx[i] >= 0) outPieces[i].added = pools[piecePoolIdx[i]];
    }
    res.patched = file;
    res.patched.pieces = std::move(outPieces);
    res.patched.size = newSize;
    res.patched.rebuildPieceIndex();
    res.appliedInMemory = true;
    return res;
}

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
    qint64 runBytes = 0;
    QStringList runFiles;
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
        out.close();
        currentTempBytes += QFileInfo(runPath).size();
        res.tempPeakBytes = std::max(res.tempPeakBytes, currentTempBytes);
        runFiles.append(runPath);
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
        runBytes += k.raw.size() + k.folded.size() * 2 + qint64(sizeof(SortKey));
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
    constexpr int kMaxFanIn = 64;
    int passId = 0;
    while (runFiles.size() > kMaxFanIn) {
        QStringList nextPass;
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
            std::vector<std::unique_ptr<QFile>> inputs;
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
                auto f = std::make_unique<QFile>(runFiles[r]);
                if (!f->open(QIODevice::ReadOnly)) {
                    res.error = QStringLiteral("无法读取临时归并分块。");
                    return res;
                }
                QByteArray rec;
                bool ioErr = false;
                if (readBinRecord(*f, rec, ioErr)) heap.push({r - start, makeSortKey(std::move(rec), options)});
                if (ioErr) {
                    res.error = QStringLiteral("临时排序分块数据损坏或读取失败。");
                    return res;
                }
                inputs.push_back(std::move(f));
            }
            bool hasPrev = false;
            SortKey prevKey;
            while (!heap.empty()) {
                if (stop) { res.error = QStringLiteral("已取消"); return res; }
                HeapItem top = std::move(const_cast<HeapItem&>(heap.top()));
                heap.pop();
                if (!options.unique || !hasPrev || compareKeys(prevKey, top.key, options) != 0) {
                    if (!writeBinRecord(merged, top.key.raw)) {
                        res.error = QStringLiteral("写入中间归并文件失败。");
                        return res;
                    }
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
                    return res;
                }
            }
            merged.close();
            inputs.clear();
            currentTempBytes += QFileInfo(mergedPath).size();
            res.tempPeakBytes = std::max(res.tempPeakBytes, currentTempBytes);
            for (int r = start; r < end; ++r) {
                currentTempBytes -= QFileInfo(runFiles[r]).size();
                QFile::remove(runFiles[r]);
            }
            nextPass.append(mergedPath);
        }
        runFiles = std::move(nextPass);
        ++passId;
    }

    const auto saved = output.save(file, [&](const auto& writeChunk) {
        std::vector<std::unique_ptr<QFile>> inputs;
        struct HeapItem {
            int idx;
            SortKey key;
        };
        auto cmp = [&](const HeapItem& a, const HeapItem& b) {
            const int c = compareKeys(a.key, b.key, options);
            return c != 0 ? (c > 0) : (a.idx > b.idx);
        };
        std::priority_queue<HeapItem, std::vector<HeapItem>, decltype(cmp)> heap(cmp);
        for (int r = 0; r < runFiles.size(); ++r) {
            auto f = std::make_unique<QFile>(runFiles[r]);
            if (!f->open(QIODevice::ReadOnly)) {
                res.error = QStringLiteral("无法读取临时排序分块。");
                return false;
            }
            QByteArray rec;
            bool ioErr = false;
            if (readBinRecord(*f, rec, ioErr)) heap.push({r, makeSortKey(std::move(rec), options)});
            if (ioErr) {
                res.error = QStringLiteral("临时排序分块数据损坏或读取失败。");
                return false;
            }
            inputs.push_back(std::move(f));
        }
        QByteArray outBuf;
        outBuf.reserve(512 * 1024);
        auto flush = [&] {
            if (outBuf.isEmpty()) return true;
            const bool ok = writeChunk(outBuf.constData(), int(outBuf.size()));
            outBuf.clear();
            return ok;
        };
        bool hasPrev = false;
        SortKey prevKey;
        while (!heap.empty()) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            HeapItem top = std::move(const_cast<HeapItem&>(heap.top()));
            heap.pop();
            if (!options.unique || !hasPrev || compareKeys(prevKey, top.key, options) != 0) {
                if (res.outputLines > 0) outBuf.append(defaultEol);
                outBuf.append(top.key.raw);
                ++res.outputLines;
                if (options.unique) {
                    prevKey = std::move(top.key);
                    hasPrev = true;
                }
                if (outBuf.size() >= 256 * 1024 && !flush()) return false;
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
                    outBuf.append(lv.eol.constData(), lv.eol.size());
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
    QStringList bucketPaths;
    bucketPaths.reserve(buckets);
    for (int b = 0; b < buckets; ++b) {
        const QString bp = tempDir.filePath(QStringLiteral("bucket_%1.bin").arg(b));
        auto f = std::make_unique<QFile>(bp);
        if (!f->open(QIODevice::WriteOnly)) {
            res.error = QStringLiteral("无法创建临时哈希桶文件：%1").arg(f->errorString());
            return res;
        }
        bucketFiles[size_t(b)] = std::move(f);
        bucketPaths.append(bp);
    }

    qint64 totalLines = 0;
    const bool pass1Ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
        const quint64 lineIdx = quint64(lv.lineNumber - 1);
        ++totalLines;
        const QByteArray key = makeKey(lv.body);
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
    qint64 tempBytes = 0;
    for (int b = 0; b < buckets; ++b) {
        bucketFiles[size_t(b)]->close();
        tempBytes += QFileInfo(bucketPaths[b]).size();
    }
    bucketFiles.clear();
    res.tempPeakBytes = tempBytes;
    if (!pass1Ok) return res;

    // 逐桶识别重复行号并记录在紧凑位图中（每 1 亿行仅占 12.5 MiB）。
    // 若单桶唯一键超出内存预算，自动用新哈希种子递归再分区（最多 4 层），保证 20–50 GB 高基数仍严守内存上限。
    std::vector<uint64_t> dupBits(static_cast<size_t>((totalLines + 63) / 64), 0);
    int subSeq = 0;
    // 深度上限兜底：按 (key, lineIdx) 外部归并排序去重，确保即便极端哈希碰撞也严格遵守内存预算。
    auto dedupeBucketByExternalSort = [&](QFile& bf) -> bool {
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
        QStringList sortRuns;
        std::vector<Rec> batch;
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
            out.close();
            res.tempPeakBytes = std::max(res.tempPeakBytes, tempBytes + QFileInfo(rp).size());
            sortRuns.append(rp);
            batch.clear();
            batchBytes = 0;
            return true;
        };
        quint64 lineIdx = 0;
        quint32 len = 0;
        while (true) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            const qint64 nIdx = bf.read(reinterpret_cast<char*>(&lineIdx), sizeof(lineIdx));
            if (nIdx == 0 && bf.atEnd() && bf.error() == QFileDevice::NoError) break;
            if (nIdx != sizeof(lineIdx) || bf.read(reinterpret_cast<char*>(&len), sizeof(len)) != sizeof(len) ||
                qint64(len) > kMaxLineBytes) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            QByteArray k(qsizetype(len), Qt::Uninitialized);
            if (len > 0 && bf.read(k.data(), qint64(len)) != qint64(len)) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            batchBytes += k.size() + qint64(sizeof(Rec)) + 32;
            batch.push_back({lineIdx, std::move(k)});
            if (batchBytes >= budget && !spillBatch()) return false;
        }
        if (!spillBatch()) return false;
        auto cleanupRuns = [&] {
            for (const auto& rp : sortRuns) QFile::remove(rp);
        };
        auto readRec = [&](QFile& rf, Rec& out, bool& ioErr) -> bool {
            const qint64 nIdx = rf.read(reinterpret_cast<char*>(&out.lineIdx), sizeof(out.lineIdx));
            if (nIdx == 0 && rf.atEnd() && rf.error() == QFileDevice::NoError) return false;
            quint32 l = 0;
            if (nIdx != sizeof(out.lineIdx) || rf.read(reinterpret_cast<char*>(&l), sizeof(l)) != sizeof(l) ||
                qint64(l) > kMaxLineBytes) {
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
        constexpr int kMaxFan = 64;
        while (sortRuns.size() > kMaxFan) {
            QStringList next;
            for (int st = 0; st < sortRuns.size(); st += kMaxFan) {
                const int ed = std::min<int>(int(sortRuns.size()), st + kMaxFan);
                if (ed - st == 1) { next.append(sortRuns[st]); continue; }
                const QString mp = tempDir.filePath(QStringLiteral("fbm_%1.bin").arg(++subSeq));
                QFile mout(mp);
                if (!mout.open(QIODevice::WriteOnly)) { cleanupRuns(); res.error = QStringLiteral("无法创建去重归并分块。"); return false; }
                struct HItem { int idx; Rec rec; };
                auto hcmp = [&](const HItem& a, const HItem& b) { return recLess(b.rec, a.rec); };
                std::priority_queue<HItem, std::vector<HItem>, decltype(hcmp)> pq(hcmp);
                std::vector<std::unique_ptr<QFile>> ins;
                for (int r = st; r < ed; ++r) {
                    auto f = std::make_unique<QFile>(sortRuns[r]);
                    if (!f->open(QIODevice::ReadOnly)) { cleanupRuns(); res.error = QStringLiteral("无法读取去重归并分块。"); return false; }
                    Rec rec;
                    bool ioErr = false;
                    if (readRec(*f, rec, ioErr)) pq.push({r - st, std::move(rec)});
                    if (ioErr) { cleanupRuns(); res.error = QStringLiteral("去重归并分块损坏。"); return false; }
                    ins.push_back(std::move(f));
                }
                while (!pq.empty()) {
                    if (stop) { cleanupRuns(); res.error = QStringLiteral("已取消"); return false; }
                    HItem top = std::move(const_cast<HItem&>(pq.top()));
                    pq.pop();
                    const quint32 l = quint32(top.rec.key.size());
                    if (mout.write(reinterpret_cast<const char*>(&top.rec.lineIdx), sizeof(top.rec.lineIdx)) != sizeof(top.rec.lineIdx) ||
                        mout.write(reinterpret_cast<const char*>(&l), sizeof(l)) != sizeof(l) ||
                        (l > 0 && mout.write(top.rec.key.constData(), qint64(l)) != qint64(l))) {
                        cleanupRuns(); res.error = QStringLiteral("写入去重归并分块失败。"); return false;
                    }
                    Rec nr;
                    bool ioErr = false;
                    if (readRec(*ins[size_t(top.idx)], nr, ioErr)) pq.push({top.idx, std::move(nr)});
                    if (ioErr) { cleanupRuns(); res.error = QStringLiteral("去重归并分块损坏。"); return false; }
                }
                mout.close();
                ins.clear();
                for (int r = st; r < ed; ++r) QFile::remove(sortRuns[r]);
                next.append(mp);
            }
            sortRuns = std::move(next);
        }
        struct HItem { int idx; Rec rec; };
        auto hcmp = [&](const HItem& a, const HItem& b) { return recLess(b.rec, a.rec); };
        std::priority_queue<HItem, std::vector<HItem>, decltype(hcmp)> pq(hcmp);
        std::vector<std::unique_ptr<QFile>> ins;
        for (int r = 0; r < sortRuns.size(); ++r) {
            auto f = std::make_unique<QFile>(sortRuns[r]);
            if (!f->open(QIODevice::ReadOnly)) { cleanupRuns(); res.error = QStringLiteral("无法读取去重兜底分块。"); return false; }
            Rec rec;
            bool ioErr = false;
            if (readRec(*f, rec, ioErr)) pq.push({r, std::move(rec)});
            if (ioErr) { cleanupRuns(); res.error = QStringLiteral("去重兜底分块损坏。"); return false; }
            ins.push_back(std::move(f));
        }
        bool hasPrev = false;
        QByteArray prevKey;
        while (!pq.empty()) {
            if (stop) { cleanupRuns(); res.error = QStringLiteral("已取消"); return false; }
            HItem top = std::move(const_cast<HItem&>(pq.top()));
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
            if (ioErr) { cleanupRuns(); res.error = QStringLiteral("去重兜底分块损坏。"); return false; }
        }
        ins.clear();
        cleanupRuns();
        return true;
    };

    std::function<bool(const QString&, int, size_t)> processBucket =
        [&](const QString& bucketPath, int depth, size_t seed) -> bool {
        if (stop) { res.error = QStringLiteral("已取消"); return false; }
        QFile bf(bucketPath);
        if (!bf.open(QIODevice::ReadOnly)) {
            res.error = QStringLiteral("无法读取临时哈希桶文件。");
            return false;
        }
        QSet<QByteArray> bucketSeen;
        qint64 seenBytes = 0;
        bool exceeded = false;
        quint64 lineIdx = 0;
        quint32 len = 0;
        QByteArray key;
        while (true) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            const qint64 nIdx = bf.read(reinterpret_cast<char*>(&lineIdx), sizeof(lineIdx));
            if (nIdx == 0 && bf.atEnd() && bf.error() == QFileDevice::NoError) break;
            if (nIdx != sizeof(lineIdx) || bf.read(reinterpret_cast<char*>(&len), sizeof(len)) != sizeof(len) ||
                qint64(len) > kMaxLineBytes) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            key.resize(qsizetype(len));
            if (len > 0 && bf.read(key.data(), qint64(len)) != qint64(len)) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            if (!bucketSeen.contains(key)) {
                seenBytes += key.size() + 48;
                if (seenBytes > budget) {
                    exceeded = true;
                    break;
                }
                bucketSeen.insert(key);
            } else if (lineIdx < quint64(totalLines)) {
                dupBits[size_t(lineIdx >> 6)] |= (uint64_t{1} << (lineIdx & 63));
            }
        }
        if (!exceeded) {
            bf.close();
            QFile::remove(bucketPath);
            return true;
        }
        bucketSeen.clear();
        bucketSeen.squeeze();
        if (depth >= 4) {
            res.usedExternalBucketFallback = true;
            const bool fbOk = dedupeBucketByExternalSort(bf);
            bf.close();
            QFile::remove(bucketPath);
            return fbOk;
        }
        ++res.subBucketSplits;
        if (!bf.seek(0)) {
            res.error = QStringLiteral("临时哈希桶重读失败。");
            return false;
        }
        constexpr int kSubBuckets = 32;
        std::vector<std::unique_ptr<QFile>> subFiles(static_cast<size_t>(kSubBuckets));
        QStringList subPaths;
        subPaths.reserve(kSubBuckets);
        const int groupId = ++subSeq;
        for (int s = 0; s < kSubBuckets; ++s) {
            const QString sp = tempDir.filePath(QStringLiteral("sub_%1_%2.bin").arg(groupId).arg(s));
            auto f = std::make_unique<QFile>(sp);
            if (!f->open(QIODevice::WriteOnly)) {
                res.error = QStringLiteral("无法创建临时子桶文件：%1").arg(f->errorString());
                return false;
            }
            subFiles[size_t(s)] = std::move(f);
            subPaths.append(sp);
        }
        while (true) {
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            const qint64 nIdx = bf.read(reinterpret_cast<char*>(&lineIdx), sizeof(lineIdx));
            if (nIdx == 0 && bf.atEnd() && bf.error() == QFileDevice::NoError) break;
            if (nIdx != sizeof(lineIdx) || bf.read(reinterpret_cast<char*>(&len), sizeof(len)) != sizeof(len) ||
                qint64(len) > kMaxLineBytes) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            key.resize(qsizetype(len));
            if (len > 0 && bf.read(key.data(), qint64(len)) != qint64(len)) {
                res.error = QStringLiteral("临时哈希桶数据损坏。");
                return false;
            }
            const size_t s = size_t(qHash(key, seed) % size_t(kSubBuckets));
            auto& sf = *subFiles[s];
            if (sf.write(reinterpret_cast<const char*>(&lineIdx), sizeof(lineIdx)) != sizeof(lineIdx) ||
                sf.write(reinterpret_cast<const char*>(&len), sizeof(len)) != sizeof(len) ||
                (len > 0 && sf.write(key.constData(), qint64(len)) != qint64(len))) {
                res.error = QStringLiteral("写入临时子桶失败：%1").arg(sf.errorString());
                return false;
            }
        }
        bf.close();
        QFile::remove(bucketPath);
        qint64 subTotal = 0;
        for (int s = 0; s < kSubBuckets; ++s) {
            subFiles[size_t(s)]->close();
            subTotal += QFileInfo(subPaths[s]).size();
        }
        subFiles.clear();
        res.tempPeakBytes = std::max(res.tempPeakBytes, tempBytes + subTotal);
        for (int s = 0; s < kSubBuckets; ++s) {
            if (!processBucket(subPaths[s], depth + 1, seed * 1315423911u + 2654435761u))
                return false;
        }
        return true;
    };
    for (int b = 0; b < buckets; ++b) {
        if (!processBucket(bucketPaths[b], 0, 0x9e3779b9u)) return res;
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
        const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
            const quint64 idx = quint64(lv.lineNumber - 1);
            if (idx < quint64(totalLines) && ((dupBits[size_t(idx >> 6)] >> (idx & 63)) & 1u)) return true;
            ++res.outputLines;
            outBuf.append(lv.body.constData(), lv.body.size());
            outBuf.append(lv.eol.constData(), lv.eol.size());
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

ExternalOpResult LargeFileOps::splitFile(const PagedFile& file,
                                         const SplitOptions& options,
                                         const std::atomic<bool>& stop,
                                         const Progress& onProgress) {
    ExternalOpResult res;
    if (!file.unchanged()) {
        res.error = QStringLiteral("源文件已变化，请重新加载。");
        return res;
    }
    if (options.value <= 0 || options.outputDir.isEmpty()) {
        res.error = QStringLiteral("请指定有效的拆分参数和输出目录。");
        return res;
    }
    if (options.mode == SplitMode::ByParts && options.value > kMaxSplitParts) {
        res.error = QStringLiteral("拆分份数不能超过 %1 份。").arg(kMaxSplitParts);
        return res;
    }
    if (!QDir().mkpath(options.outputDir)) {
        res.error = QStringLiteral("无法创建输出目录。");
        return res;
    }
    if (const QString err = checkDiskSpace(options.outputDir, file.size + 4 * 1024 * 1024); !err.isEmpty()) {
        res.error = err;
        return res;
    }

    const QString stem = options.baseName.isEmpty() ? QFileInfo(file.path).completeBaseName() : options.baseName;
    const QString ext = options.extension.isEmpty()
                            ? (QFileInfo(file.path).suffix().isEmpty() ? QString() : QLatin1Char('.') + QFileInfo(file.path).suffix())
                            : options.extension;

    const qint64 partByteLimit = options.mode == SplitMode::ByParts
                                     ? std::max<qint64>(1, (file.size + options.value - 1) / options.value)
                                     : options.value;

    if (stem.contains('/') || stem.contains('\\') || ext.contains('/') || ext.contains('\\') ||
        stem.contains(':') || ext.contains(':')) {
        res.error = QStringLiteral("分片名称不能包含路径。");
        return res;
    }
    // 同卷暂存，全部校验通过后才发布，不使用会覆盖已有文件的提交方式。
    QDir dest(options.outputDir);
    QTemporaryDir stage(dest.filePath(".litetext-split-XXXXXX"));
    if (!stage.isValid()) {
        res.error = QStringLiteral("无法创建拆分暂存目录。");
        return res;
    }
    QStringList targets;
    QFile part;
    qint64 partBytes = 0, partLines = 0;
    const QByteArray bom = options.preserveBom && file.bom ? QByteArray::fromHex("efbbbf") : QByteArray{};
    auto finishPart = [&] {
        if (!part.isOpen()) return true;
        const bool ok = part.flush();
        part.close();
        if (!ok) res.error = QStringLiteral("分片写入失败：%1").arg(part.errorString());
        return ok;
    };
    auto nextPart = [&] {
        if (!finishPart()) return false;
        if (targets.size() >= kMaxSplitParts) {
            res.error = QStringLiteral("分片数量超过 %1 份。").arg(kMaxSplitParts);
            return false;
        }
        const auto number = QString::number(targets.size() + 1).rightJustified(3, '0');
        const auto target = dest.filePath(stem + "_" + number + ext);
        if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
            res.error = QStringLiteral("分片已存在，未覆盖：%1").arg(target);
            return false;
        }
        part.setFileName(stage.filePath(QString::number(targets.size())));
        if (!part.open(QIODevice::WriteOnly | QIODevice::NewOnly) || part.write(bom) != bom.size()) {
            res.error = QStringLiteral("无法写入暂存分片：%1").arg(part.errorString());
            return false;
        }
        targets.append(target);
        partBytes = partLines = 0;
        return true;
    };

    // 只保留块尾未结束的 UTF-8 字符或 CR，避免为了拆分一条长行而缓存整行。
    Utf8StreamValidator validator;
    QByteArray pending;
    qint64 processed = 0;
    bool continuing = false;
    const auto byBytes = options.mode == SplitMode::ByBytes;
    auto writeSegment = [&](QByteArrayView bytes, bool endsLine) {
        const bool rotate = !continuing && partBytes > 0 &&
            ((options.mode == SplitMode::ByLines && partLines >= options.value) ||
             (partBytes + bytes.size() > partByteLimit &&
              (byBytes || (options.mode == SplitMode::ByParts && targets.size() < options.value))));
        if ((!part.isOpen() || rotate) && !nextPart()) return false;
        while (!bytes.isEmpty()) {
            if (stop) return false;
            qint64 take = bytes.size();
            if (byBytes && take > partByteLimit - partBytes) {
                take = partByteLimit - partBytes;
                while (take && (static_cast<unsigned char>(bytes[take]) & 0xc0) == 0x80) --take;
                if (take && bytes[take-1] == '\r' && bytes[take] == '\n') --take;
                if (!take) {
                    if (!partBytes) {
                        res.error = QStringLiteral("分片大小不足以容纳一个 UTF-8 字符或 CRLF，请增大上限。");
                        return false;
                    }
                    if (!nextPart()) return false;
                    continue;
                }
            }
            if (part.write(bytes.data(), take) != take) {
                res.error = QStringLiteral("分片写入失败：%1").arg(part.errorString());
                return false;
            }
            partBytes += take;
            bytes = bytes.sliced(take);
        }
        continuing = !endsLine;
        if (endsLine) {
            ++partLines;
            ++res.inputLines;
        }
        return true;
    };
    const bool ok = file.stream(0, file.size, [&](const char* data, int n) {
        if (stop) return false;
        if (std::memchr(data, 0, n) || !validator.feed(reinterpret_cast<const uint8_t*>(data), n, processed)) {
            res.error = QStringLiteral("拆分源文件含无效 UTF-8 或空字节。");
            return false;
        }
        processed += n;
        pending.append(data, n);
        qsizetype end = pending.size();
        if (processed < file.size && end > 0) {
            qsizetype lead = end - 1;
            while (lead && (static_cast<unsigned char>(pending.at(lead)) & 0xc0) == 0x80) --lead;
            const auto c = static_cast<unsigned char>(pending.at(lead));
            const int width = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            if (end - lead < width || c == '\r') end = lead;
        }
        const auto chunk = QByteArrayView(pending).first(end);
        qsizetype begin = 0;
        for (qsizetype i = 0; i < end; ++i) {
            if (chunk[i] != '\r' && chunk[i] != '\n') continue;
            if (chunk[i] == '\r' && i + 1 < end && chunk[i+1] == '\n') ++i;
            if (!writeSegment(chunk.sliced(begin, i + 1 - begin), true)) return false;
            begin = i + 1;
        }
        if (begin < end && !writeSegment(chunk.sliced(begin), false)) return false;
        pending.remove(0, end);
        if (onProgress) onProgress(processed, file.size);
        return !stop;
    });
    if (!ok || stop || !validator.finish(processed) || !finishPart() || !file.unchanged()) {
        if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : QStringLiteral("源文件变化、编码错误或读取失败。");
        return res;
    }
    if (continuing) ++res.inputLines;
    res.outputLines = res.inputLines;

    // 发布期间若发生同名竞争，仅回收本次创建且尚未被外部修改的分片。
    QVector<FileDiskMeta> published;
    for (qsizetype i = 0; i < targets.size(); ++i) {
        const auto staged = stage.filePath(QString::number(i));
        if (stop || !file.unchanged() || !QFile::rename(staged, targets[i])) {
            res.error = stop ? QStringLiteral("已取消") :
                QStringLiteral("源文件变化或分片提交失败，未覆盖同名文件：%1").arg(targets[i]);
            for (qsizetype j = 0; j < published.size(); ++j) {
                if (FileIO::queryDiskMeta(targets[j]) != published[j] || !QFile::remove(targets[j]))
                    res.outputFiles.append(targets[j]);
            }
            if (!res.outputFiles.isEmpty()) res.error += QStringLiteral(" 部分分片已变化或无法回收，请核对输出目录。");
            return res;
        }
        published.append(FileIO::queryDiskMeta(targets[i]));
    }
    res.outputFiles = std::move(targets);
    res.ok = true;
    return res;
}

ExternalOpResult LargeFileOps::mergeFiles(const MergeOptions& options,
                                          const std::atomic<bool>& stop,
                                          const Progress& onProgress) {
    ExternalOpResult res;
    if (options.inputPaths.isEmpty() || options.outputPath.isEmpty()) {
        res.error = QStringLiteral("请选择要合并的源文件和输出路径。");
        return res;
    }
    const GuardedOutput output(options.outputPath, stop);
    QVector<FileDiskMeta> versions;
    const QString outKey = FileIO::canonicalPathKey(options.outputPath);
    qint64 totalBytes = 0;
    bool firstHasBom = false;
    for (int i = 0; i < options.inputPaths.size(); ++i) {
        if (stop) { res.error = QStringLiteral("已取消"); return res; }
        const QString& p = options.inputPaths[i];
        versions.append(FileIO::queryDiskMeta(p));
        if (FileIO::canonicalPathKey(p) == outKey) {
            res.error = QStringLiteral("合并目标不能与任一源文件相同。");
            return res;
        }
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly)) {
            res.error = QStringLiteral("无法打开源文件：%1").arg(p);
            return res;
        }
        if (i == 0) firstHasBom = f.peek(3) == QByteArray::fromHex("efbbbf");
        totalBytes += f.size();
    }
    if (const QString err = checkDiskSpace(QFileInfo(options.outputPath).absolutePath(), totalBytes + 4 * 1024 * 1024);
        !err.isEmpty()) {
        res.error = err;
        return res;
    }

    qint64 doneBytes = 0;
    const auto saved = output.save(firstHasBom, [&](const auto& writeChunk) {
        std::vector<char> buf(static_cast<size_t>(FileIO::kStreamChunkSize));
        bool wroteAny = false;
        char lastByte = '\n';
        for (qsizetype i = 0; i < options.inputPaths.size(); ++i) {
            const auto& p = options.inputPaths[i];
            if (FileIO::queryDiskMeta(p) != versions[i]) {
                res.error = QStringLiteral("合并源文件已变化：%1").arg(p);
                return false;
            }
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            QFile f(p);
            if (!f.open(QIODevice::ReadOnly)) {
                res.error = QStringLiteral("无法打开源文件：%1").arg(p);
                return false;
            }
            const bool hasBom = f.peek(3) == QByteArray::fromHex("efbbbf");
            if (hasBom && !f.seek(3)) {
                res.error = QStringLiteral("读取源文件失败：%1").arg(p);
                return false;
            }
            bool fileHasData = false;
            while (!f.atEnd()) {
                if (stop) { res.error = QStringLiteral("已取消"); return false; }
                const qint64 n = f.read(buf.data(), qint64(buf.size()));
                if (n < 0) {
                    res.error = QStringLiteral("读取源文件失败：%1").arg(p);
                    return false;
                }
                if (n == 0) break;
                if (!fileHasData) {
                    fileHasData = true;
                    if (wroteAny && options.ensureNewlineBetween && lastByte != '\n' && lastByte != '\r' &&
                        !options.separatorEol.isEmpty()) {
                        if (!writeChunk(options.separatorEol.constData(), int(options.separatorEol.size())))
                            return false;
                    }
                }
                if (!writeChunk(buf.data(), int(n))) return false;
                lastByte = buf[size_t(n - 1)];
                wroteAny = true;
                doneBytes += n;
                if (onProgress) onProgress(doneBytes, totalBytes);
            }
            if (f.error() != QFileDevice::NoError || f.pos() != versions[i].fileSize) {
                res.error = QStringLiteral("合并时未完整读取源文件：%1").arg(p);
                return false;
            }
            ++res.inputLines;
        }
        return true;
    }, [&] {
        for (qsizetype i = 0; i < versions.size(); ++i) {
            if (stop || FileIO::queryDiskMeta(options.inputPaths[i]) != versions[i]) return false;
        }
        return true;
    });
    if (saved.error != SaveError::None || !res.error.isEmpty()) {
        if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
        return res;
    }
    res.ok = true;
    res.outputLines = options.inputPaths.size();
    return res;
}

} // namespace litetext
