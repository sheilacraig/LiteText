#include "PhaseFourTests.h"
#include "bootstrap/CliOptions.h"
#include "core/data/Table.h"
#include "core/io/FrequencyCounter.h"
#include "core/platform/ProcessMetrics.h"
#include "core/storage/AppPaths.h"
#include "core/storage/TextMarks.h"
#include "ui/LocalFileDrop.h"
#include "ui/data/TableGrid.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/icons/AppIcons.h"
#include <QAction>
#include <QDialog>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <QTcpServer>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

void PhaseFourTests::validateIdleAndLiteralFilenames() {
    for (const auto& option : QStringList{"--screenshot", "--portable-dir"}) {
        QVERIFY(!CliOptions::parse({"LiteText", option}).error.isEmpty());
        QVERIFY(!CliOptions::parse({"LiteText", option, "--bench-startup"}).error.isEmpty());
    }
    QVERIFY(!CliOptions::parse({"LiteText", "--unknown"}).error.isEmpty());
    const QStringList base{"LiteText", "--bench-idle"};
    QVERIFY(!CliOptions::parse(base).error.isEmpty());
    for (const auto& value : QStringList{"-1", "0", "1.5", "2147484", "9999999999", "--"})
        QVERIFY(!CliOptions::parse(base + QStringList{value}).error.isEmpty());
    const auto opts = CliOptions::parse(base + QStringList{"2147483", "--", "--bench-idle", "--bench-startup"});
    QVERIFY(opts.error.isEmpty());
    QCOMPARE(opts.benchIdleSeconds, CliOptions::maxIdleSeconds);
    QVERIFY(!opts.benchStartup);
    QCOMPARE(opts.filesToOpen, QStringList({"--bench-idle", "--bench-startup"}));
}

void PhaseFourTests::readPortablePathsConcurrently() {
    const auto old = AppPaths::portableBaseDir();
    const auto reset = qScopeGuard([&] { AppPaths::setPortableBaseDir(old); });
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto a = dir.filePath("A"), b = dir.filePath("B");
    AppPaths::setPortableBaseDir(a);
    std::jthread writer([&] {
        for (int i = 0; i < 5000; ++i) AppPaths::setPortableBaseDir(i % 2 ? a : b);
    });
    for (int i = 0; i < 5000; ++i) {
        const auto data = AppPaths::localDataDir();
        const auto config = AppPaths::configDir();
        QVERIFY(data == a + "/data" || data == b + "/data");
        QVERIFY(config == a + "/config" || config == b + "/config");
    }
}

void PhaseFourTests::dropRegularFilesAndRenderScaledIcons() {
    QTemporaryDir dir;
    const auto path = dir.filePath("sample.txt");
    QVERIFY(writeBytes(path, "sample"));
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(dir.path()), QUrl::fromLocalFile(path + ".missing"), QUrl("https://example.org")});
    QVERIFY(!hasLocalFileUrls(&mime));
    mime.setUrls(mime.urls() + QList<QUrl>{QUrl::fromLocalFile(path)});
    QVERIFY(hasLocalFileUrls(&mime));
    QVERIFY(!isLocalFileUrl(mime.urls().first()));
    const auto icon = AppIcons::get(IconId::AiTranslate);
    for (qreal scale : {1.0, 1.25, 1.5, 1.75, 2.0, 3.0}) {
        const auto pixmap = icon.pixmap(QSize(20, 20), scale);
        QCOMPARE(pixmap.width(), qRound(20 * scale));
        QCOMPARE(pixmap.devicePixelRatio(), scale);
        QVERIFY(!icon.pixmap(QSize(20, 20), scale, QIcon::Disabled).isNull());
    }
}

void PhaseFourTests::insertEmbeddedNullAndUndo() {
    ScintillaEditorView view;
    view.setInitialContent("abcd", true);
    view.setByteSelection(1, 2);
    auto doc = view.scintillaDocument();
    doc->insertUtf8AtCaret(QByteArray("X\0Y", 3));
    QCOMPARE(doc->allBytes(), QByteArray("abX\0Ycd", 7));
    QCOMPARE(view.send(SCI_GETCURRENTPOS), 5);
    doc->undo();
    QCOMPARE(doc->allBytes(), QByteArray("abcd"));
}

void PhaseFourTests::invertBookmarksInBatches() {
    MainWindow window(false);
    window.disableDraftAutoSave();
    auto* view = window.currentScintillaView();
    view->setInitialContent(QByteArray("x\n").repeated(12000), true);
    view->send(SCI_MARKERADD, 0, 1);
    QAction* invert = nullptr;
    for (auto* action : window.findChildren<QAction*>())
        if (action->text() == QStringLiteral("反选书签行")) invert = action;
    QVERIFY(invert);

    bool cancelled = false;
    int ticks = 0;
    QTimer timer;
    connect(&timer, &QTimer::timeout, &window, [&] {
        ++ticks;
        if (cancelled || !(view->send(SCI_MARKERGET, 1) & 2)) return;
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            cancelled = true;
            dialog->reject();
        }
    });
    timer.start(0);
    invert->trigger();
    timer.stop();
    QVERIFY(cancelled);
    QVERIFY(ticks > 0);
    QCOMPARE(view->send(SCI_MARKERNEXT, 0, 2), 0);
    QCOMPARE(view->send(SCI_MARKERNEXT, 1, 2), -1);
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 maxGap = 0;
    QTimer heartbeat;
    connect(&heartbeat, &QTimer::timeout, &window, [&] {
        maxGap = qMax(maxGap, elapsed.nsecsElapsed());
        elapsed.restart();
    });
    heartbeat.start(0);
    invert->trigger();
    heartbeat.stop();
    QVERIFY(maxGap > 0);
    qInfo("bookmarkLines=12001 eventLoopMaxGap=%.3fms", qMax(maxGap, elapsed.nsecsElapsed()) / 1e6);
    for (int line = 0; line <= 12000; ++line)
        QCOMPARE(bool(view->send(SCI_MARKERGET, line) & 2), line != 0);
}

void PhaseFourTests::boundStyleHistoryAndDiscardInvalidRanges() {
    TextMarks marks;
    QVERIFY(!marks.apply({{2, 1}, {-1, 8}, {1, 1}}, TextMarks::Bold, 0, 0));
    QVERIFY(marks.apply({{2, 1}, {0, 66}}, TextMarks::Bold, 0, 0));
    for (int step = 1; step <= 65; ++step) marks.splice(0, 1, false, step, false, false);
    for (int step = 65; step >= 1; --step) marks.splice(0, 1, true, step, true, false);
    auto spans = marks.spans();
    QCOMPARE(spans.size(), 1);
    QCOMPARE(spans.first().start, 1);
    QCOMPARE(spans.first().end, 66);
    QVERIFY(TextMarks::read(QUuid::createUuid().toString(), "revision", 66, spans));
    QVERIFY(spans.isEmpty());
}

void PhaseFourTests::rejectInvalidCells() {
    data::Table table;
    std::atomic<bool> stop{false};
    QVERIFY(table.parse("a,b\n1,2\n", ',', stop));
    QVERIFY(table.edit(1, 1, "ok"));
    QVERIFY(!table.edit(1, table.header.size(), "invalid"));
    QVERIFY(!table.edit(table.rows(), 1, "invalid"));
    QVERIFY(!table.edit(0, 0, "invalid"));
    QCOMPARE(table.row(1), QStringList({"1", "ok"}));
    QCOMPARE(table.cell(0, 0), QStringLiteral("a"));
    data::TableGrid model;
    model.locked = false;
    model.reset(table);
    const auto stale = model.index(0, 1);
    QVERIFY(table.parse("a\n1\n", ',', stop));
    model.reset(table);
    QVERIFY(!model.setData(stale, "invalid", Qt::EditRole));
    QVERIFY(!model.dirty);
    QVERIFY(model.setData(model.index(0, 0), "ok", Qt::EditRole));
    QVERIFY(model.dirty);
}

void PhaseFourTests::countLocalTcpListener() {
#ifdef _WIN32
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QTRY_VERIFY(ProcessMetrics::captureCurrentProcess().activeTcpConnections >= 1);
#else
    QSKIP("仅 Windows 使用 TCP 连接表");
#endif
}

void PhaseFourTests::tolerateBusyFrequencyRun() {
#ifdef _WIN32
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    std::atomic<bool> stop{false};
    LargeQueryResult result;
    {
        FrequencyCounter counter(stop, result, dir.path());
        const QString suffix(1024 * 1024, 'x');
        for (int i = 0; i < 8; ++i) QVERIFY(counter.add(QString::number(i) + suffix));
        const auto runs = QDir(dir.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        QCOMPARE(runs.size(), 1);
        const QDir run(dir.filePath(runs.first()));
        const auto files = run.entryList(QDir::Files);
        QCOMPARE(files.size(), 1);
        const auto path = QDir::toNativeSeparators(run.filePath(files.first()));
        // 模拟其他应用短暂占用文件，仍允许读取和归并。
        HANDLE held = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(held != INVALID_HANDLE_VALUE);
        const auto release = qScopeGuard([held] { CloseHandle(held); });
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("高频统计临时文件清理失败"));
        counter.finish(128);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.count, 8);
        QVERIFY(result.truncated);
    }
    QVERIFY(QDir(dir.path()).isEmpty());
#else
    QSKIP("仅 Windows 使用文件共享锁");
#endif
}

} // namespace litetext
