#include "TextCodec.h"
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
    *valid = false;
    if (!text.isValidUtf16() || text.contains(QChar(0))) return {};
#ifdef _WIN32
    if (name == "GB18030") {
        const auto* chars = reinterpret_cast<const wchar_t*>(text.constData());
        const int n = WideCharToMultiByte(54936, 0, chars, int(text.size()), nullptr, 0, nullptr, nullptr);
        QByteArray out(n, Qt::Uninitialized);
        if (n && !WideCharToMultiByte(54936, 0, chars, int(text.size()), out.data(), n, nullptr, nullptr)) return {};
        *valid = fromGb(out) == text;
        return out;
    }
#endif
    auto* codec = QTextCodec::codecForName(name.toLatin1());
    if (!codec) return {};
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    const auto bytes = codec->fromUnicode(text.constData(), int(text.size()), &state);
    QTextCodec::ConverterState back(QTextCodec::IgnoreHeader);
    *valid = !state.invalidChars && !state.remainingChars &&
        codec->toUnicode(bytes.constData(), int(bytes.size()), &back) == text &&
        !back.invalidChars && !back.remainingChars;
    return bytes;
}

PreflightResult TextCodec::inspect(const QString& path, const FileLimits& limits, const std::atomic<bool>* cancel) {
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
    const auto fail = [&](QString message) {
        result.error = OpenError::CannotOpen;
        result.errorMessage = std::move(message);
        return result;
    };
    if (limits.sliceLength > 0) {
        if (!name.isEmpty() && name != "UTF-8") return fail(QStringLiteral("按字节区间切片目前仅支持 UTF-8。"));
        const auto len = std::min<int64_t>(limits.sliceLength, FileLimits::regularBytes);
        const auto source = PagedFile::open(path);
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
        if (result.encoding.hasBom) file.seek(bom.size());
        QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
        QByteArray original;
        QString text;
        while (!file.atEnd()) {
            if (cancel && *cancel) return fail(QStringLiteral("打开已取消。"));
            auto chunk = file.read(FileIO::kStreamChunkSize);
            if (chunk.isEmpty()) return fail(QStringLiteral("读取文件失败。"));
            if (!nativeGb) text += codec->toUnicode(chunk.constData(), int(chunk.size()), &state);
            original += chunk;
        }
#ifdef _WIN32
        if (nativeGb) text = fromGb(original);
#endif
        bool valid = false;
        if (state.invalidChars || state.remainingChars || encode(text, name, &valid) != original || !valid)
            return fail(QStringLiteral("无法以 %1 无损解码，未打开文件。").arg(name));
        result.initialUtf8 = text.toUtf8();
    }
    if (FileIO::queryDiskMeta(path) != disk) return fail(QStringLiteral("读取期间原件发生变化。"));
    result.prepared = true;
    const auto& data = result.initialUtf8;
    result.payloadBytes = data.size();
    result.encoding.trailingNewline = data.endsWith('\n') || data.endsWith('\r');
    int lf = 0, cr = 0, crlf = 0;
    qint64 start = 0;
    for (qint64 i = 0; i < data.size(); ++i) {
        if (data.at(i) != '\r' && data.at(i) != '\n') continue;
        result.maxLineBytes = std::max<int64_t>(result.maxLineBytes, i - start);
        if (data.at(i) == '\n') ++lf;
        else if (i+1 < data.size() && data.at(i+1) == '\n') { ++crlf; ++i; }
        else ++cr;
        start = i+1;
    }
    result.maxLineBytes = std::max<int64_t>(result.maxLineBytes, data.size() - start);
    if (limits.maxSingleLineBytes > 0 && result.maxLineBytes > limits.maxSingleLineBytes)
        return fail(QStringLiteral("行长度超过指定限制。"));
    result.lineCount = lf + cr + crlf + !result.encoding.trailingNewline;
    result.encoding.eol = (bool(lf)+bool(cr)+bool(crlf)>1) ? EolStyle::Mixed :
        lf ? EolStyle::LF : cr ? EolStyle::CR : crlf ? EolStyle::CRLF : EolStyle::None;
    return result;
}

SaveResult TextCodec::save(const QString& path, const QString& name, bool bom,
                           const FileDiskMeta* expected, const QVector<QByteArray>& chunks) {
    QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
    bool valid = true;
    auto result = FileIO::atomicSave(path, false, expected, [&](const auto& write) {
        const auto prefix = mark(name);
        if (bom && !prefix.isEmpty() && !write(prefix.constData(), int(prefix.size()))) return false;
        for (const auto& chunk : chunks) {
            const QString text = decode(chunk);
            const auto bytes = encode(text, name, &valid);
            if (decode.hasError() || !valid || !write(bytes.constData(), int(bytes.size()))) return false;
        }
        return true;
    });
    if (!valid || decode.hasError()) result.errorMessage = QStringLiteral("存在 %1 无法表示的字符，保存已取消。").arg(name);
    return result;
}
} // namespace litetext
