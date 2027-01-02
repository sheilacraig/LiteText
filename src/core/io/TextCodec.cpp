#include "TextCodec.h"
#include "Utf8Validator.h"
#include "FileIO.h"
#include "PagedFile.h"
#include <QFile>
#include <QTextCodec>
#include <QStringDecoder>
#include <algorithm>
#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

static QByteArray mark(const QString& name) {
    if (name == "UTF-16LE") return QByteArray::fromHex("fffe");
    if (name == "UTF-16BE") return QByteArray::fromHex("feff");
    if (name == "UTF-8") return QByteArray::fromHex("efbbbf");
    return {};
}

#ifdef _WIN32
// Qt 部分版本的 GB18030 编码器无法往返扩展汉字。Windows 代码页 54936 支持四字节序列。
static QString fromGb(const QByteArray& bytes) {
    const int len = MultiByteToWideChar(54936, MB_ERR_INVALID_CHARS, bytes.constData(), int(bytes.size()), nullptr, 0);
    QString out(len, Qt::Uninitialized);
    if (len && !MultiByteToWideChar(54936, MB_ERR_INVALID_CHARS, bytes.constData(), int(bytes.size()),
        reinterpret_cast<wchar_t*>(out.data()), len)) return {};
    return out;
}
#endif

QByteArray TextCodec::encode(const QString& text, const QString& name, bool* valid) {
    if (valid) *valid = false;
    if (!text.isValidUtf16() || text.contains(QChar(0))) return {};
#ifdef _WIN32
    if (name == "GB18030") {
        const auto* chars = reinterpret_cast<const wchar_t*>(text.constData());
        const int n = WideCharToMultiByte(54936, 0, chars, int(text.size()), nullptr, 0, nullptr, nullptr);
        QByteArray out(n, Qt::Uninitialized);
        if (n && !WideCharToMultiByte(54936, 0, chars, int(text.size()), out.data(), n, nullptr, nullptr)) return {};
        if (valid) *valid = fromGb(out) == text;
        return out;
    }
#endif
    auto* codec = QTextCodec::codecForName(name.toLatin1());
    if (!codec) return {};
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    const auto bytes = codec->fromUnicode(text.constData(), int(text.size()), &state);
    QTextCodec::ConverterState back(QTextCodec::IgnoreHeader);
    if (valid) {
        *valid = !state.invalidChars && !state.remainingChars &&
            codec->toUnicode(bytes.constData(), int(bytes.size()), &back) == text &&
            !back.invalidChars && !back.remainingChars;
    }
    return bytes;
}

// 取不拆分 GB18030 四字节序列或 UTF-16 代理对的最大完整前缀。
static qsizetype completePrefix(QByteArrayView bytes, const QString& name) {
    if (name != "GB18030") {
        qsizetype size = bytes.size() & ~qsizetype(1);
        if (size && (quint8(bytes[size - (name == "UTF-16LE" ? 1 : 2)]) & 0xfc) == 0xd8) size -= 2;
        return size;
    }
    qsizetype pos = 0;
    while (pos < bytes.size()) {
        if (quint8(bytes[pos]) < 0x80) { ++pos; continue; }
        if (pos + 1 >= bytes.size()) break;
        const int width = bytes[pos + 1] >= '0' && bytes[pos + 1] <= '9' ? 4 : 2;
        if (pos + width > bytes.size()) break;
        pos += width;
    }
    return pos;
}

static bool isSuspiciousUnicodeControl(char16_t u) {
    if (u == 0x0000 || u == 0x007F) return true;
    if (u < 0x0020) return !(u >= 0x0009 && u <= 0x000D);
    return u >= 0x0080 && u <= 0x009F;
}

static bool isStrongCjkCodeUnit(char16_t u) {
    return (u >= 0x3000 && u <= 0x303F) || // CJK symbols and punctuation
           (u >= 0x3040 && u <= 0x30FF) || // Hiragana / Katakana
           (u >= 0x3400 && u <= 0x4DBF) || // CJK Extension A
           (u >= 0x4E00 && u <= 0x9FFF) || // CJK Unified Ideographs
           (u >= 0xF900 && u <= 0xFAFF) || // CJK Compatibility Ideographs
           (u >= 0xFE30 && u <= 0xFE4F) || // CJK Compatibility Forms
           (u >= 0xFF00 && u <= 0xFFEF);   // Halfwidth and Fullwidth Forms
}

static bool isNeutralUnicodeText(char16_t u) {
    if (u == 0xFEFF) return true;
    if (u >= 0x2000 && u <= 0x206F) return true; // General Punctuation
    if (u >= 0x00A0 && u <= 0x02FF) return true; // Latin supplements / IPA / spacing modifiers
    if (u >= 0x2100 && u <= 0x23FF) return true; // Letterlike / arrows / math / technical
    return false;
}

struct Utf16TextScore {
    bool valid = false;
    int total = 0;
    int strong = 0;
    int neutral = 0;
    int bad = 0;
};

static QByteArrayView evenSampleWithoutDanglingHighSurrogate(QByteArrayView sample, bool littleEndian) {
    qsizetype size = sample.size() & ~qsizetype(1);
    if (size >= 2) {
        const auto a = static_cast<unsigned char>(sample.at(size - 2));
        const auto b = static_cast<unsigned char>(sample.at(size - 1));
        const quint16 last = littleEndian ? quint16(a | (b << 8)) : quint16((a << 8) | b);
        if (last >= 0xD800 && last <= 0xDBFF) size -= 2;
    }
    return sample.first(size);
}

static Utf16TextScore scoreUtf16Sample(QByteArrayView bytes, bool littleEndian) {
    Utf16TextScore score;
    const auto sample = evenSampleWithoutDanglingHighSurrogate(bytes, littleEndian);
    if (sample.isEmpty()) return score;
    auto* codec = QTextCodec::codecForName(littleEndian ? "UTF-16LE" : "UTF-16BE");
    if (!codec) return score;
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    const QString text = codec->toUnicode(sample.constData(), int(sample.size()), &state);
    if (state.invalidChars || state.remainingChars) return score;
    score.valid = true;
    for (const QChar ch : text) {
        const auto u = static_cast<char16_t>(ch.unicode());
        ++score.total;
        if (isSuspiciousUnicodeControl(u) || (u >= 0xD800 && u <= 0xDFFF)) {
            ++score.bad;
        } else if (isStrongCjkCodeUnit(u)) {
            ++score.strong;
        } else if (isNeutralUnicodeText(u) || (u >= 0x0020 && u <= 0x007E)) {
            ++score.neutral;
        } else {
            ++score.bad;
        }
    }
    return score;
}

static bool decodesAsReadableUtf16(QByteArrayView bytes, bool littleEndian) {
    const auto sample = evenSampleWithoutDanglingHighSurrogate(bytes, littleEndian);
    auto* codec = QTextCodec::codecForName(littleEndian ? "UTF-16LE" : "UTF-16BE");
    if (!codec || sample.isEmpty()) return false;
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    const QString text = codec->toUnicode(sample.constData(), int(sample.size()), &state);
    if (state.invalidChars || state.remainingChars || text.isEmpty()) return false;
    for (const QChar ch : text) {
        const auto u = static_cast<char16_t>(ch.unicode());
        if (isSuspiciousUnicodeControl(u) || (u >= 0xD800 && u <= 0xDFFF)) return false;
    }
    return true;
}

// 无 BOM 的短 UTF-16 文件可能只含少量零字节；按奇偶校验位判断零位分布，
// 再验证解码结果确实是可读文本，避免把普通二进制文件误判为 UTF-16。
static const char* detectUtf16ZeroPattern(QByteArrayView head) {
    const qsizetype size = head.size() & ~qsizetype(1);
    if (size < 2) return nullptr;
    int evenZeros = 0, oddZeros = 0;
    for (qsizetype i = 0; i < size; ++i) {
        if (head.at(i) != '\0') continue;
        ++((i & 1) ? oddZeros : evenZeros);
    }
    const char* candidate = nullptr;
    bool littleEndian = false;
    if (oddZeros > 0 && evenZeros == 0) { candidate = "UTF-16LE"; littleEndian = true; }
    else if (evenZeros > 0 && oddZeros == 0) { candidate = "UTF-16BE"; }
    if (!candidate) return nullptr;
    const auto sample = head.first(size);
    if (!decodesAsReadableUtf16(sample, littleEndian)) return nullptr;
    // 零字节占比达到 1/4 时沿用原有强特征；占比更低时（例如短文件仅有少量 ASCII）
    // 额外要求解码结果落在常见文本范围内，避免把零位单一分布的二进制文件误判为 UTF-16。
    if (qint64(oddZeros + evenZeros) * 4 >= size) return candidate;
    const Utf16TextScore score = scoreUtf16Sample(sample, littleEndian);
    if (score.valid && score.total > 0 && score.bad == 0 &&
        (score.strong > 0 || score.neutral == score.total))
        return candidate;
    return nullptr;
}

// 纯中文等非 ASCII 文本的 UTF-16 没有零字节，按候选编码解码后的脚本合理性判断；
// 常见 GB18030 文本按 UTF-16 解码会落入谚文/私用区等范围，因此不会被误判。
static const char* detectUtf16TextFallback(QByteArrayView head, qint64 fileSize) {
    if (fileSize <= 0 || (fileSize & 1) != 0 || head.size() < 2) return nullptr;
    const auto sample = head.first(head.size() & ~qsizetype(1));
    const Utf16TextScore le = scoreUtf16Sample(sample, true);
    const Utf16TextScore be = scoreUtf16Sample(sample, false);
    const auto acceptable = [](const Utf16TextScore& score) {
        if (!score.valid || score.total == 0 || score.bad != 0 || score.strong == 0) return false;
        return score.strong * 4 >= score.total * 3;
    };
    const bool okLe = acceptable(le);
    const bool okBe = acceptable(be);
    if (okLe && okBe) {
        if (le.strong * be.total > be.strong * le.total) return "UTF-16LE";
        if (be.strong * le.total > le.strong * be.total) return "UTF-16BE";
        return nullptr;
    }
    if (okLe) return "UTF-16LE";
    if (okBe) return "UTF-16BE";
    return nullptr;
}

static PreflightResult inspectFile(const QString& path, const FileLimits& limits, const std::atomic<bool>* cancel,
                                   const std::function<bool(QByteArrayView)>& consume) {
    const auto disk = FileIO::queryDiskMeta(path);
    QFile file(path);
    if (!disk.exists || (limits.sliceLength <= 0 && limits.maxFileBytes > 0 && disk.fileSize > limits.maxFileBytes) ||
        !file.open(QIODevice::ReadOnly) || (cancel && *cancel))
        return FileIO::preflightCheck(path, limits, cancel);
    auto name = limits.requestedEncoding;
    // 预检和首屏共用一次打开、一次读取，额外保留 BOM 和跨页字符所需的字节。
    const bool paged = limits.sliceLength <= 0 && (limits.forcePaged || disk.fileSize > FileLimits::regularBytes);
    auto prefix = paged ? file.read(PagedFile::windowSize + 7) : file.peek(4096);
    const auto head = QByteArrayView(prefix).first(std::min<qsizetype>(4096, prefix.size()));
    if (name.isEmpty()) {
        for (const auto* c : {"UTF-8", "UTF-16LE", "UTF-16BE"}) {
            if (head.startsWith(mark(c))) { name = c; break; }
        }
        if (name.isEmpty() && disk.fileSize % 2 == 0)
            if (const char* guess = detectUtf16ZeroPattern(head)) name = guess;
    }
    PreflightResult result;
    result.diskMeta = disk;
    const auto fail = [&](QString message, OpenError code = OpenError::CannotOpen) {
        result.error = code;
        result.errorMessage = std::move(message);
        return result;
    };
    if (limits.sliceLength > 0) {
        if (!name.isEmpty() && name != "UTF-8") return fail(QStringLiteral("按字节区间切片目前仅支持 UTF-8。"));
        if (limits.sliceLength > FileLimits::regularBytes) {
            return fail(QStringLiteral("切片长度（%1 字节）超过常规编辑上限（%2 字节），请缩小长度后重试。")
                            .arg(limits.sliceLength).arg(FileLimits::regularBytes),
                        OpenError::ExceedsFileSizeLimit);
        }
        const auto len = limits.sliceLength;
        const auto source = PagedFile::open(path);
        if (!source.source.exists || limits.sliceStart < 0 ||
            (limits.sliceStart > 0 && limits.sliceStart >= source.size))
            return fail(QStringLiteral("切片起点超出文件正文范围。"));
        auto slice = PagedFile::readSlice(path, limits.sliceStart, len);
        if (!slice.error.isEmpty()) return fail(slice.error);
        result.encoding.hasBom = source.bom;
        result.paged = false;
        result.isSlice = true;
        result.sliceStart = slice.start;
        result.initialUtf8 = std::move(slice.bytes);
    } else if (paged) {
        if (!name.isEmpty() && name != "UTF-8") return fail(QStringLiteral("大文件分段模式目前仅支持 UTF-8。"));
        result.encoding.hasBom = prefix.startsWith(mark("UTF-8"));
        if (result.encoding.hasBom) prefix.remove(0, 3);
        auto first = PagedFile::firstPage(prefix, disk.fileSize - (result.encoding.hasBom ? 3 : 0));
        if (!first.error.isEmpty()) return fail(first.error);
        result.paged = true;
        result.initialUtf8 = std::move(first.bytes);
    } else {
        if (name.isEmpty() || name == "UTF-8") {
            auto utf = FileIO::preflightCheck(path, limits, cancel);
            if (!name.isEmpty() || utf.error != OpenError::InvalidUtf8) return utf;
            if (limits.requestedEncoding.isEmpty())
                if (const char* guess = detectUtf16TextFallback(head, disk.fileSize)) name = guess;
            if (name.isEmpty()) name = "GB18030";
        }
        if (name != "GB18030" && name != "UTF-16LE" && name != "UTF-16BE")
            return fail(QStringLiteral("不支持该编码。"));
        auto* codec = QTextCodec::codecForName(name.toLatin1());
        bool nativeGb = false;
#ifdef _WIN32
        nativeGb = name == "GB18030";
#endif
        if (!nativeGb && !codec) return fail(QStringLiteral("当前环境不支持 %1 编码。").arg(name));
        const auto bom = mark(name);
        result.encoding.name = name;
        result.encoding.hasBom = !bom.isEmpty() && head.startsWith(bom);
        if (file.size() != disk.fileSize) return fail(QStringLiteral("打开时文件已变化。"));
        if (result.encoding.hasBom && !file.seek(bom.size())) return fail(file.errorString());
        const bool heuristicUtf16 = limits.requestedEncoding.isEmpty() && !result.encoding.hasBom &&
                                    (name == "UTF-16LE" || name == "UTF-16BE");
        QByteArray carry;
        if (!consume) result.initialUtf8.reserve(std::min<int64_t>(disk.fileSize, FileLimits::regularBytes));
        qint64 currentLineBytes = 0;
        qint64 rawRead = result.encoding.hasBom ? bom.size() : 0;
        qint64 controlCount = 0;
        qint64 scannedChars = 0;
        while (!file.atEnd()) {
            if (cancel && *cancel) return fail(QStringLiteral("打开已取消。"), OpenError::Cancelled);
            const auto chunk = file.read(FileIO::kStreamChunkSize);
            if (chunk.isEmpty()) return fail(QStringLiteral("读取文件失败。"));
            rawRead += chunk.size();
            if (rawRead > disk.fileSize) return fail(QStringLiteral("读取期间原件发生变化。"));
            carry += chunk;
            const auto size = file.atEnd() ? carry.size() : completePrefix(carry, name);
            const auto original = carry.first(size);
            QString text;
#ifdef _WIN32
            if (nativeGb) text = fromGb(original);
            else
#endif
            {
                QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
                text = codec->toUnicode(original.constData(), int(size), &state);
                if (state.invalidChars || state.remainingChars) return fail(QStringLiteral("不完整的编码序列。"));
            }
            bool valid = false;
            if (TextCodec::encode(text, name, &valid) != original || !valid)
                return fail(QStringLiteral("无法以 %1 无损解码，未打开文件。").arg(name));
            if (heuristicUtf16 && scannedChars < 65536) {
                for (const QChar ch : text) {
                    if (scannedChars >= 65536) break;
                    ++scannedChars;
                    if (ch.unicode() < 0x80 && Utf8StreamValidator::isSuspiciousControlByte(uint8_t(ch.unicode())))
                        ++controlCount;
                }
                const qint64 denom = std::min<qint64>(65536, std::max<qint64>(scannedChars, disk.fileSize / 2));
                if (controlCount > 4 && controlCount * 200 > denom) {
                    return fail(QStringLiteral("文件包含较多不可见控制字符，疑似二进制数据。"), OpenError::SuspectedBinary);
                }
            }
            const auto decoded = text.toUtf8();
            if (limits.maxSingleLineBytes > 0) {
                for (const auto ch : decoded) {
                    if (ch == '\r' || ch == '\n') currentLineBytes = 0;
                    else if (++currentLineBytes > limits.maxSingleLineBytes) {
                        result.maxLineBytes = currentLineBytes;
                        return fail(QStringLiteral("行长度超过指定限制。"), OpenError::ExceedsLineLengthLimit);
                    }
                }
            }
            if (consume) {
                if (!consume(decoded)) return fail(QStringLiteral("读取已停止。"), OpenError::Cancelled);
            } else {
                const int64_t cap = limits.maxFileBytes > 0
                    ? std::min<int64_t>(limits.maxFileBytes, FileLimits::regularBytes)
                    : FileLimits::regularBytes;
                if (result.initialUtf8.size() + decoded.size() > cap) {
                    return fail(QStringLiteral("文件解码为 UTF-8 后超过常规编辑上限（100 MB），已阻止直接打开。"),
                                OpenError::ExceedsFileSizeLimit);
                }
                result.initialUtf8 += decoded;
            }
            carry.remove(0, size);
        }
        if (!carry.isEmpty() || file.pos()!=disk.fileSize || file.error()!=QFileDevice::NoError)
            return fail(QStringLiteral("读取文件不完整。"));
    }
    if (FileIO::queryDiskMeta(path) != disk) return fail(QStringLiteral("读取期间原件发生变化。"));
    if (consume) return result;
    result.prepared = true;
    const auto& data = result.initialUtf8;
    result.payloadBytes = data.size();
    result.encoding.trailingNewline = data.endsWith('\n') || data.endsWith('\r');
    int lf = 0, cr = 0, crlf = 0;
    qint64 start = 0;
    for (qint64 i = 0; i < data.size(); ++i) {
        if ((i & 65535) == 0 && cancel && *cancel)
            return fail(QStringLiteral("打开已取消。"), OpenError::Cancelled);
        if (data.at(i) != '\r' && data.at(i) != '\n') continue;
        result.maxLineBytes = std::max<int64_t>(result.maxLineBytes, i - start);
        if (data.at(i) == '\n') ++lf;
        else if (i+1 < data.size() && data.at(i+1) == '\n') { ++crlf; ++i; }
        else ++cr;
        start = i+1;
    }
    result.maxLineBytes = std::max<int64_t>(result.maxLineBytes, data.size() - start);
    if (limits.maxSingleLineBytes > 0 && result.maxLineBytes > limits.maxSingleLineBytes)
        return fail(QStringLiteral("行长度超过指定限制。"), OpenError::ExceedsLineLengthLimit);
    result.lineCount = lf + cr + crlf + !result.encoding.trailingNewline;
    result.encoding.eol = (bool(lf)+bool(cr)+bool(crlf)>1) ? EolStyle::Mixed :
        lf ? EolStyle::LF : cr ? EolStyle::CR : crlf ? EolStyle::CRLF : EolStyle::None;
    return result;
}

PreflightResult TextCodec::inspect(const QString& path, const FileLimits& limits, const std::atomic<bool>* cancel) {
    return inspectFile(path, limits, cancel, {});
}

bool TextCodec::streamDecoded(const QString& path, const std::atomic<bool>& stop,
                              const std::function<bool(QByteArrayView)>& consume, QString& error) {
    FileLimits limits;
    limits.maxFileBytes = FileLimits::regularBytes;
    error.clear();
    const auto pre = inspectFile(path, limits, &stop, consume);
    if (pre.error != OpenError::None) {
        if (error.isEmpty()) error = pre.errorMessage;
        return false;
    }
    if (pre.encoding.name == "UTF-8") {
        QString ioError;
        if (!FileIO::streamReadPayload(path, pre.encoding.hasBom, [&](const char* bytes, int n) {
                return consume(QByteArrayView(bytes, n));
            }, &ioError, &stop)) {
            if (error.isEmpty()) error = ioError;
            return false;
        }
    }
    if (stop || FileIO::queryDiskMeta(path) != pre.diskMeta) {
        error = stop ? QStringLiteral("已取消") : QStringLiteral("读取期间文件已变化");
        return false;
    }
    return true;
}

SaveResult TextCodec::save(const QString& path, const QString& name, bool bom,
                           const FileDiskMeta* expected, const QVector<QByteArray>& chunks,
                           const std::function<bool(SaveResult&)>& validateInputs,
                           bool allowHardLinkBreak) {
    if (name != "UTF-8" && name != "UTF-16LE" && name != "UTF-16BE" && name != "GB18030")
        return {SaveError::WriteFailed, QStringLiteral("不支持该保存编码。"), {}};
    QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
    Utf8StreamValidator validator;
    int64_t total = 0;
    bool valid = true;
    auto result = FileIO::atomicSave(path, false, expected, [&](const auto& write) {
        const auto prefix = mark(name);
        if (bom && !prefix.isEmpty() && !write(prefix.constData(), int(prefix.size()))) return false;
        for (const auto& chunk : chunks) {
            if (!validator.feed(reinterpret_cast<const uint8_t*>(chunk.constData()), int(chunk.size()), total))
                return false;
            total += chunk.size();
            const QString text = decode(chunk);
            const auto bytes = encode(text, name, &valid);
            if (decode.hasError() || !valid || !write(bytes.constData(), int(bytes.size()))) return false;
        }
        return validator.finish(total);
    }, validateInputs, allowHardLinkBreak);
    if (validator.errorOffset() >= 0) result.errorMessage = QStringLiteral("正文含无效或不完整的 UTF-8 字符，已取消保存。");
    else if (!valid || decode.hasError()) result.errorMessage = QStringLiteral("存在 %1 无法表示的字符，保存已取消。").arg(name);
    return result;
}
} // namespace litetext
