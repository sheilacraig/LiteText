#include "AtomicFileWriter.h"
#include "PagedFile.h"
#include "FileIO.h"
#include "core/storage/AppPaths.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QDataStream>
#include <QFile>
#include <QSaveFile>
#include <algorithm>
#include <bit>
#include <future>
#include <thread>
#include <vector>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace litetext {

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
    const quint32 magic = 0x4c544932u;
    const quint8 hasBom = bom ? 1 : 0;
    s << magic << source.fileSize << source.mtime100ns << source.volumeSerial << source.fileIndex << hasBom;
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&source.fileSize), sizeof(source.fileSize)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&source.mtime100ns), sizeof(source.mtime100ns)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&source.volumeSerial), sizeof(source.volumeSerial)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&source.fileIndex), sizeof(source.fileIndex)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&hasBom), sizeof(hasBom)));
    feed(idx.stride);
    feed(idx.lines);
    feed(qint64(idx.checkpoints.size()));
    for (const qint64 cp : idx.checkpoints) feed(cp);
    if (out.write(hash.result()) != 32) return false;
    if (!(s.status() == QDataStream::Ok && unchanged() && AtomicFileWriter::syncToDisk(out) && out.commit())) return false;
    // LRU 清理索引缓存目录，限制最多 64 个文件且总大小 ≤ 256 MiB，防止长期无限膨胀。
    const QDir cacheDir(QFileInfo(target).absolutePath());
    auto entries = cacheDir.entryInfoList({QStringLiteral("*.ltidx")}, QDir::Files, QDir::Time);
    constexpr int kMaxFiles = 64;
    constexpr qint64 kMaxTotalBytes = 256LL * 1024 * 1024;
    const QString targetKey = FileIO::canonicalPathKey(target);
    int keptFiles = 0;
    qint64 totalBytes = 0;
    for (int i = 0; i < entries.size(); ++i) {
        const QString entryPath = entries[i].absoluteFilePath();
        const qint64 entrySize = entries[i].size();
        const bool isTarget = FileIO::canonicalPathKey(entryPath) == targetKey;
        if (!isTarget && (keptFiles >= kMaxFiles || totalBytes + entrySize > kMaxTotalBytes)) {
            QFile::remove(entryPath);
            continue;
        }
        ++keptFiles;
        totalBytes += entrySize;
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
    quint64 stamp = 0, fileIdx = 0;
    quint32 volSerial = 0;
    quint8 hasBom = 0;
    s >> magic >> fsize >> stamp >> volSerial >> fileIdx >> hasBom >> stride >> lines >> count;
    if (s.status() != QDataStream::Ok || magic != 0x4c544932u || fsize != source.fileSize ||
        stamp != source.mtime100ns || volSerial != source.volumeSerial || fileIdx != source.fileIndex ||
        (hasBom != 0) != bom || stride < 1 || lines < 1 ||
        count != (lines - 1) / stride + 1 || count > 4 * 1024 * 1024)
        return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto keyBytes = FileIO::canonicalPathKey(path).toUtf8();
    hash.addData(keyBytes);
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&fsize), sizeof(fsize)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&stamp), sizeof(stamp)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&volSerial), sizeof(volSerial)));
    hash.addData(QByteArrayView(reinterpret_cast<const char*>(&fileIdx), sizeof(fileIdx)));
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
                if (!FileIO::openSharedRead(f)) return;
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
    if (cr) {
        const auto next=read(position,1);
        if (next.size()!=1) return -1;
        if (next!="\n") ++lines;
    }
    return lines;
}

qint64 PagedFile::positionOfLine(const Index& idx, qint64 line, const std::atomic<bool>& stop) const {
    if (line < 1 || (idx.complete && line > idx.lines)) return -1;
    const auto slot = idx.complete ? (line - 1) / idx.stride : 0;
    if (idx.complete && (slot < 0 || slot >= idx.checkpoints.size())) return -1;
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
    if (position < 0 || position > size || stop || !unchanged()) return {-1, -1};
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
    if (stop || !unchanged()) return {-1,-1};
    return {start,end};
}

} // namespace litetext
