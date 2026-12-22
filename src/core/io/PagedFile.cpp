#include "PagedFile.h"
#include "FileIO.h"
#include "core/storage/AppPaths.h"
#include "core/text/LiteralMatcher.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <bit>
#include <cstring>
#include <future>
#include <mutex>
#include <thread>
#include <vector>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#include <QDataStream>
#include <QFile>
#include <QSaveFile>
#include <algorithm>

namespace litetext {

PagedFile PagedFile::open(const QString& path) {
    const auto source = FileIO::queryDiskMeta(path);
    QFile input(path);
    if (!source.exists || !input.open(QIODevice::ReadOnly)) return {};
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
    const auto file = open(path);
    if (!file.source.exists) {
        result.error = QStringLiteral("无法打开文件。");
        return result;
    }
    const qint64 clampedLen = std::clamp<qint64>(length, 0, FileLimits::regularBytes);
    const qint64 first = std::clamp<qint64>(offset, 0, file.size);
    const qint64 last = std::clamp<qint64>(first + clampedLen, first, file.size);
    const qint64 base = std::max<qint64>(0, first - 4);
    const qint64 count = std::min<qint64>(file.size, last + 4) - base;
    const auto block = file.read(base, count);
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
    const auto hi = boundary(last - base);
    result.start = base + lo;
    result.startsMidLine = lo > 0 && block.at(lo - 1) != '\r' && block.at(lo - 1) != '\n';
    result.bytes = block.mid(lo, std::max<qint64>(0, hi - lo));
    if (result.bytes.contains('\0') || !result.bytes.isValidUtf8() || (last > first && hi <= lo))
        result.error = QStringLiteral("当前区间不是有效 UTF-8 文本，已停止加载。");
    return result;
}

QString PagedFile::indexCachePath(const QString& path) {
    const auto key = FileIO::canonicalPathKey(path);
    const auto id = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir(AppPaths::localDataDir()).filePath(QStringLiteral("indexes/") + QString::fromLatin1(id) + QStringLiteral(".ltidx"));
}

bool PagedFile::saveIndexCache(const Index& idx) const {
    if (!idx.complete || idx.checkpoints.isEmpty() || !isUnmodifiedDisk()) return false;
    const auto target = indexCachePath(path);
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) return false;
    QSaveFile out(target);
    if (!out.open(QIODevice::WriteOnly)) return false;
    QDataStream s(&out);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto feed = [&](qint64 v) {
        s << v;
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(&v), sizeof(v)));
    };
    const auto keyBytes = FileIO::canonicalPathKey(path).toUtf8();
    hash.addData(keyBytes);
    const quint32 magic = 0x4c544931u;
    const quint8 hasBom = bom ? 1 : 0;
    s << magic << source.fileSize << source.mtime100ns << hasBom;
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&source.fileSize), sizeof(source.fileSize)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&source.mtime100ns), sizeof(source.mtime100ns)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&hasBom), sizeof(hasBom)));
    feed(idx.stride);
    feed(idx.lines);
    feed(qint64(idx.checkpoints.size()));
    for (const qint64 cp : idx.checkpoints) feed(cp);
    if (out.write(hash.result()) != 32) return false;
    if (!(s.status() == QDataStream::Ok && unchanged() && out.commit())) return false;
    // LRU 清理索引缓存目录，限制最多 64 个文件且总大小 ≤ 256 MiB，防止长期无限膨胀。
    const QDir cacheDir(QFileInfo(target).absolutePath());
    auto entries = cacheDir.entryInfoList({QStringLiteral("*.ltidx")}, QDir::Files, QDir::Time);
    constexpr int kMaxFiles = 64;
    constexpr qint64 kMaxTotalBytes = 256LL * 1024 * 1024;
    qint64 totalBytes = 0;
    for (int i = 0; i < entries.size(); ++i) {
        totalBytes += entries[i].size();
        if (i >= kMaxFiles || totalBytes > kMaxTotalBytes) {
            if (FileIO::canonicalPathKey(entries[i].absoluteFilePath()) != FileIO::canonicalPathKey(target))
                QFile::remove(entries[i].absoluteFilePath());
        }
    }
    return true;
}

bool PagedFile::loadIndexCache(Index& out) const {
    if (!isUnmodifiedDisk()) return false;
    QFile file(indexCachePath(path));
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) return false;
    QDataStream s(&file);
    quint32 magic = 0;
    qint64 fsize = 0, stride = 0, lines = 0, count = 0;
    quint64 stamp = 0;
    quint8 hasBom = 0;
    s >> magic >> fsize >> stamp >> hasBom >> stride >> lines >> count;
    if (s.status() != QDataStream::Ok || magic != 0x4c544931u || fsize != source.fileSize ||
        stamp != source.mtime100ns || (hasBom != 0) != bom || stride < 1 || lines < 1 ||
        count < 1 || count > 4 * 1024 * 1024)
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto keyBytes = FileIO::canonicalPathKey(path).toUtf8();
    hash.addData(keyBytes);
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&fsize), sizeof(fsize)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&stamp), sizeof(stamp)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&hasBom), sizeof(hasBom)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&stride), sizeof(stride)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&lines), sizeof(lines)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&count), sizeof(count)));
    QVector<qint64> cps;
    cps.reserve(qsizetype(count));
    qint64 prev = -1;
    for (qint64 i = 0; i < count; ++i) {
        qint64 cp = 0;
        s >> cp;
        if (s.status() != QDataStream::Ok || cp < 0 || cp > size || cp < prev) return false;
        if (i == 0 && cp != 0) return false;
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(&cp), sizeof(cp)));
        cps.append(cp);
        prev = cp;
    }
    if (s.status() != QDataStream::Ok || file.read(32) != hash.result() || !file.atEnd() || !unchanged())
        return false;
    out.checkpoints = std::move(cps);
    out.stride = stride;
    out.lines = lines;
    out.complete = true;
    return true;
}

bool PagedFile::unchanged() const {
    return source.exists && FileIO::queryDiskMeta(path) == source;
}

bool PagedFile::stream(qint64 start, qint64 length, const Sink& sink) const {
    if (start < 0 || start > size || length < 0 || length > size - start || !unchanged()) return false;
    if (length == 0) return true;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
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

PagedFile::Index PagedFile::index(const std::atomic<bool>& stop) const {
    Index idx;
    idx.checkpoints.append(0);
    auto newline = [&](qint64 at) {
        if (idx.lines++ % idx.stride == 0) idx.checkpoints.append(at);
        if (idx.checkpoints.size() == 4 * 1024 * 1024) {
            for (qsizetype i = 0; i < idx.checkpoints.size()/2; ++i)
                idx.checkpoints[i] = idx.checkpoints[2*i];
            idx.checkpoints.resize(idx.checkpoints.size()/2);
            idx.stride *= 2;
        }
    };
    constexpr qint64 kParallelThreshold = 16 * 1024 * 1024;
    if (size >= kParallelThreshold && isUnmodifiedDisk()) {
        // 4 MiB 分块并行 SIMD 扫描，每块输出 512 KiB 换行位图，总内存严格有界（≤ 64 MiB）。
        constexpr qint64 kBlockBytes = 4 * 1024 * 1024;
        constexpr int kWaveBlocks = 32;
        const qint64 diskBase = pieces.first().offset;
        const qint64 totalBlocks = (size + kBlockBytes - 1) / kBlockBytes;
        const int workers = std::clamp(int(std::thread::hardware_concurrency()), 2, 8);
        bool failed = false;
        for (qint64 waveStart = 0; waveStart < totalBlocks && !stop && !failed; waveStart += kWaveBlocks) {
            const int waveCount = int(std::min<qint64>(kWaveBlocks, totalBlocks - waveStart));
            struct BlockMask {
                qint64 lo = 0;
                std::vector<uint64_t> words;
                bool ok = false;
            };
            std::vector<BlockMask> masks(static_cast<size_t>(waveCount));
            std::atomic<int> nextSlot{0};
            auto scanWorker = [&] {
                QFile f(path);
                if (!f.open(QIODevice::ReadOnly)) return;
                QByteArray buf(qsizetype(kBlockBytes + 1), Qt::Uninitialized);
                while (!stop) {
                    const int slot = nextSlot.fetch_add(1, std::memory_order_relaxed);
                    if (slot >= waveCount) break;
                    const qint64 b = waveStart + slot;
                    const qint64 lo = b * kBlockBytes;
                    const qint64 len = std::min<qint64>(kBlockBytes, size - lo);
                    const bool hasNext = lo + len < size;
                    const qint64 toRead = len + (hasNext ? 1 : 0);
                    if (!f.seek(diskBase + lo) || f.read(buf.data(), toRead) != toRead) break;
                    auto& out = masks[size_t(slot)];
                    out.lo = lo;
                    out.words.assign(size_t((len + 63) / 64), 0);
                    const char* data = buf.data();
                    const char nextByte = hasNext ? data[len] : '\0';
                    qint64 i = 0;
#if defined(__SSE2__) || defined(_M_X64)
                    const auto lf = _mm_set1_epi8('\n');
                    const auto cr = _mm_set1_epi8('\r');
                    for (; i + 16 <= len; i += 16) {
                        const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
                        const unsigned lfMask = unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(v, lf)));
                        const unsigned crMask = unsigned(_mm_movemask_epi8(_mm_cmpeq_epi8(v, cr)));
                        unsigned eol = lfMask;
                        if (crMask) {
                            const char after16 = (i + 16 < len) ? data[i + 16] : nextByte;
                            const unsigned nextLf = (lfMask >> 1) | (after16 == '\n' ? 0x8000u : 0u);
                            eol |= (crMask & ~nextLf);
                        }
                        if (eol) out.words[size_t(i >> 6)] |= (uint64_t(eol) << (i & 63));
                    }
#endif
                    for (; i < len; ++i) {
                        const char c = data[i];
                        if (c == '\n' || (c == '\r' && ((i + 1 < len) ? data[i + 1] : nextByte) != '\n'))
                            out.words[size_t(i >> 6)] |= (uint64_t{1} << (i & 63));
                    }
                    out.ok = true;
                }
            };
            std::vector<std::future<void>> pool;
            const int activeWorkers = std::min(workers, waveCount);
            pool.reserve(size_t(activeWorkers - 1));
            for (int t = 1; t < activeWorkers; ++t)
                pool.push_back(std::async(std::launch::async, scanWorker));
            scanWorker();
            for (auto& fut : pool) fut.get();
            for (int slot = 0; slot < waveCount; ++slot) {
                if (stop || !masks[size_t(slot)].ok) { failed = true; break; }
                const auto& m = masks[size_t(slot)];
                for (size_t w = 0; w < m.words.size(); ++w) {
                    uint64_t bits = m.words[w];
                    if (!bits) continue;
                    const int pop = std::popcount(bits);
                    const qint64 rem = idx.lines % idx.stride;
                    const qint64 need = rem ? (idx.stride - rem) : 0;
                    if (need > 0 && pop <= need) {
                        idx.lines += pop;
                        continue;
                    }
                    while (bits) {
                        const int bit = std::countr_zero(bits);
                        bits &= bits - 1;
                        newline(m.lo + qint64(w) * 64 + bit + 1);
                    }
                }
            }
        }
        idx.complete = !stop && !failed && unchanged();
        return idx;
    }

    qint64 pos = 0;
    bool cr = false;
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
    constexpr qint64 kParallelThreshold = 16 * 1024 * 1024;
    if (countOnly && size >= kParallelThreshold && overlap <= 1024 * 1024 && isUnmodifiedDisk()) {
        constexpr qint64 kBlockBytes = 4 * 1024 * 1024;
        constexpr int kWaveBlocks = 16;
        const qint64 diskBase = pieces.first().offset;
        const qint64 totalBlocks = (size + kBlockBytes - 1) / kBlockBytes;
        const int workers = std::clamp(int(std::thread::hardware_concurrency()), 2, 8);
        qint64 consumed = 0;
        bool failed = false;
        for (qint64 waveStart = 0; waveStart < totalBlocks && !stop && !failed; waveStart += kWaveBlocks) {
            const int waveCount = int(std::min<qint64>(kWaveBlocks, totalBlocks - waveStart));
            struct BlockCount {
                qint64 count = 0;
                qint64 lastEnd = 0;
                bool ok = false;
            };
            std::vector<BlockCount> counts(static_cast<size_t>(waveCount));
            std::atomic<int> nextSlot{0};
            auto scanWorker = [&] {
                QFile f(path);
                if (!f.open(QIODevice::ReadOnly)) return;
                QByteArray buf(qsizetype(kBlockBytes + overlap + 8), Qt::Uninitialized);
                while (!stop) {
                    const int slot = nextSlot.fetch_add(1, std::memory_order_relaxed);
                    if (slot >= waveCount) break;
                    const qint64 b = waveStart + slot;
                    const qint64 blockLo = b * kBlockBytes;
                    const qint64 blockHi = std::min<qint64>(size, blockLo + kBlockBytes);
                    const qint64 readHi = std::min<qint64>(size, blockHi + overlap);
                    const qint64 toRead = readHi - blockLo;
                    if (!f.seek(diskBase + blockLo) || f.read(buf.data(), toRead) != toRead) break;
                    qsizetype skip = 0;
                    if (!matchCase)
                        while (skip < toRead && (static_cast<unsigned char>(buf[size_t(skip)]) & 0xc0) == 0x80) ++skip;
                    auto& out = counts[size_t(slot)];
                    if (skip < toRead) {
                        scanLiteralMatches(QByteArrayView(buf.data() + skip, toRead - skip), needle, matchCase,
                            [&](int64_t a, int64_t end) {
                                const qint64 at = blockLo + skip + a;
                                if (at >= blockHi) return false;
                                ++out.count;
                                out.lastEnd = blockLo + skip + end;
                                return true;
                            }, &stop);
                    }
                    out.ok = !stop;
                }
            };
            std::vector<std::future<void>> pool;
            const int activeWorkers = std::min(workers, waveCount);
            pool.reserve(size_t(activeWorkers - 1));
            for (int t = 1; t < activeWorkers; ++t)
                pool.push_back(std::async(std::launch::async, scanWorker));
            scanWorker();
            for (auto& fut : pool) fut.get();
            for (int slot = 0; slot < waveCount; ++slot) {
                if (stop || !counts[size_t(slot)].ok) { failed = true; break; }
                const qint64 b = waveStart + slot;
                const qint64 blockLo = b * kBlockBytes;
                const qint64 blockHi = std::min<qint64>(size, blockLo + kBlockBytes);
                if (consumed <= blockLo) {
                    result.count += counts[size_t(slot)].count;
                    if (counts[size_t(slot)].lastEnd > consumed) consumed = counts[size_t(slot)].lastEnd;
                } else {
                    // 上一块末尾的匹配跨越块边界，仅从 consumed 精确重扫本块以保非重叠语义一致。
                    const qint64 readHi = std::min<qint64>(size, blockHi + overlap);
                    const auto bytes = read(blockLo, readHi - blockLo);
                    if (bytes.size() != readHi - blockLo) { failed = true; break; }
                    qsizetype skip = qsizetype(std::max<qint64>(0, consumed - blockLo));
                    while (skip < bytes.size() && (static_cast<unsigned char>(bytes.at(skip)) & 0xc0) == 0x80) ++skip;
                    if (skip < bytes.size()) {
                        scanLiteralMatches(QByteArrayView(bytes).sliced(skip), needle, matchCase,
                            [&](int64_t a, int64_t end) {
                                const qint64 at = blockLo + skip + a;
                                if (at >= blockHi) return false;
                                ++result.count;
                                consumed = blockLo + skip + end;
                                return true;
                            }, &stop);
                    }
                }
            }
        }
        if (failed || stop || !unchanged()) result.count = -1;
        return result;
    }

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
    const qint64 spanLo = forward ? start : 0;
    const qint64 spanHi = forward ? size : start;
    constexpr qint64 kParallelThreshold = 16 * 1024 * 1024;
    if (spanHi - spanLo >= kParallelThreshold && overlap <= 1024 * 1024 && isUnmodifiedDisk()) {
        // 多线程按搜索方向领取 4 MiB 块，命中即收窄最远有效块并提前收敛。
        constexpr qint64 kBlockBytes = 4 * 1024 * 1024;
        const qint64 diskBase = pieces.first().offset;
        const qint64 totalBlocks = (spanHi - spanLo + kBlockBytes - 1) / kBlockBytes;
        const int workers = std::clamp(int(std::thread::hardware_concurrency()), 2, 8);
        std::atomic<qint64> nextStep{0};
        std::atomic<qint64> bestBlock{forward ? totalBlocks : -1};
        std::atomic<bool> ioError{false};
        std::mutex hitMutex;
        qint64 bestPos = -1;
        auto worker = [&] {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly)) { ioError = true; return; }
            QByteArray buf(qsizetype(kBlockBytes + overlap), Qt::Uninitialized);
            while (!stop && !ioError.load(std::memory_order_relaxed)) {
                const qint64 step = nextStep.fetch_add(1, std::memory_order_relaxed);
                if (step >= totalBlocks) break;
                const qint64 b = forward ? step : (totalBlocks - 1 - step);
                const qint64 curBest = bestBlock.load(std::memory_order_relaxed);
                if (forward ? (b >= curBest) : (b <= curBest)) break;
                const qint64 blockLo = spanLo + b * kBlockBytes;
                const qint64 blockHi = std::min<qint64>(spanHi, blockLo + kBlockBytes);
                const qint64 readHi = std::min<qint64>(spanHi, blockHi + overlap);
                const qint64 toRead = readHi - blockLo;
                if (toRead < needle.size()) continue;
                if (!f.seek(diskBase + blockLo) || f.read(buf.data(), toRead) != toRead) {
                    ioError = true;
                    break;
                }
                const qsizetype validLen = qsizetype(blockHi - blockLo);
                qsizetype found = -1;
                const QByteArrayView view(buf.data(), qsizetype(toRead));
                if (forward) {
                    qsizetype offset = 0;
                    const qsizetype limit = std::min<qsizetype>(validLen, qsizetype(toRead) - needle.size() + 1);
                    for (int checks = 0; offset < limit; ++checks) {
                        if (checks >= 128) {
                            const auto idx = view.indexOf(needle, offset);
                            if (idx >= 0 && idx < validLen) found = idx;
                            break;
                        }
                        const auto* p = static_cast<const char*>(std::memchr(buf.data() + offset, needle[0], size_t(limit - offset)));
                        if (!p) break;
                        if (std::memcmp(p, needle.constData(), size_t(needle.size())) == 0) {
                            found = qsizetype(p - buf.data());
                            break;
                        }
                        offset = qsizetype(p - buf.data()) + 1;
                    }
                } else {
                    const auto idx = view.lastIndexOf(needle, validLen - 1);
                    if (idx >= 0 && idx < validLen) found = idx;
                }
                if (found >= 0) {
                    std::lock_guard lock(hitMutex);
                    const qint64 latest = bestBlock.load(std::memory_order_relaxed);
                    if (forward ? (b < latest) : (b > latest)) {
                        bestBlock.store(b, std::memory_order_relaxed);
                        bestPos = blockLo + found;
                    }
                    break;
                }
            }
        };
        std::vector<std::future<void>> pool;
        const int activeWorkers = int(std::min<qint64>(workers, totalBlocks));
        pool.reserve(size_t(activeWorkers - 1));
        for (int t = 1; t < activeWorkers; ++t)
            pool.push_back(std::async(std::launch::async, worker));
        worker();
        for (auto& fut : pool) fut.get();
        return (stop || ioError || !unchanged()) ? -1 : bestPos;
    }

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
    rebuildPieceIndex();
    return true;
}
} // namespace litetext
