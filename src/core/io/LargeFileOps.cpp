#include "LargeFileStream.h"
#include "FrequencyCounter.h"
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QStringDecoder>

namespace litetext {

namespace largefile {

// PagedFile 已剥离文件头。正文中任何位置的 U+FEFF 都必须保留，否则命中的字节位置会偏移。
QString decodeBody(QByteArrayView bytes) {
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom |
                                                 QStringConverter::Flag::Stateless);
    return decoder.decode(bytes);
}

QString previewSlice(QStringView text) {
    auto n = std::min<qsizetype>(text.size(), 256);
    if (n > 0 && text[n - 1].isHighSurrogate()) --n;
    return text.left(n).toString();
}

QString resolveTempBase(const QString& preferred, const QString& fallbackFile) {
    if (!preferred.isEmpty()) return preferred;
    const QString parent = QFileInfo(fallbackFile).absolutePath();
    if (!parent.isEmpty() && QFileInfo::exists(parent)) return parent;
    return QDir::tempPath();
}

} // namespace largefile

using namespace largefile;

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
                 loc.formattedDataSize(requiredBytes, 2, QLocale::DataSizeIecFormat),
                 loc.formattedDataSize(avail, 2, QLocale::DataSizeIecFormat));
    }
    return {};
}

LargeQueryResult LargeFileOps::queryPaged(const PagedFile& file,
                                          const data::Query& query,
                                          const std::atomic<bool>& stop,
                                          int hitLimit,
                                          qint64 extractByteLimit,
                                          const FirstHit& onFirst,
                                          const Progress& onProgress,
                                          const QString& tempDir) {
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
        bool prevEndedWithCr = false;
        streamLines(file, stop, result.error, onProgress, [&](const LineView& lv) {
            const QString lineStr = decodeBody(lv.body);
            const bool matched = data::matchFilter(lineStr, levels, query.any, result.error);
            if (!result.error.isEmpty()) return false;
            if (matched != query.exclude) {
                if (result.count < hitLimit) {
                    LargeHit hit{lv.byteStart, lv.byteStart + lv.body.size(), lv.lineNumber, previewSlice(lineStr), {}};
                    result.hits.append(hit);
                    if (result.count == 0 && onFirst) onFirst(hit);
                }
                ++result.count;
                if (extractByteLimit > 0 && !result.truncated) {
                    const bool preventFusion = prevEndedWithCr && lv.body.isEmpty() && lv.eol == "\n";
                    const QByteArrayView eol = preventFusion ? QByteArrayView("\r\n", 2) : lv.eol;
                    const qint64 need = lv.body.size() + eol.size();
                    if (result.extracted.size() + need <= extractByteLimit) {
                        result.extracted.append(lv.body.constData(), lv.body.size());
                        result.extracted.append(eol.constData(), eol.size());
                        prevEndedWithCr = eol == "\r";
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
    FrequencyCounter counts(stop, result, resolveTempBase(tempDir, file.path));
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
                LargeHit hit{bytePos, bytePos + matchBytes, lv.lineNumber, previewSlice(m.capturedView()),
                             previewSlice(repl)};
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
        if (query.pattern.isEmpty()) {
            res.error = QStringLiteral("请输入检索条件");
            return res;
        }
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
        bool prevEndedWithCr = false;
        const bool ok = streamLines(file, stop, res.error, onProgress, [&](const LineView& lv) {
            ++res.inputLines;
            const QString lineStr = decodeBody(lv.body);
            if (query.mode == data::Mode::Filter) {
                const bool matched = data::matchFilter(lineStr, levels, query.any, res.error);
                if (!res.error.isEmpty()) return false;
                if (matched != query.exclude) {
                    ++res.outputLines;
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

} // namespace litetext
