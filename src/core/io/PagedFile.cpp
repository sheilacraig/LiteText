#include "PagedFile.h"
#include "FileIO.h"
#include "core/text/LiteralMatcher.h"
#include <QCryptographicHash>
#include <bit>
#include <cstring>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#include <QDataStream>
#include <QFile>
#include <QSaveFile>
#include <algorithm>

namespace litetext {

PagedFile PagedFile::open(const QString& path) {
    PagedFile file;
    file.path = path;
    file.source = FileIO::queryDiskMeta(path);
    QFile input(path);
    if (!file.source.exists || !input.open(QIODevice::ReadOnly)) return {};
    file.bom = input.peek(3) == QByteArray::fromHex("efbbbf");
    file.size = file.source.fileSize - (file.bom ? 3 : 0);
    if (file.size > 0) file.pieces.append({file.bom ? 3 : 0, file.size, {}});
    return file;
}

bool PagedFile::unchanged() const {
    return source.exists && FileIO::queryDiskMeta(path) == source;
}

bool PagedFile::stream(qint64 start, qint64 length, const Sink& sink) const {
    if (start < 0 || start > size || length < 0 || length > size - start || !unchanged()) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    for (const auto& piece : pieces) {
        if (!length) break;
        if (start >= piece.length) { start -= piece.length; continue; }
        auto left = std::min(piece.length - start, length);
        if (piece.added.isEmpty() && !file.seek(piece.offset + start)) return false;
        while (left > 0) {
            const int n = int(std::min<qint64>(left, FileIO::kStreamChunkSize));
            if (piece.added.isEmpty()) {
                const auto block = file.read(n);
                if (block.size() != n || !sink(block.constData(), n)) return false;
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
        bytes.append(data, n);
        return true;
    })) return {};
    return bytes;
}

PagedFile::Page PagedFile::page(qint64 offset, bool backward) const {
    offset = std::clamp<qint64>(offset, 0, size);
    const auto first = backward ? std::max<qint64>(0, offset - windowSize) : offset;
    const auto last = backward ? offset : std::min(size, offset + windowSize);
    const auto base = std::max<qint64>(first - 4, 0);
    const auto count = std::min(size, last + 4) - base;
    auto block = read(base, count);
    Page result;
    if (block.size() != count || !unchanged()) {
        result.error = QStringLiteral("源文件已变化或读取失败，请重新加载。");
        return result;
    }
    auto boundary = [&](qint64 i) {
        while (i > 0 && i < count && (static_cast<unsigned char>(block.at(i)) & 0xc0) == 0x80) --i;
        if (i > 0 && i < count && block.at(i-1) == '\r' && block.at(i) == '\n') --i;
        return i;
    };
    auto lo = boundary(first - base);
    auto hi = boundary(last - base);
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
}

PagedFile::Index PagedFile::index(const std::atomic<bool>& stop) const {
    Index idx;
    idx.checkpoints.append(0);
    qint64 pos = 0;
    bool cr = false;
    auto newline = [&](qint64 at) {
        if (idx.lines++ % idx.stride == 0) idx.checkpoints.append(at);
        if (idx.checkpoints.size() == 4 * 1024 * 1024) {
            for (qsizetype i = 0; i < idx.checkpoints.size()/2; ++i)
                idx.checkpoints[i] = idx.checkpoints[2*i];
            idx.checkpoints.resize(idx.checkpoints.size()/2);
            idx.stride *= 2;
        }
    };
    idx.complete = stream(0, size, [&](const char* data, int n) {
        if (stop) return false;
        int i=0;
        auto mark=[&](int at) {
            if (data[at]=='\n') newline(pos+at+1);
            else if (at+1==n) cr=true;
            else if (data[at+1]!='\n') newline(pos+at+1);
        };
        if (cr && n && data[0]!='\n') newline(pos);
        cr=false;
#if defined(__SSE2__) || defined(_M_X64)
        // 以字节比较筛出换行位置，只有命中的位置才需要处理 CRLF 和稀疏索引。
        const auto lf=_mm_set1_epi8('\n'), carriage=_mm_set1_epi8('\r');
        for (;i+16<=n;i+=16) {
            const auto word=_mm_loadu_si128(reinterpret_cast<const __m128i*>(data+i));
            unsigned bits=unsigned(_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(word,lf),_mm_cmpeq_epi8(word,carriage))));
            while (bits) {
                mark(i+std::countr_zero(bits));
                bits &= bits-1;
            }
        }
#endif
        for (;i<n;++i) if (data[i]=='\r' || data[i]=='\n') mark(i);
        pos+=n;
        return true;
    });
    if (cr) newline(pos);
    return idx;
}

// 由最近的索引点反查字节位置对应的行号偏移。块尾的 CR 必须结合下一块判断。
qint64 PagedFile::lineOffsetAt(const Index& idx, qint64 position, const std::atomic<bool>& stop) const {
    if (position==0) return 0;
    if (!idx.complete || stop || position<0 || position>size) return -1;
    if (position==size) return idx.lines-1;
    const auto it=std::upper_bound(idx.checkpoints.cbegin(),idx.checkpoints.cend(),position);
    const auto slot=it-idx.checkpoints.cbegin()-1;
    if (slot<0) return -1;
    const auto start=idx.checkpoints.at(slot);
    qint64 lines=slot*idx.stride;
    if (lines==idx.lines-1 || start==position) return lines;
    bool cr=false;
    const bool ok=stream(start,position-start,[&](const char* data,int n) {
        if (stop) return false;
        for (int i=0;i<n;++i) {
            if (cr && data[i]!='\n') ++lines;
            if (data[i]=='\n') ++lines;
            cr=data[i]=='\r';
        }
        return true;
    });
    if (!ok || stop) return -1;
    if (cr && read(position,1)!="\n") ++lines;
    return lines;
}

qint64 PagedFile::positionOfLine(const Index& idx, qint64 line, const std::atomic<bool>& stop) const {
    if (line < 1 || (idx.complete && line > idx.lines)) return -1;
    const auto slot = idx.complete ? (line - 1) / idx.stride : 0;
    auto pos = idx.complete ? idx.checkpoints.at(slot) : 0;
    auto skip = line - 1 - slot * idx.stride;
    if (!skip) return pos;
    bool cr = false;
    const auto limit=idx.complete && slot+1<idx.checkpoints.size()?idx.checkpoints[slot+1]:size;
    stream(pos, limit - pos, [&](const char* data, int n) {
        if (stop) return false;
        for (int i = 0; i < n; ++i) {
            if (cr && data[i] != '\n' && --skip == 0) return false;
            ++pos;
            if (data[i] == '\n' && --skip == 0) return false;
            cr = data[i] == '\r';
        }
        return true;
    });
    if (pos == size && cr && skip) --skip;
    return skip || stop || !unchanged() ? -1 : pos;
}

QPair<qint64,qint64> PagedFile::lineBounds(qint64 position, const std::atomic<bool>& stop) const {
    qint64 start=position, end=position;
    while (!stop && start>0) {
        const auto from=std::max<qint64>(0,start-windowSize);
        const auto bytes=read(from,start-from);
        if (bytes.isEmpty()) return {-1,-1};
        const auto pos=std::max(bytes.lastIndexOf('\r'),bytes.lastIndexOf('\n'));
        start=from+pos+1;
        if (pos>=0) break;
    }
    while (!stop && end<size) {
        const auto bytes=read(end,std::min(windowSize,size-end));
        if (bytes.isEmpty()) return {-1,-1};
        const auto cr=bytes.indexOf('\r'), lf=bytes.indexOf('\n');
        const auto pos=cr<0?lf:lf<0?cr:std::min(cr,lf);
        if (pos>=0) { end+=pos; break; }
        end+=bytes.size();
    }
    return {start,end};
}

PagedFile::Match PagedFile::search(const QByteArray& needle, qint64 origin, bool forward,
                                   bool matchCase, bool countOnly, const std::atomic<bool>& stop) const {
    Match result;
    if (needle.isEmpty() || origin<0 || origin>size) return result;
    if (!countOnly && matchCase) {
        result.start=find(needle,origin,forward,stop);
        if (!stop && result.start<0 && origin!=(forward?0:size))
            result.start=find(needle,forward?0:size,forward,stop);
        if (result.start>=0) result.end=result.start+needle.size();
        return result;
    }
    // 相邻块共享右侧余量，按命中起点归属计数。大小写折叠后使用原始 UTF-8 区间。
    const qint64 overlap=matchCase?needle.size():needle.size()*12+4;
    const auto scan=[&](qint64 lo,qint64 hi) {
        qint64 cursor=forward?lo:hi, consumed=lo;
        while (!stop && (forward?cursor<hi:cursor>lo)) {
            const auto begin=forward?cursor:std::max(lo,cursor-FileIO::kStreamChunkSize);
            const auto end=forward?std::min(hi,begin+FileIO::kStreamChunkSize):cursor;
            const auto length=std::min(hi,end+overlap)-begin;
            const auto bytes=read(begin,length);
            if (bytes.size()!=length) { result.count=-1; return; }
            qsizetype skip=std::max<qint64>(0,consumed-begin);
            while (skip<bytes.size() && (bytes.at(skip)&0xc0)==0x80) ++skip;
            if (skip<bytes.size()) {
                scanLiteralMatches(QByteArrayView(bytes).sliced(skip),needle,matchCase,
                    [&](int64_t a,int64_t b) {
                        const auto at=begin+skip+a;
                        if (at>=end) return false;
                        if (countOnly) {
                            ++result.count;
                            consumed=begin+skip+b;
                            return true;
                        }
                        result.start=at;
                        result.end=begin+skip+b;
                        return !forward;
                    },&stop);
            }
            if (result.start>=0) return;
            cursor=forward?end:begin;
        }
    };
    if (countOnly) scan(0,size);
    else {
        scan(forward?origin:0,forward?size:origin);
        // 回绕时覆盖光标两侧，避免遗漏光标停在匹配文本中间的情况。
        if (!stop && result.start<0 && result.count>=0 && origin!=(forward?0:size))
            scan(forward?0:std::max<qint64>(0,origin-overlap),forward?std::min(size,origin+overlap):size);
    }
    return result;
}

qint64 PagedFile::find(const QByteArray& needle, qint64 start, bool forward, const std::atomic<bool>& stop) const {
    if (needle.isEmpty() || start < 0 || start > size) return -1;
    const qint64 overlap = needle.size() - 1;
    if (forward) {
        QByteArray carry;
        qint64 hit=-1, at=start;
        stream(start,size-start,[&](const char* data,int n) {
            if (stop) return false;
            if (!carry.isEmpty()) {
                const auto edge=carry+QByteArray::fromRawData(data,int(std::min<qint64>(n,overlap)));
                const auto offset=edge.indexOf(needle);
                if (offset>=0) { hit=at-carry.size()+offset; return false; }
            }
            const QByteArrayView block(data,n);
            // 首字节稀少时使用向量化字节查找，密集命中时退回 Qt 的子串查找。
            qsizetype offset=0;
            for (int checks=0;offset+needle.size()<=n;++checks) {
                if (checks>=128) {
                    const auto index=block.indexOf(needle,offset);
                    if (index>=0) { hit=at+index; return false; }
                    break;
                }
                const auto* p=static_cast<const char*>(std::memchr(data+offset,needle[0],n-offset-needle.size()+1));
                if (!p) break;
                if (std::memcmp(p,needle.constData(),needle.size())==0) { hit=at+(p-data); return false; }
                offset=p-data+1;
            }
            if (overlap>0) carry=n<overlap?(carry+QByteArray(data,n)).right(overlap):QByteArray(data+n-overlap,overlap);
            at+=n;
            return true;
        });
        return stop || !unchanged()?-1:hit;
    }
    while (!stop && start>0) {
        const auto lo = std::max<qint64>(0, start - FileIO::kStreamChunkSize - overlap);
        const auto hi = start;
        const auto bytes = read(lo, hi - lo);
        if (bytes.size() != hi - lo) return -1;
        const auto hit = bytes.lastIndexOf(needle);
        if (hit >= 0) return lo + hit;
        if (!lo) break;
        start -= FileIO::kStreamChunkSize;
    }
    return -1;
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
    return s.status() == QDataStream::Ok && unchanged() && out.commit();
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
    return true;
}
} // namespace litetext
