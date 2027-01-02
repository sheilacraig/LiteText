#include "AtomicFileWriter.h"
#include "PagedFile.h"
#include "FileIO.h"
#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QSaveFile>
#include <algorithm>

namespace litetext {

PagedFile PagedFile::open(const QString& path) {
    const auto source = FileIO::queryDiskMeta(path);
    QFile input(path);
    if (!source.exists || !FileIO::openSharedRead(input)) return {};
    return fromInspected(path, source, input.peek(3) == QByteArray::fromHex("efbbbf"));
}

PagedFile PagedFile::fromInspected(const QString& path, const FileDiskMeta& source, bool bom) {
    if (!source.exists || source.fileSize < (bom ? 3 : 0)) return {};
    PagedFile file;
    file.path = path;
    file.source = source;
    file.bom = bom;
    file.size = file.source.fileSize - (file.bom ? 3 : 0);
    if (file.size > 0) file.pieces.append({file.bom ? 3 : 0, file.size, {}});
    file.rebuildPieceIndex();
    return file;
}

bool PagedFile::matchesOriginalDisk() const {
    if (!source.exists) return false;
    const qint64 origOffset = bom ? 3 : 0;
    const qint64 origSize = std::max<qint64>(0, source.fileSize - origOffset);
    if (size != origSize) return false;
    if (origSize == 0) return pieces.isEmpty();
    return pieces.size() == 1 && pieces.first().added.isEmpty() &&
           pieces.first().offset == origOffset && pieces.first().length == origSize;
}

void PagedFile::rebuildPieceIndex() {
    pieceEnds.clear();
    pieceEnds.reserve(pieces.size());
    qint64 acc = 0;
    for (const auto& p : pieces) {
        acc += p.length;
        pieceEnds.append(acc);
    }
}

PagedFile::Page PagedFile::readSlice(const QString& path, qint64 offset, qint64 length) {
    Page result;
    if (length > FileLimits::regularBytes) {
        result.error = QStringLiteral("切片长度超过常规编辑上限（%1 字节），请缩小长度后重试。")
                           .arg(FileLimits::regularBytes);
        return result;
    }
    const auto file = open(path);
    if (!file.source.exists) {
        result.error = QStringLiteral("无法打开文件。");
        return result;
    }
    const qint64 clampedLen = std::max<qint64>(0, length);
    const qint64 first = std::clamp<qint64>(offset, 0, file.size);
    const qint64 last = std::clamp<qint64>(first + clampedLen, first, file.size);
    const qint64 base = std::max<qint64>(0, first - 4);
    const qint64 count = std::min<qint64>(file.size, last + 4) - base;
    auto block = file.read(base, count);
    if (block.size() != count || !file.unchanged()) {
        result.error = QStringLiteral("源文件已变化或读取失败，请重新加载。");
        return result;
    }
    auto boundary = [&](qint64 i) {
        while (i > 0 && i < count && (static_cast<unsigned char>(block.at(i)) & 0xc0) == 0x80) --i;
        if (i > 0 && i < count && block.at(i - 1) == '\r' && block.at(i) == '\n') --i;
        return i;
    };
    const auto lo = boundary(first - base);
    auto hi = boundary(last - base);
    if (hi == lo && last > first && hi < count) {
        ++hi;
        while (hi < count && (static_cast<unsigned char>(block.at(hi)) & 0xc0) == 0x80) ++hi;
        if (hi < count && block.at(hi-1) == '\r' && block.at(hi) == '\n') ++hi;
    }
    result.start = base + lo;
    result.startsMidLine = lo > 0 && block.at(lo - 1) != '\r' && block.at(lo - 1) != '\n';
    result.bytes = std::move(block).mid(lo, std::max<qint64>(0, hi - lo));
    if (result.bytes.contains('\0') || !result.bytes.isValidUtf8() || (last > first && hi <= lo))
        result.error = QStringLiteral("当前区间不是有效 UTF-8 文本，已停止加载。");
    return result;
}

bool PagedFile::unchanged() const {
    return source.exists && FileIO::queryDiskMeta(path) == source;
}

bool PagedFile::stream(qint64 start, qint64 length, const Sink& sink) const {
    if (start < 0 || start > size || length < 0 || length > size - start || !unchanged()) return false;
    if (length == 0) return true;
    QFile file(path);
    if (!FileIO::openSharedRead(file)) return false;
    QByteArray block;
    qsizetype idx = 0;
    if (pieceEnds.size() == pieces.size() && !pieces.isEmpty()) {
        auto it = std::upper_bound(pieceEnds.cbegin(), pieceEnds.cend(), start);
        idx = qsizetype(it - pieceEnds.cbegin());
        if (idx > 0) start -= pieceEnds[idx - 1];
    } else {
        while (idx < pieces.size() && start >= pieces[idx].length) {
            start -= pieces[idx].length;
            ++idx;
        }
    }
    for (; idx < pieces.size() && length > 0; ++idx) {
        const auto& piece = pieces[idx];
        auto left = std::min(piece.length - start, length);
        if (piece.added.isEmpty() && !file.seek(piece.offset + start)) return false;
        while (left > 0) {
            const int n = int(std::min<qint64>(left, FileIO::kStreamChunkSize));
            if (piece.added.isEmpty()) {
                if (block.size() < n) block.resize(n);
                if (file.read(block.data(), n) != n || !sink(block.constData(), n)) return false;
            } else if (!sink(piece.added.constData() + piece.offset + start, n)) return false;
            left -= n;
            length -= n;
            start += n;
        }
        start = 0;
    }
    return length == 0 && unchanged();
}

QByteArray PagedFile::read(qint64 start, qint64 length) const {
    QByteArray bytes;
    if (!stream(start, length, [&](const char* data, int n) {
        if (bytes.isEmpty() && length <= FileLimits::regularBytes + 8) bytes.reserve(length);
        bytes.append(data, n);
        return true;
    })) return {};
    return bytes;
}

static PagedFile::Page pageFromBlock(const QByteArray& block, qint64 size, qint64 first, qint64 last,
                                     qint64 base, bool backward);

PagedFile::Page PagedFile::firstPage(const QByteArray& prefix, qint64 payloadSize) {
    return pageFromBlock(prefix, payloadSize, 0, std::min(payloadSize, windowSize), 0, false);
}

PagedFile::Page PagedFile::page(qint64 offset, bool backward) const {
    offset = std::clamp<qint64>(offset, 0, size);
    const auto first = backward ? std::max<qint64>(0, offset - windowSize) : offset;
    const auto last = backward ? offset : std::min(size, offset + windowSize);
    const auto base = std::max<qint64>(first - 4, 0);
    const auto count = std::min(size, last + 4) - base;
    auto block = read(base, count);
    if (block.size() != count || !unchanged()) {
        Page result;
        result.error = QStringLiteral("源文件已变化或读取失败，请重新加载。");
        return result;
    }
    return pageFromBlock(block, size, first, last, base, backward);
}

static PagedFile::Page pageFromBlock(const QByteArray& block, qint64 size, qint64 first, qint64 last,
                                     qint64 base, bool backward) {
    PagedFile::Page result;
    const auto count = block.size();
    if (size < 0 || count < std::min(size, last + 4) - base) {
        result.error = QStringLiteral("读取分页数据不完整。");
        return result;
    }
    auto boundary = [&](qint64 i) {
        while (i > 0 && i < count && (static_cast<unsigned char>(block.at(i)) & 0xc0) == 0x80) --i;
        if (i > 0 && i < count && block.at(i-1) == '\r' && block.at(i) == '\n') --i;
        return i;
    };
    auto lo = boundary(first - base);
    auto hi = boundary(last - base);
    if (hi == lo && last > first && hi < count) {
        ++hi;
        while (hi < count && (static_cast<unsigned char>(block.at(hi)) & 0xc0) == 0x80) ++hi;
        if (hi < count && block.at(hi-1) == '\r' && block.at(hi) == '\n') ++hi;
    }
    // 优先在换行处切段，超长单行按完整 UTF-8 字符边界切分。
    if (backward && first > 0) {
        const auto p = block.indexOf('\n', lo);
        if (p >= 0 && p < lo + 4096 && p + 1 < hi) lo = p + 1;
    } else if (!backward && last < size && hi > lo) {
        const auto p = block.lastIndexOf('\n', hi - 1);
        if (p >= lo && p > hi - 4096) hi = p + 1;
    }
    result.start = base + lo;
    result.startsMidLine = lo>0 && block.at(lo-1)!='\r' && block.at(lo-1)!='\n';
    result.bytes = block.mid(lo, hi - lo);
    if (result.bytes.contains('\0') || !result.bytes.isValidUtf8() || (last > first && hi <= lo))
        result.error = QStringLiteral("当前区间不是有效 UTF-8 文本，已停止加载。");
    return result;
}

void PagedFile::replace(qint64 start, qint64 length, const QByteArray& text) {
    if (start < 0 || length < 0 || start > size || length > size - start) return;
    QVector<Piece> next;
    const auto append = [&](qint64 from, qint64 to) {
        qint64 at = 0;
        for (const auto& piece : pieces) {
            const auto a = std::max(from, at);
            const auto b = std::min(to, at + piece.length);
            if (a < b) next.append({piece.offset + a - at, b - a, piece.added});
            at += piece.length;
        }
    };
    append(0, start);
    if (!text.isEmpty()) next.append({0, text.size(), text});
    append(start + length, size);
    pieces.swap(next);
    size += text.size() - length;
    rebuildPieceIndex();
}

namespace {
void hashRange(QCryptographicHash& hash,qint64 offset,qint64 length) {
    hash.addData(QByteArray::number(offset)+":"+QByteArray::number(length)+";");
}
}
bool PagedFile::writeDiff(const QString& target) const {
    if (!unchanged() || FileIO::canonicalPathKey(path) == FileIO::canonicalPathKey(target)) return false;
    QSaveFile out(target);
    if (!out.open(QIODevice::WriteOnly)) return false;
    QDataStream s(&out);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(FileIO::canonicalPathKey(path).toUtf8());
    qint64 added=0;
    if (pieces.size()>1000000) return false;
    s << quint32(0x4c544432) << source.fileSize << source.mtime100ns << qint64(pieces.size());
    for (const auto& p : pieces) {
        const auto diskOffset=p.added.isEmpty()?p.offset:qint64(-1);
        s << diskOffset << p.length;
        hashRange(hash,diskOffset,p.length);
        if (!p.added.isEmpty()) {
            added+=p.length;
            if (added>100000000) return false;
            hash.addData(QByteArrayView(p.added).sliced(p.offset,p.length));
        }
        if (!p.added.isEmpty() && out.write(p.added.constData()+p.offset, p.length) != p.length) return false;
    }
    if (out.write(hash.result())!=32) return false;
    return s.status() == QDataStream::Ok && unchanged() && AtomicFileWriter::syncToDisk(out) && out.commit();
}

bool PagedFile::readDiff(const QString& diff) {
    QFile file(diff);
    if (!unchanged() || !file.open(QIODevice::ReadOnly)) return false;
    QDataStream s(&file);
    quint32 tag = 0;
    qint64 bytes = 0, count = 0;
    quint64 stamp = 0;
    s >> tag >> bytes >> stamp >> count;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(FileIO::canonicalPathKey(path).toUtf8());
    if (tag != 0x4c544432 || bytes != source.fileSize || stamp != source.mtime100ns ||
        count < 0 || count > 1000000) return false;
    QVector<Piece> next;
    qint64 total = 0, previous = bom ? 3 : 0, added = 0;
    for (qint64 i = 0; i < count; ++i) {
        qint64 offset = 0, n = 0;
        s >> offset >> n;
        if (s.status() != QDataStream::Ok || n <= 0 || n > INT64_MAX - total) return false;
        hashRange(hash,offset,n);
        if (offset == -1) {
            if (n > file.bytesAvailable() || n > 100000000 - added) return false;
            auto data = file.read(n);
            if (data.size() != n || data.contains('\0') || !data.isValidUtf8()) return false;
            hash.addData(data);
            added += n;
            next.append({0, n, data});
        } else {
            if (offset < previous || n > bytes - offset) return false;
            next.append({offset, n, {}});
            previous = offset + n;
        }
        total += n;
    }
    if (s.status()!=QDataStream::Ok || file.read(32)!=hash.result() || !file.atEnd() || !unchanged()) return false;
    pieces.swap(next);
    size = total;
    rebuildPieceIndex();
    return true;
}

} // namespace litetext
