#include "Benchmarks.h"
#include "BenchSupport.h"
#include "ui/MainWindow.h"
#include "app/DocumentManager.h"
#include "core/platform/ProcessMetrics.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTimer>
#include <QtTest/QTest>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace litetext::bench {

void measureFileOpen(const QString& path10, const QString& path100, const RecordGate& recordGate) {
    std::vector<double> open10Ms;
    std::vector<double> open100Ms;
    int64_t sampledPeakWs100 = 0;
    bool allLoadsOk = true;

    for (int run = 0; run < 3; ++run) {
        MainWindow win(false);
        QElapsedTimer t;
        t.start();
        auto* loaded = openThroughWindow(win, path10);
        open10Ms.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        if (!loaded || loaded->document()->byteLength() != QFileInfo(loaded->document()->filePath()).size()) allLoadsOk = false;
    }
    for (int run = 0; run < 3; ++run) {
        MainWindow win(false);
        std::atomic<bool> sampling{true};
        std::atomic<int64_t> runPeakWs{0};
        std::thread sampler([&sampling, &runPeakWs]() {
            while (sampling.load(std::memory_order_relaxed)) {
                const int64_t ws = ProcessMetrics::captureCurrentProcess().workingSetBytes;
                int64_t prev = runPeakWs.load(std::memory_order_relaxed);
                while (ws > prev && !runPeakWs.compare_exchange_weak(prev, ws, std::memory_order_relaxed)) {}
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        QElapsedTimer t;
        t.start();
        auto* loaded = openThroughWindow(win, path100);
        open100Ms.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);

        const int64_t postWs = ProcessMetrics::captureCurrentProcess().workingSetBytes;
        sampling.store(false, std::memory_order_relaxed);
        sampler.join();

        sampledPeakWs100 = std::max({sampledPeakWs100, runPeakWs.load(), postWs});
        if (!loaded || loaded->document()->byteLength() != QFileInfo(loaded->document()->filePath()).size()) allLoadsOk = false;
    }

    const double med10 = medianOf(open10Ms);
    const double med100 = medianOf(open100Ms);
    const double peakWsMb = static_cast<double>(sampledPeakWs100) / 1e6;

    std::printf("[P03] Open 10 MB (median): %.1f ms (<= 200 ms) | Open 100 MB (median): %.1f ms (<= 1500 ms) | True In-Load Peak WS: %.1f MB (<= 250 MB)\n",
                med10, med100, peakWsMb);
    recordGate(QStringLiteral("P03.Open10MB"), allLoadsOk && med10 <= 200.0,
               QString::asprintf("%.1f ms <= 200 ms", med10));
    recordGate(QStringLiteral("P03.Open100MB"), allLoadsOk && med100 <= 1500.0,
               QString::asprintf("%.1f ms <= 1500 ms", med100));
    recordGate(QStringLiteral("P03.PeakWS100MB"), peakWsMb <= 250.0,
               QString::asprintf("%.1f MB <= 250 MB", peakWsMb));
}

bool measureSearchReplace(const QTemporaryDir& tempDir, const RecordGate& recordGate) {
    const QByteArray marker("LITETEXT_BENCH_TAG");
    const QByteArray repl("LITETEXT_BENCH_NEW");

    const QString sHead = QDir(tempDir.path()).filePath(QStringLiteral("search_head_100mb.txt"));
    const QString sMid = QDir(tempDir.path()).filePath(QStringLiteral("search_mid_100mb.txt"));
    const QString sTail = QDir(tempDir.path()).filePath(QStringLiteral("search_tail_100mb.txt"));
    const QString sNone = QDir(tempDir.path()).filePath(QStringLiteral("search_none_100mb.txt"));
    const QString sRepl = QDir(tempDir.path()).filePath(QStringLiteral("replace_100mb.txt"));

    generateSearchSample(sHead, 100'000'000, 1'000'000, marker);
    generateSearchSample(sMid, 100'000'000, 50'000'000, marker);
    generateSearchSample(sTail, 100'000'000, 99'000'000, marker);
    generateSearchSample(sNone, 100'000'000, -1, marker);
    generateReplaceSample(sRepl, 100'000'000, 10'000, marker);

    SearchOptions caseOpts;
    caseOpts.matchCase = true;

    bool allFindMatched = true;
    auto benchFind = [&](const QString& path, bool expectHit) -> double {
        ScintillaEditorView ed;
        ed.loadFromFile(path);
        QElapsedTimer t;
        t.start();
        const FindResult fr = ed.searchableDocument()->findNext(QString::fromLatin1(marker), true, caseOpts);
        const double ms = static_cast<double>(t.nsecsElapsed()) / 1e6;
        if (fr.found != expectHit) {
            allFindMatched = false;
            std::printf("  [P05] FIND MISMATCH on %s!\n", qPrintable(path));
        }
        return ms;
    };

    const double headMs = benchFind(sHead, true);
    const double midMs = benchFind(sMid, true);
    const double tailMs = benchFind(sTail, true);
    const double noneMs = benchFind(sNone, false);

    MainWindow replacementWindow(false);
    auto* edRepl = openThroughWindow(replacementWindow, sRepl);
    if (!edRepl) return false;
    auto* replaceBar = replacementWindow.findReplaceBar();
    replaceBar->openReplace();
    replaceBar->setMatchCase(true);
    replaceBar->setQueryText(QString::fromLatin1(marker));
    replaceBar->setReplaceText(QString::fromLatin1(repl));
    const int64_t origLen = edRepl->document()->byteLength();
    const QByteArray shaBefore = computeDocumentSha256(edRepl->document());

    QElapsedTimer tRepl;
    tRepl.start();
    replaceBar->replaceAllAction();
    if (!waitUntil([=]() { return !replaceBar->isReplacing(); }, 10000)) return false;
    const int64_t replaced = replaceBar->lastReplacementCount();
    const double replMs = static_cast<double>(tRepl.nsecsElapsed()) / 1e6;

    QElapsedTimer tUndo;
    tUndo.start();
    replaceBar->hide();
    edRepl->document()->undo();
    const double undoMs = static_cast<double>(tUndo.nsecsElapsed()) / 1e6;

    const QByteArray shaAfter = computeDocumentSha256(edRepl->document());
    const bool fullShaRestored = (edRepl->document()->byteLength() == origLen && shaAfter == shaBefore);

    std::printf("[P05] 100 MB Search: head=%.1f ms (<=150ms), mid=%.1f ms, tail=%.1f ms, none=%.1f ms (exact=%s)\n",
                headMs, midMs, tailMs, noneMs, allFindMatched ? "YES" : "NO");
    std::printf("      100 MB ReplaceAll (hits=%lld/10000): %.1f ms (<=1500ms) | Single Undo: %.1f ms (<=500ms) | Full 100MB SHA-256=%s\n",
                static_cast<long long>(replaced), replMs, undoMs, fullShaRestored ? "PASS" : "FAIL");

    recordGate(QStringLiteral("P05.Search100MB"), allFindMatched && headMs <= 150.0,
               QString::asprintf("head=%.1f ms <= 150 ms, allMatched=%s", headMs, allFindMatched ? "YES" : "NO"));
    recordGate(QStringLiteral("P05.ReplaceAll100MB"), replaced == 10000 && replMs <= 1500.0,
               QString::asprintf("hits=%lld/10000, %.1f ms <= 1500 ms",
                                 static_cast<long long>(replaced), replMs));
    recordGate(QStringLiteral("P05.SingleUndoSha256"), fullShaRestored && undoMs <= 500.0,
               QString::asprintf("%.1f ms <= 500 ms, SHA-256=%s", undoMs, fullShaRestored ? "MATCH" : "MISMATCH"));
    return true;
}

bool measureMatchCount(const QTemporaryDir& tempDir, const RecordGate& recordGate) {
    const QString path21 = QDir(tempDir.path()).filePath(QStringLiteral("high_hits_21mb.txt"));
    generateHighHitSample(path21, 1'000'000);

    MainWindow win(false);
    win.show();
    IEditorView* ed = win.openFile(path21, false);
    QTest::qWait(30);

    auto* bar = win.findReplaceBar();
    bar->openReplace();
    bar->setMatchCase(true);
    bar->setQueryText(QStringLiteral("KWD"));

    bar->countMatchesAction();
    const bool countReady = waitUntil([bar]() {
        return !bar->isCountingInBackground() && bar->cachedMatchCount() == 1'000'000;
    }, 5000);

    const uint64_t scansBefore = bar->matchScanDispatchCount();
    std::vector<double> replaceEditMs;
    for (const QString& replText : {QStringLiteral("R1"), QStringLiteral("R12"), QStringLiteral("R123")}) {
        QElapsedTimer t;
        t.start();
        bar->setReplaceText(replText);
        QCoreApplication::processEvents();
        replaceEditMs.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
    }
    const uint64_t scansAfter = bar->matchScanDispatchCount();
    const double maxReplaceEdit = percentileOf(replaceEditMs, 1.00);
    const bool zeroRescans = (scansAfter == scansBefore);

    std::printf("[P08] 21 MB (1,000,000 hits) FindReplaceBar: AsyncCount=%lld (ready=%s) | 3x ReplaceEdit Max=%.2f ms (<= 5 ms) | Rescans=%llu (==0)\n",
                static_cast<long long>(bar->cachedMatchCount()),
                countReady ? "YES" : "NO",
                maxReplaceEdit,
                static_cast<unsigned long long>(scansAfter - scansBefore));

    recordGate(QStringLiteral("P08.AsyncCount1M"), ed != nullptr && countReady,
               QStringLiteral("hits=%1/1000000").arg(bar->cachedMatchCount()));
    recordGate(QStringLiteral("P08.ReplaceEditNoRescan"), zeroRescans && maxReplaceEdit <= 5.0,
               QString::asprintf("rescans=%llu, Max=%.2f ms <= 5 ms",
                                 static_cast<unsigned long long>(scansAfter - scansBefore), maxReplaceEdit));

    if (!ed) return false;
    const auto original = computeDocumentSha256(ed->document());
    QElapsedTimer timer;
    timer.start();
    bar->replaceAllAction();
    const auto dispatchMs = timer.nsecsElapsed() / 1e6;
    const bool started = bar->isReplacing();
    const bool done = waitUntil([&]() { return !bar->isReplacing(); }, 10000);
    const auto elapsedMs = timer.nsecsElapsed() / 1e6;
    const auto count = bar->lastReplacementCount();
    const bool changed = ed->document()->byteLength() == 22'000'000;
    bar->hide();
    ed->document()->undo();
    const bool restored = computeDocumentSha256(ed->document()) == original;
    recordGate(QStringLiteral("P08.BulkReplaceUndo"), started && done && count == 1'000'000 &&
               changed && restored && dispatchMs <= 16.0,
               QString::asprintf("dispatch=%.2f ms total=%.1f ms hits=%lld undo=%s",
                   dispatchMs, elapsedMs, static_cast<long long>(count), restored ? "OK" : "FAIL"));
    return true;
}

void measureSave(const QTemporaryDir& tempDir, const QString& path100, const RecordGate& recordGate) {
    MainWindow win(false);
    auto* view = openThroughWindow(win, path100);
    const auto expected = view ? computeDocumentSha256(view->document()) : QByteArray{};
    const auto target = QDir(tempDir.path()).filePath(QStringLiteral("saved_100mb.txt"));
    bool finished = false;
    bool saved = false;
    QEventLoop saveLoop;
    QObject::connect(win.documentManager(), &DocumentManager::saveFinished, &win, [&](uint64_t, bool ok) {
        saved = ok;
        finished = true;
        saveLoop.quit();
    });
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 previous = 0;
    qint64 maxGap = 0;
    int heartbeats = 0;
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer);
    QObject::connect(&heartbeat, &QTimer::timeout, &win, [&]() {
        const auto now = elapsed.nsecsElapsed();
        maxGap = std::max(maxGap, now - previous);
        previous = now;
        ++heartbeats;
    });
    heartbeat.start(1);
    const bool accepted = view && win.saveDocumentAs(view, target, false);
    const double dispatchMs = elapsed.nsecsElapsed() / 1e6;
    // 使用正常事件循环，不将 waitUntil 的轮询休眠当作界面停顿。
    QTimer::singleShot(10000, &saveLoop, &QEventLoop::quit);
    if (accepted && !finished) saveLoop.exec();
    const bool done = accepted && finished;
    const double totalMs = elapsed.nsecsElapsed() / 1e6;
    maxGap = std::max(maxGap, elapsed.nsecsElapsed() - previous);
    heartbeat.stop();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QFile file(target);
    const bool exact = done && saved && file.open(QIODevice::ReadOnly) && hash.addData(&file) && hash.result() == expected;
    const double maxGapMs = maxGap / 1e6;
    std::printf("[P09] Save 100 MB: dispatch=%.2f ms, total=%.1f ms | EventLoop MaxGap=%.2f ms | SHA-256=%s\n",
                dispatchMs, totalMs, maxGapMs, exact ? "MATCH" : "FAIL");
    recordGate(QStringLiteral("P09.SaveResponsive"), done && saved && heartbeats > 0 && dispatchMs <= 16.0 && maxGapMs <= 16.0,
               QString::asprintf("dispatch=%.2f ms, eventLoopMaxGap=%.2f ms <= 16 ms", dispatchMs, maxGapMs));
    recordGate(QStringLiteral("P09.SaveExact"), exact && !view->document()->isModified(), QStringLiteral("100 MB SHA-256 and save point"));
}

} // namespace litetext::bench
