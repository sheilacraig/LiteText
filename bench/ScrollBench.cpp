#include "ScrollBench.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/platform/ProcessMetrics.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScrollBar>
#include <QTimer>
#include <QtTest/QTest>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

namespace {
using namespace litetext;

QString argumentValue(const QStringList& arguments, const QString& key, const QString& fallback = {}) {
    const auto index = arguments.indexOf(key);
    return index >= 0 && index + 1 < arguments.size() ? arguments[index + 1] : fallback;
}

bool waitUntil(const std::function<bool()>& ready, int timeoutMs) {
    if (ready()) return true;
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() { if (ready()) loop.quit(); });
    poll.start(1);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    loop.exec();
    return ready();
}

QByteArray fileDigest(const QString& path, bool skipBom = false) {
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && (!skipBom || file.seek(3)) && hash.addData(&file)
        ? hash.result() : QByteArray{};
}

QByteArray documentDigest(const IDocument* document) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const bool ok = document->streamAllBytes([&](const char* data, int length) {
        hash.addData(QByteArrayView(data, length));
        return true;
    });
    return ok ? hash.result() : QByteArray{};
}

double percentile(std::vector<double> samples, double fraction) {
    if (samples.empty()) return 0;
    std::sort(samples.begin(), samples.end());
    return samples[static_cast<size_t>(std::ceil(fraction * (samples.size() - 1)))];
}

QJsonObject dragScrollBar(ScintillaEditorView& view, QScrollBar& scrollBar, int frames,
                         bool reverse, const QString& state, const QString& axis, double budgetMs) {
    std::vector<double> samples;
    QJsonArray timings;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 previous = 0;
    qint64 maxGap = 0;
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer);
    QObject::connect(&heartbeat, &QTimer::timeout, &view, [&]() {
        const auto now = elapsed.nsecsElapsed();
        maxGap = std::max(maxGap, now - previous);
        previous = now;
    });
    heartbeat.start(1);
    const int minimum = scrollBar.minimum();
    const int maximum = scrollBar.maximum();
    scrollBar.setTracking(true);
    scrollBar.setSliderDown(true);
    for (int frame = 0; frame < frames; ++frame) {
        const int step = reverse ? frames - 1 - frame : frame;
        const int target = minimum + static_cast<int>((static_cast<int64_t>(maximum) - minimum) * step / (frames - 1));
        QElapsedTimer action;
        action.start();
        scrollBar.setSliderPosition(target);
        const auto moved = action.nsecsElapsed();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        const auto processed = action.nsecsElapsed();
        view.viewport()->repaint();
        const auto painted = action.nsecsElapsed();
        samples.push_back(painted / 1e6);
        timings.append(QJsonObject{{QStringLiteral("target"), target},
            {QStringLiteral("move_ms"), moved / 1e6},
            {QStringLiteral("events_ms"), (processed - moved) / 1e6},
            {QStringLiteral("repaint_ms"), (painted - processed) / 1e6}});
        // 尝试按 60 Hz 连续拖动；耗时超过一帧时不额外等待。
        const int remaining = 16 - static_cast<int>(action.elapsed());
        if (remaining > 0) QTest::qWait(remaining);
    }
    scrollBar.setSliderDown(false);
    QTest::qWait(25);
    maxGap = std::max(maxGap, elapsed.nsecsElapsed() - previous);
    heartbeat.stop();
    const auto process = ProcessMetrics::captureCurrentProcess();
    const double p50 = percentile(samples, 0.5);
    const double p95 = percentile(samples, 0.95);
    const double maximumMs = percentile(samples, 1.0);
    QJsonObject result{
        {QStringLiteral("state"), state}, {QStringLiteral("axis"), axis},
        {QStringLiteral("pass"), reverse ? QStringLiteral("warm-return") : QStringLiteral("cold-outbound")},
        {QStringLiteral("frames"), frames}, {QStringLiteral("scrollbar_maximum"), maximum},
        {QStringLiteral("timings"), timings},
        {QStringLiteral("action_p50_ms"), p50}, {QStringLiteral("action_p95_ms"), p95},
        {QStringLiteral("action_max_ms"), maximumMs}, {QStringLiteral("event_loop_max_gap_ms"), maxGap / 1e6},
        {QStringLiteral("working_set_bytes"), process.workingSetBytes},
        {QStringLiteral("process_peak_working_set_bytes"), process.peakWorkingSetBytes},
        {QStringLiteral("highlight_snapshot_bytes"), view.lastHighlightScanBytes()}
    };
    if (budgetMs > 0) result.insert(QStringLiteral("within_budget"), p95 <= budgetMs);
    std::printf("[Scroll] %s %s %s: P50=%.2f P95=%.2f max=%.2f gap=%.2f ms WS=%.1f MiB\n",
        qPrintable(state), qPrintable(axis), reverse ? "return" : "outbound", p50, p95, maximumMs,
        maxGap / 1e6, process.workingSetBytes / 1048576.0);
    std::fflush(stdout);
    return result;
}
} // namespace

int runScrollBenchmark(const QStringList& arguments) {
    const auto path = QFileInfo(argumentValue(arguments, QStringLiteral("--scroll-file"))).absoluteFilePath();
    const auto output = argumentValue(arguments, QStringLiteral("--scroll-output"));
    const auto saveCopy = argumentValue(arguments, QStringLiteral("--scroll-save-copy"));
    const auto stateOption = argumentValue(arguments, QStringLiteral("--scroll-state"), QStringLiteral("all"));
    const auto query = argumentValue(arguments, QStringLiteral("--scroll-query"), QStringLiteral("needle"));
    const int frames = argumentValue(arguments, QStringLiteral("--scroll-frames"), QStringLiteral("16")).toInt();
    const double budgetMs = argumentValue(arguments, QStringLiteral("--scroll-budget-ms"), QStringLiteral("0")).toDouble();
    if (frames < 4 || frames > 300 || (!output.isEmpty() &&
            (FileIO::canonicalPathKey(output) == FileIO::canonicalPathKey(path) ||
             (!saveCopy.isEmpty() && FileIO::canonicalPathKey(output) == FileIO::canonicalPathKey(saveCopy)))) ||
        (!saveCopy.isEmpty() && QFileInfo::exists(saveCopy)) ||
        !QStringList{QStringLiteral("all"), QStringLiteral("closed"), QStringLiteral("empty"), QStringLiteral("query")}.contains(stateOption)) {
        std::fprintf(stderr, "Invalid scroll benchmark arguments.\n");
        return 2;
    }
    const auto diskBefore = FileIO::queryDiskMeta(path);
    const auto digestBefore = fileDigest(path);
    if (!diskBefore.exists || digestBefore.isEmpty()) return 2;

    MainWindow window(false);
    window.disableDraftAutoSave();
    window.resize(1100, 760);
    window.show();
    QTest::qWait(30);
    QElapsedTimer opening;
    opening.start();
    window.requestOpenFile(path, false);
    if (!waitUntil([&]() { return !window.isOpeningFile(); }, 30000)) return 2;
    auto* view = window.currentScintillaView();
    if (!view || FileIO::canonicalPathKey(view->document()->filePath()) != FileIO::canonicalPathKey(path)) return 2;
    view->setReadOnlyMode(true);
    view->viewport()->repaint();
    const auto openMs = opening.nsecsElapsed() / 1e6;
    const auto loadedDigest = documentDigest(view->document());
    int64_t longestLine = 0;
    int64_t maxLineBytes = 0;
    for (int64_t line = 0; line < view->document()->lineCount(); ++line) {
        const auto start = view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line));
        const auto end = view->send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(line));
        if (end - start > maxLineBytes) { maxLineBytes = end - start; longestLine = line; }
    }
    QJsonArray results;
    const QStringList states = stateOption == QStringLiteral("all")
        ? QStringList{QStringLiteral("closed"), QStringLiteral("empty"), QStringLiteral("query")} : QStringList{stateOption};
    auto* bar = window.findReplaceBar();
    bool budgetPassed = true;
    for (const auto& state : states) {
        bar->setQueryText({});
        if (state == QStringLiteral("closed")) bar->hide();
        else bar->openFind(state == QStringLiteral("query") ? query : QString());
        QTest::qWait(40);
        for (const auto& axis : {QStringLiteral("vertical"), QStringLiteral("horizontal")}) {
            view->horizontalScrollBar()->setValue(0);
            view->verticalScrollBar()->setValue(axis == QStringLiteral("horizontal")
                ? static_cast<int>(view->send(SCI_VISIBLEFROMDOCLINE, static_cast<uptr_t>(longestLine))) : 0);
            const auto cache = view->send(SCI_GETLAYOUTCACHE);
            view->send(SCI_SETLAYOUTCACHE, SC_CACHE_NONE);
            view->send(SCI_SETLAYOUTCACHE, static_cast<uptr_t>(cache));
            view->viewport()->repaint();
            auto* scrollBar = axis == QStringLiteral("vertical") ? view->verticalScrollBar() : view->horizontalScrollBar();
            for (const bool reverse : {false, true}) {
                const auto result = dragScrollBar(*view, *scrollBar, frames, reverse, state, axis, budgetMs);
                if (budgetMs > 0 && reverse && !result.value(QStringLiteral("within_budget")).toBool()) budgetPassed = false;
                results.append(result);
            }
        }
    }
    bool savedExact = true;
    if (!saveCopy.isEmpty()) {
        if (FileIO::canonicalPathKey(saveCopy) == FileIO::canonicalPathKey(path)) return 2;
        bool finished = false;
        bool saved = false;
        const auto savedConnection = QObject::connect(window.documentManager(), &DocumentManager::saveFinished, &window, [&](uint64_t, bool ok) {
            saved = ok;
            finished = true;
        });
        savedExact = window.saveDocumentAs(view, saveCopy, false) && waitUntil([&]() { return finished; }, 30000) &&
            saved && fileDigest(saveCopy) == digestBefore;
        QObject::disconnect(savedConnection);
    }
    const bool unchanged = documentDigest(view->document()) == loadedDigest &&
        FileIO::queryDiskMeta(path) == diskBefore && fileDigest(path) == digestBefore;
    const auto encoding = view->document()->encoding();
    const bool payloadMatches = loadedDigest == (encoding.hasBom ? fileDigest(path, true) : digestBefore);
    QJsonObject report{
        {QStringLiteral("file_bytes"), diskBefore.fileSize}, {QStringLiteral("lines"), view->document()->lineCount()},
        {QStringLiteral("maximum_line_bytes"), maxLineBytes}, {QStringLiteral("open_ms"), openMs},
        {QStringLiteral("read_only"), view->document()->isReadOnly()},
        {QStringLiteral("document_and_source_unchanged"), unchanged},
        {QStringLiteral("loaded_payload_matches"), payloadMatches},
        {QStringLiteral("saved_copy_matches"), saveCopy.isEmpty() ? QJsonValue() : QJsonValue(savedExact)},
        {QStringLiteral("full_count_dispatches"), static_cast<qint64>(bar->matchScanDispatchCount())},
        {QStringLiteral("budget_ms"), budgetMs}, {QStringLiteral("warm_budget_passed"), budgetPassed},
        {QStringLiteral("phases"), results}
    };
    const auto bytes = QJsonDocument(report).toJson(QJsonDocument::Indented);
    if (!output.isEmpty()) {
        QSaveFile file(output);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) return 2;
    }
    std::printf("[Scroll] sourceUnchanged=%s payloadExact=%s open=%.2f ms\n",
        unchanged ? "yes" : "no", payloadMatches ? "yes" : "no", openMs);
    return unchanged && payloadMatches && savedExact && budgetPassed ? 0 : 1;
}
