#include "Benchmarks.h"
#include "BenchSupport.h"
#include "ui/MainWindow.h"
#include "tests/MockAiServer.h"
#include "ui/ai/AiSidebar.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QtTest/QTest>
#include <algorithm>
#include <cstdio>

namespace litetext::bench {

void measureAiStreaming(const RecordGate& recordGate) {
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

bool measureInteraction(const QString& path2, const QString& path10, const QString& path100, const RecordGate& recordGate) {
    MainWindow win(false);
    win.show();
    IEditorView* v1 = win.openFile(path10, false);
    IEditorView* v2 = win.openFile(path2, false);
    win.setCurrentTabIndex(0);
    auto* ed = dynamic_cast<ScintillaEditorView*>(v1);
    QTest::qWait(30);

    if (!ed || !v2) {
        std::printf("[P04] Failed to load fixtures\n");
        return false;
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
    return true;
}

} // namespace litetext::bench
