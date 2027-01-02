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
        if (name.isEmpty() && head.size() >= 8 && disk.fileSize % 2 == 0) {
            // 无 BOM 时仅接受明显的双字节零位分布，避免把二进制数据误判为文本。
            int even = 0, odd = 0;
            for (int i = 0; i < head.size(); ++i)
                if (!head.at(i)) ++((i & 1) ? odd : even);
            if (even > head.size()/4 && odd == 0) name = "UTF-16BE";
            if (odd > head.size()/4 && even == 0) name = "UTF-16LE";
        }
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
        const auto len = std::min<int64_t>(limits.sliceLength, FileLimits::regularBytes);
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
            name = "GB18030";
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
                           const std::function<bool(SaveResult&)>& validateInputs) {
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
    }, validateInputs);
    if (validator.errorOffset() >= 0) result.errorMessage = QStringLiteral("正文含无效或不完整的 UTF-8 字符，已取消保存。");
    else if (!valid || decode.hasError()) result.errorMessage = QStringLiteral("存在 %1 无法表示的字符，保存已取消。").arg(name);
    return result;
}
} // namespace litetext
