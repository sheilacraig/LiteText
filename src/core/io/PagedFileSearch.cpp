#include "PagedFile.h"
#include "FileIO.h"
#include "core/text/LiteralMatcher.h"
#include <QFile>
#include <algorithm>
#include <cstring>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace litetext {

PagedFile::Match PagedFile::search(const QByteArray& needle, qint64 origin, bool forward,
                                   bool matchCase, bool countOnly, const std::atomic<bool>& stop, bool wrap) const {
    Match result;
    if (needle.isEmpty() || origin<0 || origin>size) return result;
    if (!countOnly && matchCase) {
        bool ioError = false;
        result.start = findChecked(needle, origin, forward, stop, &ioError);
        if (wrap && !stop && !ioError && result.start < 0 && origin != (forward ? 0 : size))
            result.start = findChecked(needle, forward ? 0 : size, forward, stop, &ioError);
        if (stop || ioError || !unchanged()) {
            result.count = -1;
            result.start = -1;
        } else if (result.start >= 0) result.end = result.start + needle.size();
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
                if (!FileIO::openSharedRead(f)) return;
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
        const bool ascending = countOnly || forward;
        qint64 cursor=ascending?lo:hi, consumed=lo;
        while (!stop && (ascending?cursor<hi:cursor>lo)) {
            const auto begin=ascending?cursor:std::max(lo,cursor-FileIO::kStreamChunkSize);
            const auto end=ascending?std::min(hi,begin+FileIO::kStreamChunkSize):cursor;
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
                    },&stop,!ascending);
            }
            if (result.start>=0) return;
            cursor=ascending?end:begin;
        }
    };
    if (countOnly) scan(0,size);
    else {
        scan(forward?origin:0,forward?size:origin);
        // 回绕时覆盖光标两侧，避免遗漏光标停在匹配文本中间的情况。
        if (wrap && !stop && result.start<0 && result.count>=0 && origin!=(forward?0:size))
            scan(forward?0:std::max<qint64>(0,origin-overlap),forward?std::min(size,origin+overlap):size);
    }
    if (stop || !unchanged()) {
        result.count = -1;
        result.start = result.end = -1;
    }
    return result;
}

qint64 PagedFile::find(const QByteArray& needle, qint64 start, bool forward, const std::atomic<bool>& stop) const {
    return findChecked(needle, start, forward, stop, nullptr);
}

qint64 PagedFile::findChecked(const QByteArray& needle, qint64 start, bool forward, const std::atomic<bool>& stop,
                              bool* ioErrorOut) const {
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
            if (!FileIO::openSharedRead(f)) { ioError = true; return; }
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
        if (ioError && ioErrorOut) *ioErrorOut = true;
        return (stop || ioError || !unchanged()) ? -1 : bestPos;
    }

    if (forward) {
        QByteArray carry;
        qint64 hit=-1, at=start;
        const bool ok = stream(start,size-start,[&](const char* data,int n) {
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
        if (!ok && hit < 0 && !stop && ioErrorOut) *ioErrorOut = true;
        return stop || !unchanged()?-1:hit;
    }
    while (!stop && start>0) {
        const auto lo = std::max<qint64>(0, start - FileIO::kStreamChunkSize - overlap);
        const auto hi = start;
        const auto bytes = read(lo, hi - lo);
        if (bytes.size() != hi - lo) {
            if (ioErrorOut) *ioErrorOut = true;
            return -1;
        }
        const auto hit = bytes.lastIndexOf(needle);
        if (hit >= 0) return lo + hit;
        if (!lo) break;
        start -= FileIO::kStreamChunkSize;
    }
    return -1;
}

} // namespace litetext
