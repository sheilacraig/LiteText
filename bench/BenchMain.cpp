#include "tests/MockAiServer.h"
#include "ScrollBench.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/platform/ProcessMetrics.h"
#include "ui/MainWindow.h"
#include "ui/ai/AiSidebar.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QProcess>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest/QTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using namespace litetext;

namespace {

struct GateCheck {
    QString name;
    QString detail;
    bool passed = false;
};

double medianOf(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const size_t n = vals.size();
    return (n % 2 == 1) ? vals[n / 2] : (vals[n / 2 - 1] + vals[n / 2]) * 0.5;
}

double percentileOf(std::vector<double> vals, double p) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const size_t idx = std::min(vals.size() - 1, static_cast<size_t>((vals.size() - 1) * p));
    return vals[idx];
}

template <typename Pred>
bool waitUntil(Pred&& pred, int timeoutMs) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        if (pred()) return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return pred();
}

// 走与文件菜单、拖放相同的异步路径，计时覆盖实际挂接和可编辑状态。
IEditorView* openThroughWindow(MainWindow& window, const QString& path) {
    window.requestOpenFile(path, false);
    if (!waitUntil([&]() { return !window.isOpeningFile(); }, 10000)) {
        window.cancelFileOpen();
        return nullptr;
    }
    auto* view = window.currentView();
    return view && view->document()->filePath() == path && !view->document()->isReadOnly() ? view : nullptr;
}

QByteArray computeDocumentSha256(const IDocument* doc) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!doc) return {};
    doc->streamAllBytes([&hash](const char* data, int len) -> bool {
        hash.addData(QByteArrayView(data, len));
        return true;
    });
    return hash.result();
}

bool generateChineseDictFile(const QString& path, int64_t targetBytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    const QByteArray baseLine = QStringLiteral("词条释义：今日天气晴朗，微风和煦，适合校对字词典与语料清洗。\r\n").toUtf8();
    QByteArray block;
    block.reserve(1024 * 1024);
    while (block.size() + baseLine.size() <= 1024 * 1024) {
        block.append(baseLine);
    }

    int64_t written = 0;
    while (written + block.size() <= targetBytes) {
        if (f.write(block) != block.size()) return false;
        written += block.size();
    }
    while (written + baseLine.size() <= targetBytes) {
        if (f.write(baseLine) != baseLine.size()) return false;
        written += baseLine.size();
    }
    const int64_t rem = targetBytes - written;
    if (rem > 0) {
        QByteArray tail(static_cast<int>(rem), 'a');
        if (rem >= 2) {
            tail[static_cast<int>(rem) - 2] = '\r';
            tail[static_cast<int>(rem) - 1] = '\n';
        }
        f.write(tail);
    }
    return f.flush();
}

bool generateSearchSample(const QString& path, int64_t totalBytes, int64_t markerOffset, const QByteArray& marker) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    const QByteArray line(98, 'x');
    const QByteArray fullLine = line + "\r\n";
    QByteArray chunk;
    chunk.reserve(1000 * 1000);
    for (int i = 0; i < 10000; ++i) chunk.append(fullLine);

    int64_t written = 0;
    while (written < totalBytes) {
        const int64_t toWrite = std::min<int64_t>(chunk.size(), totalBytes - written);
        if (markerOffset >= written && markerOffset + marker.size() <= written + toWrite) {
            QByteArray mod = chunk.left(static_cast<int>(toWrite));
            const int rel = static_cast<int>(markerOffset - written);
            for (int k = 0; k < marker.size(); ++k) mod[rel + k] = marker[k];
            f.write(mod);
        } else {
            f.write(chunk.constData(), toWrite);
        }
        written += toWrite;
    }
    return f.flush();
}

bool generateReplaceSample(const QString& path, int64_t totalBytes, int markerCount, const QByteArray& marker) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    const int64_t stride = totalBytes / markerCount;
    QByteArray block(static_cast<int>(stride), 'a');
    for (int pos = 98; pos + 1 < block.size(); pos += 100) {
        block[pos] = '\r';
        block[pos + 1] = '\n';
    }
    for (int k = 0; k < marker.size() && k < 90; ++k) {
        block[k] = marker[k];
    }
    for (int i = 0; i < markerCount; ++i) {
        if (f.write(block) != block.size()) return false;
    }
    return f.flush();
}

// 21 MB file with exactly 1,000,000 occurrences of "KWD" (21 bytes per line)
bool generateHighHitSample(const QString& path, int lineCount) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray line("0123456789_KWD_1234\r\n"); // 21 bytes
    QByteArray batch;
    batch.reserve(line.size() * 10000);
    for (int i = 0; i < 10000; ++i) batch.append(line);

    int remaining = lineCount;
    while (remaining >= 10000) {
        if (f.write(batch) != batch.size()) return false;
        remaining -= 10000;
    }
    while (remaining-- > 0) {
        if (f.write(line) != line.size()) return false;
    }
    return f.flush();
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--scroll-file"))) return runScrollBenchmark(app.arguments());

    // Defaults conform strictly to Phase 1 Acceptance Spec (60s idle, 20 cycles x 10s wait).
    // Use --quick for rapid developer smoke runs.
    int idleSeconds = 60;
    int leakCycles = 20;
    int cycleWaitMs = 10000;
    bool quickMode = false;
    bool coldStartupCertified = false;

    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("--quick")) {
            quickMode = true;
            idleSeconds = 5;
            leakCycles = 4;
            cycleWaitMs = 500;
        } else if (arg == QStringLiteral("--acceptance")) {
            quickMode = false;
            idleSeconds = 60;
            leakCycles = 20;
            cycleWaitMs = 10000;
        } else if (arg == QStringLiteral("--cold-startup")) {
            coldStartupCertified = true;
        } else if (arg == QStringLiteral("--idle-seconds") && i + 1 < argc) {
            idleSeconds = QString::fromLocal8Bit(argv[++i]).toInt();
        } else if (arg == QStringLiteral("--cycles") && i + 1 < argc) {
            leakCycles = QString::fromLocal8Bit(argv[++i]).toInt();
        } else if (arg == QStringLiteral("--cycle-wait-ms") && i + 1 < argc) {
            cycleWaitMs = QString::fromLocal8Bit(argv[++i]).toInt();
        }
    }

    std::vector<GateCheck> gates;
    auto recordGate = [&gates](const QString& name, bool ok, const QString& detail) {
        gates.push_back(GateCheck{name, detail, ok});
    };

    std::printf("=== LiteText Phase 1 Performance Benchmark & Release Gate (P01-P09) ===\n");
    std::printf("Mode: %s | Idle=%ds | LeakCycles=%d x %dms | ColdCertified=%s\n",
                quickMode ? "QUICK" : "FULL ACCEPTANCE",
                idleSeconds,
                leakCycles,
                cycleWaitMs,
                coldStartupCertified ? "YES" : "FIRST-RUN");
    std::printf("OS: %s | Arch: %s | Logical Cores: %d\n\n",
                qPrintable(QSysInfo::prettyProductName()),
                qPrintable(QSysInfo::currentCpuArchitecture()),
                QThread::idealThreadCount());

    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString appExe = QDir(exeDir).filePath(QStringLiteral("LiteText.exe"));

    // ------------------------------------------------------------------------
    // P01: First-run (cold-candidate) + 3-run Warm startup & blank idle WS
    // ------------------------------------------------------------------------
    if (QFileInfo::exists(appExe)) {
        double firstLaunchMs = -1.0;
        std::vector<double> warmStartups;
        int64_t maxWs = 0;
        int completedRuns = 0;

        for (int run = 0; run < 4; ++run) {
            QProcess proc;
            proc.start(appExe, {QStringLiteral("--bench-startup")});
            if (proc.waitForFinished(15000) && proc.exitCode() == 0) {
                const QByteArray out = proc.readAllStandardOutput().trimmed();
                const QJsonObject obj = QJsonDocument::fromJson(out).object();
                if (obj.contains(QStringLiteral("startupMs"))) {
                    const double ms = obj.value(QStringLiteral("startupMs")).toDouble();
                    const int64_t ws = obj.value(QStringLiteral("workingSetBytes")).toInteger();
                    if (run == 0) {
                        firstLaunchMs = ms;
                    } else {
                        warmStartups.push_back(ms);
                    }
                    maxWs = std::max(maxWs, ws);
                    ++completedRuns;
                }
            }
        }

        const double warmMed = medianOf(warmStartups);
        const double maxWsMb = static_cast<double>(maxWs) / 1e6;
        const bool firstOk = (completedRuns == 4 && firstLaunchMs > 0.0 && firstLaunchMs <= 600.0);
        const bool warmOk = (warmStartups.size() == 3 && warmMed > 0.0 && warmMed <= 250.0);
        const bool wsOk = (maxWs > 0 && maxWsMb <= 80.0);

        std::printf("[P01] %s startup: %.1f ms (<= 600 ms) | Warm (3-run median): %.1f ms (<= 250 ms) | Blank WS (max): %.1f MB (<= 80 MB)\n",
                    coldStartupCertified ? "Cold" : "First-run",
                    firstLaunchMs, warmMed, maxWsMb);
        recordGate(QStringLiteral("P01.FirstStartup"), firstOk, QString::asprintf("%.1f ms <= 600 ms", firstLaunchMs));
        recordGate(QStringLiteral("P01.WarmStartup"), warmOk, QString::asprintf("%.1f ms <= 250 ms", warmMed));
        recordGate(QStringLiteral("P01.BlankWS"), wsOk, QString::asprintf("%.1f MB <= 80 MB", maxWsMb));
    } else {
        std::printf("[P01] FAIL (LiteText.exe not found beside benchmark at %s)\n", qPrintable(appExe));
        recordGate(QStringLiteral("P01.Executable"), false, QStringLiteral("LiteText.exe missing"));
    }

    // ------------------------------------------------------------------------
    // P02: AI streaming isolation & cancel latency (strictly verifying active SSE stream!)
    // ------------------------------------------------------------------------
    {
        MockAiServer server;
        const bool srvOk = server.start();
        QStringList chunks;
        for (int i = 0; i < 80; ++i) chunks << QStringLiteral("流式测试片段");
        server.setReplyChunks(chunks);
        server.setChunkDelayMs(10);

        MainWindow win(false);
        win.show();
        QTest::qWait(50);

        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("bench-mock");
        win.setAiSettings(s);

        ScintillaEditorView* ed = win.currentScintillaView();
        ed->setInitialContent(QStringLiteral("基准测试正文").toUtf8(), true);
        ed->setByteSelection(0, ed->document()->byteLength());
        win.invokeSelectionTemplate(win.aiTemplates().first(), false);

        auto* sb = win.ensureAiSidebar();
        // MUST verify AI has actually entered active streaming before typing loop begins
        const bool streamStarted = waitUntil([sb]() {
            const auto p = sb->currentProposal();
            return p.has_value() && !p->suggestedText.isEmpty() && !p->complete && !p->failed;
        }, 3000);

        const int lenBeforeTyping = (sb->currentProposal().has_value())
                                        ? static_cast<int>(sb->currentProposal()->suggestedText.size())
                                        : 0;

        std::vector<double> keyLatencies;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer t;
            t.start();
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
            QApplication::sendEvent(ed, &ev);
            ed->viewport()->repaint();
            keyLatencies.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
            QTest::qWait(6); // Let SSE deltas actually stream concurrently between keystrokes
        }

        const int lenAfterTyping = (sb->currentProposal().has_value())
                                       ? static_cast<int>(sb->currentProposal()->suggestedText.size())
                                       : 0;
        const bool deltasArrivedDuringTyping = (lenAfterTyping > lenBeforeTyping);
        const bool stillStreamingAtStop = (sb->currentProposal().has_value() && !sb->currentProposal()->complete);

        QElapsedTimer stopTimer;
        stopTimer.start();
        sb->stopCurrentRequest();
        const double stopMs = static_cast<double>(stopTimer.nsecsElapsed()) / 1e6;
        const QString textAfterStop = sb->currentProposal().has_value() ? sb->currentProposal()->suggestedText : QString();
        QTest::qWait(150);
        const bool noLateWrite = sb->currentProposal().has_value() &&
                                 (sb->currentProposal()->suggestedText == textAfterStop);

        const double p50 = percentileOf(keyLatencies, 0.50);
        const double p95 = percentileOf(keyLatencies, 0.95);
        const double maxLat = percentileOf(keyLatencies, 1.00);

        std::printf("[P02] AI streaming verified=%s (deltasDuringTyping=%s, activeAtStop=%s) | Typing P50=%.2f ms, P95=%.2f ms, Max=%.2f ms (<= 16 ms) | Stop=%.2f ms (<= 100 ms) | NoLateWrite=%s\n",
                    streamStarted ? "YES" : "NO",
                    deltasArrivedDuringTyping ? "YES" : "NO",
                    stillStreamingAtStop ? "YES" : "NO",
                    p50, p95, maxLat, stopMs,
                    noLateWrite ? "PASS" : "FAIL");

        recordGate(QStringLiteral("P02.StreamActive"), srvOk && streamStarted && deltasArrivedDuringTyping,
                   QStringLiteral("before=%1 after=%2 chars").arg(lenBeforeTyping).arg(lenAfterTyping));
        recordGate(QStringLiteral("P02.TypingLatency"), maxLat <= 16.0,
                   QString::asprintf("Max=%.2f ms <= 16 ms", maxLat));
        recordGate(QStringLiteral("P02.StopLatency"), stopMs <= 100.0 && noLateWrite,
                   QString::asprintf("Stop=%.2f ms, NoLateWrite=%s", stopMs, noLateWrite ? "PASS" : "FAIL"));
    }

    // Generate fixed 10 MB, 2 MB & 100 MB samples in temp dir
    QTemporaryDir tempDir;
    const QString path2 = QDir(tempDir.path()).filePath(QStringLiteral("dict_2mb.txt"));
    const QString path10 = QDir(tempDir.path()).filePath(QStringLiteral("dict_10mb.txt"));
    const QString path100 = QDir(tempDir.path()).filePath(QStringLiteral("dict_100mb.txt"));
    generateChineseDictFile(path2, 2'000'000);
    generateChineseDictFile(path10, 10'000'000);
    generateChineseDictFile(path100, 100'000'000);

    // ------------------------------------------------------------------------
    // P03: 10 MB & 100 MB open latency and TRUE in-load peak working set (2 ms sampler)
    // ------------------------------------------------------------------------
    {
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

    // ------------------------------------------------------------------------
    // P04: 10 MB interactive workload (English + Chinese IME + rapid scroll + multi-tab)
    //      concurrent with real 100 MB background FileIO task + cooperative cancel <= 200 ms
    // ------------------------------------------------------------------------
    {
        MainWindow win(false);
        win.show();
        IEditorView* v1 = win.openFile(path10, false);
        IEditorView* v2 = win.openFile(path2, false);
        win.setCurrentTabIndex(0);
        auto* ed = dynamic_cast<ScintillaEditorView*>(v1);
        QTest::qWait(30);

        if (!ed || !v2) {
            std::printf("[P04] Failed to load fixtures\n");
            return 1;
        }
        win.requestOpenFile(path100, false);

        // 1) English typing (20 chars)
        const int64_t bytesBeforeTyping = ed->document()->byteLength();
        std::vector<double> asciiLat;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer t;
            t.start();
            QKeyEvent ev(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
            QApplication::sendEvent(ed, &ev);
            ed->viewport()->repaint();
            asciiLat.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }
        const bool asciiExact = (ed->document()->byteLength() == bytesBeforeTyping + 20);

        // 2) Chinese IME composition + commit (10 rounds of "你好")
        const int64_t bytesBeforeIme = ed->document()->byteLength();
        const QString imeToken = QStringLiteral("你好");
        std::vector<double> imeLat;
        for (int i = 0; i < 10; ++i) {
            QElapsedTimer t;
            t.start();
            QInputMethodEvent preedit(QStringLiteral("nihao"), {});
            QApplication::sendEvent(ed, &preedit);
            ed->viewport()->repaint();
            QInputMethodEvent commit;
            commit.setCommitString(imeToken);
            QApplication::sendEvent(ed, &commit);
            ed->viewport()->repaint();
            imeLat.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }
        const bool imeExact = (ed->document()->byteLength() == bytesBeforeIme + 10 * imeToken.toUtf8().size());

        // 3) Rapid vertical scrolling (20 jumps)
        std::vector<double> scrollLat;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer t;
            t.start();
            ed->send(SCI_LINESCROLL, 0, 200);
            ed->viewport()->repaint();
            scrollLat.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }

        // 4) Multi-tab switching (10 switches between Tab 0 and Tab 1)
        std::vector<double> tabLat;
        for (int i = 0; i < 10; ++i) {
            QElapsedTimer t;
            t.start();
            win.setCurrentTabIndex((i % 2 == 0) ? 1 : 0);
            win.repaint();
            tabLat.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }

        // 5) Cooperative cancellation latency of the 100 MB background scan
        QElapsedTimer tCancel;
        tCancel.start();
        const bool active = win.isOpeningFile();
        win.cancelFileOpen();
        const bool stopped = waitUntil([&]() { return !win.isOpeningFile(); }, 2000);
        const double bgCancelMs = static_cast<double>(tCancel.nsecsElapsed()) / 1e6;

        const double asciiMax = percentileOf(asciiLat, 1.00);
        const double imeMax = percentileOf(imeLat, 1.00);
        const double scrollMax = percentileOf(scrollLat, 1.00);
        const double tabP95 = percentileOf(tabLat, 0.95);
        const double tabMax = percentileOf(tabLat, 1.00);

        std::printf("[P04] Under 100MB BG task | ASCII Max=%.2f ms (exact=%s) | IME Max=%.2f ms (exact=%s) | Scroll Max=%.2f ms | TabSwitch P95=%.2f ms Max=%.2f ms | BgCancel=%.2f ms (<= 200 ms)\n",
                    asciiMax, asciiExact ? "YES" : "NO",
                    imeMax, imeExact ? "YES" : "NO",
                    scrollMax, tabP95, tabMax, bgCancelMs);

        recordGate(QStringLiteral("P04.AsciiTyping"), asciiExact && asciiMax <= 16.0,
                   QString::asprintf("Max=%.2f ms <= 16 ms, exact=%s", asciiMax, asciiExact ? "YES" : "NO"));
        recordGate(QStringLiteral("P04.ChineseIME"), imeExact && imeMax <= 16.0,
                   QString::asprintf("Max=%.2f ms <= 16 ms, exact=%s", imeMax, imeExact ? "YES" : "NO"));
        recordGate(QStringLiteral("P04.RapidScroll"), scrollMax <= 16.0,
                   QString::asprintf("Max=%.2f ms <= 16 ms", scrollMax));
        recordGate(QStringLiteral("P04.TabSwitch"), v2 != nullptr && tabMax <= 16.0,
                   QString::asprintf("P95=%.2f ms (Max=%.2f ms <= 16 ms)", tabP95, tabMax));
        recordGate(QStringLiteral("P04.BgCancel"), active && stopped && win.tabCount() == 2 && bgCancelMs <= 200.0,
                   QString::asprintf("%.2f ms <= 200 ms", bgCancelMs));
    }

    // ------------------------------------------------------------------------
    // P05: 100 MB Search (head/mid/tail/none) & 10,000-hit Replace All + Full SHA-256 Undo check
    // ------------------------------------------------------------------------
    {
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
        if (!edRepl) return 1;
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
        if (!waitUntil([=]() { return !replaceBar->isReplacing(); }, 10000)) return 1;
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
    }

    // ------------------------------------------------------------------------
    // P06: Idle CPU, Disk Write I/O, and Network Activity on real LiteText.exe
    // ------------------------------------------------------------------------
    if (QFileInfo::exists(appExe) && idleSeconds > 0) {
        QProcess proc;
        proc.start(appExe, {QStringLiteral("--bench-idle"), QString::number(idleSeconds)});
        const int timeoutMs = (idleSeconds + 30) * 1000;
        bool parsed = false;
        double deltaCpuMs = -1.0;
        double cpuPct = 999.0;
        double wsMb = 0.0;
        int handles = 0;
        int64_t deltaWriteOps = -1;
        int64_t deltaWriteBytes = -1;
        int activeTcp = -1;

        if (proc.waitForFinished(timeoutMs) && proc.exitCode() == 0) {
            const QByteArray out = proc.readAllStandardOutput().trimmed();
            const QJsonObject obj = QJsonDocument::fromJson(out).object();
            if (obj.contains(QStringLiteral("cpuPctOneCore"))) {
                parsed = true;
                deltaCpuMs = obj.value(QStringLiteral("deltaCpuMs")).toDouble();
                cpuPct = obj.value(QStringLiteral("cpuPctOneCore")).toDouble();
                wsMb = obj.value(QStringLiteral("workingSetBytes")).toDouble() / 1e6;
                handles = obj.value(QStringLiteral("handleCount")).toInt();
                deltaWriteOps = obj.value(QStringLiteral("deltaIoWriteOps")).toInteger();
                deltaWriteBytes = obj.value(QStringLiteral("deltaIoWriteBytes")).toInteger();
                activeTcp = obj.value(QStringLiteral("activeTcpConnections")).toInt();
            }
        }

        std::printf("[P06] Idle (%d s): deltaCPU=%.1f ms (%.2f%% <= 1%%) | DiskWriteOps=%lld (==0) | DiskWriteBytes=%lld (==0) | ActiveTCP=%d (==0) | WS=%.1f MB | Handles=%d\n",
                    idleSeconds, deltaCpuMs, cpuPct,
                    static_cast<long long>(deltaWriteOps),
                    static_cast<long long>(deltaWriteBytes),
                    activeTcp, wsMb, handles);

        recordGate(QStringLiteral("P06.IdleCpu"), parsed && cpuPct <= 1.0,
                   QString::asprintf("%.2f%% <= 1.0%%", cpuPct));
        recordGate(QStringLiteral("P06.ZeroDiskAndNet"),
                   parsed && deltaWriteOps == 0 && deltaWriteBytes == 0 && activeTcp == 0,
                   QStringLiteral("writeOps=%1, writeBytes=%2, tcp=%3")
                       .arg(deltaWriteOps).arg(deltaWriteBytes).arg(activeTcp));
    } else {
        recordGate(QStringLiteral("P06.Idle"), false, QStringLiteral("Skipped or LiteText.exe missing"));
    }

    // ------------------------------------------------------------------------
    // P07: Multi-cycle 100 MB open/edit/close memory & handle reclamation (per-cycle wait!)
    // ------------------------------------------------------------------------
    {
        MainWindow win(false);
        win.createNewTab(QStringLiteral("保留空白"));
        QCoreApplication::processEvents();
        const auto baseSnap = ProcessMetrics::captureCurrentProcess();

        int64_t midWs = baseSnap.workingSetBytes;
        uint32_t midHandles = baseSnap.handleCount;
        for (int c = 1; c <= leakCycles; ++c) {
            IEditorView* ed = openThroughWindow(win, path100);
            if (!ed) return 1;
            if (ed) {
                ed->insertUtf8AtCaret("edit");
                const int idx = win.tabCount() - 1;
                win.closeTab(idx, false);
            }
            QTest::qWait(cycleWaitMs);
            if (c == std::max(1, leakCycles / 2)) {
                const auto s = ProcessMetrics::captureCurrentProcess();
                midWs = s.workingSetBytes;
                midHandles = s.handleCount;
            }
        }
        const auto endSnap = ProcessMetrics::captureCurrentProcess();
        const double deltaEndMb = static_cast<double>(endSnap.workingSetBytes - baseSnap.workingSetBytes) / 1e6;
        const double deltaMidToEndMb = static_cast<double>(endSnap.workingSetBytes - midWs) / 1e6;
        const bool memStable = (deltaMidToEndMb <= 20.0 && deltaEndMb <= 20.0);
        const bool handleStable = (endSnap.handleCount <= baseSnap.handleCount + 20);

        std::printf("[P07] %d cycles (wait %d ms/cycle) 100 MB: BaseWS=%.1f MB, MidWS=%.1f MB, EndWS=%.1f MB (delta=%.1f MB, mid->end=%.1f MB) | Handles base=%u mid=%u end=%u\n",
                    leakCycles, cycleWaitMs,
                    static_cast<double>(baseSnap.workingSetBytes) / 1e6,
                    static_cast<double>(midWs) / 1e6,
                    static_cast<double>(endSnap.workingSetBytes) / 1e6,
                    deltaEndMb, deltaMidToEndMb,
                    baseSnap.handleCount, midHandles, endSnap.handleCount);

        recordGate(QStringLiteral("P07.MemoryReclaim"), memStable,
                   QString::asprintf("delta=%.1f MB (<=20), mid->end=%.1f MB (<=20)", deltaEndMb, deltaMidToEndMb));
        recordGate(QStringLiteral("P07.HandleStability"), handleStable,
                   QStringLiteral("base=%1 end=%2 (<=base+20)").arg(baseSnap.handleCount).arg(endSnap.handleCount));
    }

    // ------------------------------------------------------------------------
    // P08: 21 MB / 1,000,000-match FindReplaceBar replace-box edit zero-rescan check
    // ------------------------------------------------------------------------
    {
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

        if (!ed) return 1;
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
    }

    // ------------------------------------------------------------------------
    // P09：真实 100 MB 正式保存覆盖快照与写盘，测量整个期间的事件循环间隔。
    // ------------------------------------------------------------------------
    {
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

    // ------------------------------------------------------------------------
    // Final Release Gate Summary (returns non-zero on ANY failure!)
    // ------------------------------------------------------------------------
    std::printf("\n=== Release Gate Summary ===\n");
    int passedCount = 0;
    for (const auto& g : gates) {
        if (g.passed) ++passedCount;
        std::printf("  [%s] %-24s : %s\n",
                    g.passed ? "PASS" : "FAIL",
                    qPrintable(g.name),
                    qPrintable(g.detail));
    }
    const bool allPassed = (passedCount == static_cast<int>(gates.size()));
    std::printf("\n=== Benchmark Result: %s (%d/%d gates passed) ===\n",
                allPassed ? "PASS" : "FAIL",
                passedCount,
                static_cast<int>(gates.size()));
    return allPassed ? 0 : 1;
}
