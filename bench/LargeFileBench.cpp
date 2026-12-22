#include "core/io/LargeFileOps.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"
#include "core/platform/ProcessMetrics.h"
#include "core/storage/AppPaths.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTextStream>
#include <algorithm>
#include <atomic>
#include <thread>

using namespace litetext;

namespace {

bool generateLargeTestFile(const QString& path, qint64 targetBytes, qint64& outLines) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    QByteArray chunk;
    chunk.reserve(1024 * 1024 + 256);
    qint64 written = 0;
    outLines = 0;
    qint64 seq = 0;
    // 在文件头、中段、尾部各放唯一标记用于搜索基准测试
    const qint64 midTarget = targetBytes / 2;
    bool wroteMid = false;
    while (written < targetBytes) {
        chunk.clear();
        if (written == 0) {
            chunk += "0000000000 HEAD_MARKER_ALPHA level=INFO payload=benchmark_line\n";
            ++outLines;
        }
        while (chunk.size() < 1024 * 1024 && written + chunk.size() < targetBytes - 128) {
            const qint64 key = (seq * 7919LL + 13LL) % 50000LL;
            chunk += QByteArray::number(key).rightJustified(10, '0');
            chunk += (seq % 10 == 0)
                         ? " level=ERR  msg=trace_payload_0123456789abcdef_0123456789abcdef\n"
                         : " level=INFO msg=normal_record_0123456789abcdef_0123456789abcdef\n";
            ++seq;
            ++outLines;
            if (!wroteMid && written + chunk.size() >= midTarget) {
                wroteMid = true;
                chunk += "0000000001 MID_MARKER_BETA level=WARN payload=midpoint_benchmark\n";
                ++outLines;
            }
        }
        if (written + chunk.size() >= targetBytes - 128) {
            chunk += "0000000002 TAIL_MARKER_OMEGA level=ERR payload=tail_benchmark_end\n";
            ++outLines;
            if (f.write(chunk) != chunk.size()) return false;
            written += chunk.size();
            break;
        }
        if (f.write(chunk) != chunk.size()) return false;
        written += chunk.size();
    }
    f.close();
    return true;
}

double gbPerSec(qint64 bytes, qint64 nsecs) {
    if (nsecs <= 0) return 0.0;
    return (double(bytes) / (1024.0 * 1024.0 * 1024.0)) / (double(nsecs) / 1e9);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);

    bool quick = app.arguments().contains(QStringLiteral("--quick"));
    qint64 targetBytes = quick ? (128LL * 1024 * 1024) : (512LL * 1024 * 1024);
    for (int i = 1; i + 1 < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == QStringLiteral("--size-mb")) {
            targetBytes = std::max<qint64>(32, QString::fromLocal8Bit(argv[i + 1]).toLongLong()) * 1024 * 1024;
        } else if (QString::fromLocal8Bit(argv[i]) == QStringLiteral("--size-gb")) {
            targetBytes = std::max<qint64>(1, QString::fromLocal8Bit(argv[i + 1]).toLongLong()) * 1024 * 1024 * 1024;
        }
    }

    QTemporaryDir dir;
    if (!dir.isValid()) {
        out << "ERROR: cannot create temp dir\n";
        return 1;
    }
    AppPaths::setPortableBaseDir(dir.path());

    // 每条词条独占一行，直接生成到磁盘，避免把测试输入副本算入引擎峰值。
    if (app.arguments().contains(QStringLiteral("--frequency"))) {
        constexpr int oneMiB = 1024 * 1024;
        QFile sample(dir.filePath(QStringLiteral("frequency.txt")));
        if (!sample.open(QIODevice::WriteOnly)) return 16;
        const auto suffix = QByteArray(oneMiB - 17, 'Z') + '\n';
        const auto rows = targetBytes / oneMiB;
        for (qint64 i = 0; i < rows; ++i) {
            if (sample.write(QByteArray::number(i).rightJustified(16, '0') + suffix) != oneMiB) return 17;
        }
        sample.close();
        data::Query query;
        query.mode = data::Mode::Frequency;
        query.pattern = QStringLiteral("^.+$");
        std::atomic<bool> stop{false};
        QElapsedTimer timer;
        timer.start();
        const auto r = LargeFileOps::queryPaged(PagedFile::open(sample.fileName()), query, stop,
                                                5000, FileLimits::regularBytes);
        const auto peak = ProcessMetrics::captureCurrentProcess().peakWorkingSetBytes;
        out << "frequency_rows=" << r.count << " elapsed_ms=" << timer.elapsed()
            << " extracted_bytes=" << r.extracted.size() << " truncated=" << r.truncated
            << " peak_MiB=" << double(peak) / oneMiB << " error=" << r.error << Qt::endl;
        const auto kept = std::min<qint64>(rows, FileLimits::regularBytes / (oneMiB + 2));
        if (!r.error.isEmpty() || r.count != rows || r.truncated != (kept != rows) ||
            r.extracted.size() != kept * (oneMiB + 2)) return 18;
        for (qint64 i = 0; i < kept; ++i) {
            const auto expected = "1\t" + QByteArray::number(i).rightJustified(16, '0') + suffix;
            if (QByteArrayView(r.extracted).sliced(i * (oneMiB + 2), oneMiB + 2) != expected) return 19;
        }
        return peak <= 512LL * oneMiB ? 0 : 20;
    }

    const QString dataPath = dir.filePath(QStringLiteral("large_bench.log"));
    QElapsedTimer clock;
    clock.start();
    qint64 expectedLines = 0;
    if (!generateLargeTestFile(dataPath, targetBytes, expectedLines)) {
        out << "ERROR: cannot generate test file\n";
        return 2;
    }
    const qint64 genMs = clock.elapsed();
    const qint64 actualBytes = QFileInfo(dataPath).size();
    out << "file_MB=" << QString::number(double(actualBytes) / (1024.0 * 1024.0), 'f', 1)
        << " lines=" << expectedLines << " gen_ms=" << genMs << Qt::endl;

    // 1. 首屏打开（paged open + 第一页读取）
    clock.restart();
    FileLimits limits;
    limits.forcePaged = true;
    const auto pre = TextCodec::inspect(dataPath, limits, nullptr);
    const qint64 openMs = clock.elapsed();
    if (pre.error != OpenError::None || !pre.paged || pre.initialUtf8.isEmpty()) {
        out << "ERROR: paged open failed: " << pre.errorMessage << Qt::endl;
        return 3;
    }
    out << "first_screen_open_ms=" << openMs << " first_page_bytes=" << pre.initialUtf8.size() << Qt::endl;

    const auto pf = PagedFile::open(dataPath);
    if (!pf.valid()) return 4;

    // 2. 并行 SIMD 建索引 + .ltidx 持久化重开
    std::atomic<bool> stop{false};
    clock.restart();
    const auto idx = pf.index(stop);
    const qint64 indexNs = clock.nsecsElapsed();
    if (!idx.complete || idx.lines != expectedLines + 1) {
        // 末尾有 '\n'，行数 = expectedLines + 1
        out << "ERROR: index mismatch got=" << idx.lines << " expected=" << (expectedLines + 1) << Qt::endl;
        return 5;
    }
    if (!pf.saveIndexCache(idx)) return 6;
    clock.restart();
    PagedFile::Index cached;
    if (!pf.loadIndexCache(cached) || cached.lines != idx.lines) return 7;
    const qint64 cacheReopenMs = clock.elapsed();
    out << "parallel_index_ms=" << (indexNs / 1000000)
        << " index_GBps=" << QString::number(gbPerSec(actualBytes, indexNs), 'f', 2)
        << " cache_reopen_ms=" << cacheReopenMs << Qt::endl;

    // 3. 并行查找（头/中/尾/全文件 miss 吞吐/并行计数/取消延迟）
    clock.restart();
    const auto mHead = pf.search("HEAD_MARKER_ALPHA", 0, true, true, false, stop);
    const qint64 headMs = clock.elapsed();
    clock.restart();
    const auto mMid = pf.search("MID_MARKER_BETA", 0, true, true, false, stop);
    const qint64 midMs = clock.elapsed();
    clock.restart();
    const auto mTail = pf.search("TAIL_MARKER_OMEGA", 0, true, true, false, stop);
    const qint64 tailNs = clock.nsecsElapsed();
    clock.restart();
    const auto mMiss = pf.search("NON_EXISTENT_NEEDLE_ZZZ", 0, true, true, false, stop);
    const qint64 missNs = clock.nsecsElapsed();
    if (mHead.start < 0 || mMid.start < 0 || mTail.start < 0 || mMiss.start >= 0) return 8;

    clock.restart();
    const auto mCount = pf.search("level=ERR", 0, true, true, true, stop);
    const qint64 countNs = clock.nsecsElapsed();
    if (mCount.count <= 0) return 9;

    // 取消延迟测试：后台线程搜索 miss，主线程 15ms 后触发 stop
    std::atomic<bool> cancelStop{false};
    std::atomic<qint64> cancelAtMs{-1};
    clock.restart();
    std::thread stopper([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        cancelAtMs.store(clock.elapsed(), std::memory_order_relaxed);
        cancelStop = true;
    });
    pf.search("NON_EXISTENT_NEEDLE_ZZZ", 0, true, true, true, cancelStop);
    const qint64 cancelledTotalMs = clock.elapsed();
    stopper.join();
    const qint64 fired = cancelAtMs.load(std::memory_order_relaxed);
    const qint64 cancelLatencyMs = fired >= 0 ? std::max<qint64>(0, cancelledTotalMs - fired) : cancelledTotalMs;
    out << "search_head_ms=" << headMs
        << " mid_ms=" << midMs
        << " tail_ms=" << (tailNs / 1000000)
        << " miss_GBps=" << QString::number(gbPerSec(actualBytes, missNs), 'f', 2)
        << " count_hits=" << mCount.count
        << " count_GBps=" << QString::number(gbPerSec(actualBytes, countNs), 'f', 2)
        << " cancel_latency_ms=" << cancelLatencyMs << Qt::endl;

    // 4. 大文件外部排序与外部保序去重（对前 16/64 MB 子集强制多路外排与两趟分桶，校验精确行数与顺序）
    const qint64 extSize = std::min<qint64>(actualBytes, quick ? (16LL * 1024 * 1024) : (64LL * 1024 * 1024));
    const QString extSrcPath = dir.filePath(QStringLiteral("ext_sub.log"));
    qint64 extLines = 0;
    {
        QFile outSub(extSrcPath);
        if (!outSub.open(QIODevice::WriteOnly)) return 10;
        const auto slice = PagedFile::readSlice(dataPath, 0, extSize);
        if (!slice.error.isEmpty()) return 11;
        const auto lastNl = slice.bytes.lastIndexOf('\n');
        if (lastNl <= 0 || outSub.write(slice.bytes.constData(), lastNl + 1) != lastNl + 1) return 12;
        extLines = slice.bytes.left(lastNl + 1).count('\n');
    }
    const auto extPf = PagedFile::open(extSrcPath);

    const QString sortedPath = dir.filePath(QStringLiteral("sorted.log"));
    ExternalSortOptions sOpts;
    sOpts.runBudgetBytes = 4 * 1024 * 1024; // 强制触发多路外排
    clock.restart();
    const auto sortRes = LargeFileOps::sortExternal(extPf, sortedPath, sOpts, stop);
    const qint64 sortMs = clock.elapsed();
    if (!sortRes.ok || sortRes.outputLines != extLines) {
        out << "ERROR: external sort failed or line mismatch got=" << sortRes.outputLines
            << " expected=" << extLines << " err=" << sortRes.error << Qt::endl;
        return 13;
    }
    // 校验排序后首行与末行键序
    {
        QFile sf(sortedPath);
        if (!sf.open(QIODevice::ReadOnly)) return 13;
        const QByteArray firstLine = sf.readLine();
        if (!firstLine.startsWith("0000000000 ")) {
            out << "ERROR: sorted first line invalid: " << firstLine << Qt::endl;
            return 13;
        }
        if (sf.size() > 256) sf.seek(sf.size() - 256);
        const auto tailLines = sf.readAll().split('\n');
        QByteArray lastNonEmpty;
        for (auto it = tailLines.crbegin(); it != tailLines.crend(); ++it) {
            if (!it->isEmpty()) { lastNonEmpty = *it; break; }
        }
        if (!lastNonEmpty.startsWith("0000049999 ")) {
            out << "ERROR: sorted last line invalid: " << lastNonEmpty << Qt::endl;
            return 13;
        }
    }

    const QString dedupedPath = dir.filePath(QStringLiteral("deduped.log"));
    ExternalDedupeOptions dOpts;
    dOpts.memoryBudgetBytes = 4 * 1024 * 1024; // 强制触发两趟外部保序去重
    clock.restart();
    const auto dedupeRes = LargeFileOps::dedupeExternal(extPf, dedupedPath, dOpts, stop);
    const qint64 dedupeMs = clock.elapsed();
    if (!dedupeRes.ok || dedupeRes.outputLines != 50001) {
        out << "ERROR: external dedupe failed or unique mismatch got=" << dedupeRes.outputLines
            << " expected=50001 err=" << dedupeRes.error << Qt::endl;
        return 14;
    }

    const auto mem = ProcessMetrics::captureCurrentProcess();
    const double peakMB = double(mem.peakWorkingSetBytes) / (1024.0 * 1024.0);
    out << "ext_MB=" << QString::number(double(extPf.size) / (1024.0 * 1024.0), 'f', 1)
        << " sort_ms=" << sortMs << " sort_lines=" << sortRes.outputLines
        << " sort_tmp_MB=" << QString::number(double(sortRes.tempPeakBytes) / (1024.0 * 1024.0), 'f', 1)
        << " dedupe_ms=" << dedupeMs << " dedupe_lines=" << dedupeRes.outputLines
        << " dedupe_tmp_MB=" << QString::number(double(dedupeRes.tempPeakBytes) / (1024.0 * 1024.0), 'f', 1)
        << " peak_working_set_MB=" << QString::number(peakMB, 'f', 1) << Qt::endl;

    if (peakMB > 512.0) {
        out << "ERROR: peak working set exceeded 512 MB budget: " << peakMB << Qt::endl;
        return 15;
    }
    return 0;
}
