#pragma once

#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

namespace litetext {

class LongLineTests : public QObject {
    Q_OBJECT
private:
    static bool writeFile(const QString& path, const QByteArray& bytes) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    }

    static bool waitFor(const std::function<bool()>& done) {
        QEventLoop loop;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&]() { if (done()) loop.quit(); });
        poll.start(1);
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        if (!done()) loop.exec();
        return done();
    }

private slots:
    void test_default_accepts_long_line_and_explicit_limits_still_work() {
        QTemporaryDir directory;
        const auto path = directory.filePath(QStringLiteral("long.txt"));
        const QByteArray longLine(2 * FileIO::kStreamChunkSize + 17, 'x');
        QVERIFY(writeFile(path, "\xEF\xBB\xBF" + longLine + "\r\nend\r"));
        const auto result = FileIO::preflightCheck(path);
        QCOMPARE(result.error, OpenError::None);
        QCOMPARE(result.maxLineBytes, longLine.size());
        QCOMPARE(result.lineCount, 2);
        QCOMPARE(result.encoding.eol, EolStyle::Mixed);
        QVERIFY(result.encoding.hasBom);
        FileLimits limits;
        limits.maxSingleLineBytes = 1'000'000;
        QCOMPARE(FileIO::preflightCheck(path, limits).error, OpenError::ExceedsLineLengthLimit);
        limits.maxSingleLineBytes = 0;
        limits.maxFileBytes = longLine.size();
        QCOMPARE(FileIO::preflightCheck(path, limits).error, OpenError::ExceedsFileSizeLimit);
    }

    void test_paste_draft_and_reload_apply_protection() {
        QTemporaryDir directory;
        ScintillaEditorView view;
        view.setWordWrap(true);
        view.document()->setLanguage(TextLanguage::Json);
        view.setInitialContent("{}", true);
        const QByteArray longLine(1'000'001, 'x');
        view.insertUtf8AtCaret(longLine);
        QVERIFY(view.document()->usesLongLineMode());
        QVERIFY(!view.wordWrap());
        QCOMPARE(view.send(SCI_GETWRAPMODE), SC_WRAP_NONE);
        QCOMPARE(view.send(SCI_GETLEXER), 0);
        view.document()->setLanguage(TextLanguage::JavaScript);
        QCOMPARE(view.send(SCI_GETLEXER), 0);
        view.setWordWrap(true);
        QCOMPARE(view.send(SCI_GETWRAPMODE), SC_WRAP_NONE);

        DraftEntry entry;
        entry.language = QStringLiteral("json");
        entry.wordWrap = true;
        entry.caretByte = longLine.size();
        view.loadDraftContent(longLine, entry);
        QVERIFY(view.document()->usesLongLineMode());
        QCOMPARE(view.document()->allBytes(), longLine);
        QCOMPARE(view.send(SCI_GETWRAPMODE), SC_WRAP_NONE);
        QCOMPARE(view.send(SCI_GETLEXER), 0);

        const auto path = directory.filePath(QStringLiteral("short.json"));
        QVERIFY(writeFile(path, "{\"value\":42}"));
        QCOMPARE(view.loadFromFile(path).error, OpenError::None);
        QVERIFY(!view.document()->usesLongLineMode());
        QVERIFY(view.wordWrap());
        view.document()->setLanguage(TextLanguage::Json);
        QVERIFY(view.send(SCI_GETLEXER) != 0);
        QCOMPARE(view.send(SCI_GETWRAPMODE), SC_WRAP_WORD);
    }

    void test_join_undo_and_bulk_replacement_update_protection() {
        ScintillaEditorView view;
        view.setWordWrap(true);
        const QByteArray half(200'000, 'x');
        const auto original = half + '\n' + half;
        view.setInitialContent(original, true);
        QVERIFY(!view.document()->usesLongLineMode());
        QVERIFY(view.document()->replaceRange(half.size(), half.size() + 1, {}, view.document()->contentVersion()));
        QVERIFY(view.document()->usesLongLineMode());
        QVERIFY(!view.wordWrap());
        view.document()->undo();
        QVERIFY(!view.document()->usesLongLineMode());
        QVERIFY(view.wordWrap());
        QCOMPARE(view.document()->allBytes(), original);

        auto doc = view.scintillaDocument();
        QVERIFY(doc->beginReplacement(doc->contentVersion()));
        QVERIFY(doc->applyReplacementBlock(half.size(), half.size() + 1, {}));
        doc->finishReplacement(true, {});
        QVERIFY(doc->usesLongLineMode());
        QCOMPARE(doc->allBytes(), half + half);
        doc->undo();
        QVERIFY(!doc->usesLongLineMode());
        QCOMPARE(doc->allBytes(), original);

        // 长行位于短行之间，取样仍须识别，不能只检查首尾两行。
        view.setInitialContent("short\n" + QByteArray(1'000'001, 'x') + "\nshort", true);
        QVERIFY(doc->usesLongLineMode());
    }

    void test_window_long_lines_data() {
        QTest::addColumn<int>("bytes");
        QTest::addColumn<bool>("unicode");
        QTest::newRow("ascii-1MB-plus") << 1'000'001 << false;
        QTest::newRow("ascii-10MB") << 10'000'000 << false;
        QTest::newRow("ascii-50MB") << 50'000'000 << false;
        QTest::newRow("ascii-100MB") << 100'000'000 << false;
        QTest::newRow("unicode-10MB") << 10'000'000 << true;
        QTest::newRow("unicode-50MB") << 50'000'000 << true;
    }

    void test_window_long_lines() {
        QFETCH(int, bytes);
        QFETCH(bool, unicode);
        QTemporaryDir directory;
        const auto path = directory.filePath(QStringLiteral("long.json"));
        const auto target = directory.filePath(QStringLiteral("saved.json"));
        const auto unit = unicode ? QStringLiteral("中文𠀀😀é").toUtf8() : QByteArray("abcdef0123456789");
        QByteArray content("{\"value\":\"");
        content += unit.repeated((bytes - 40) / unit.size());
        content += QByteArray(bytes - content.size() - 12, 'x');
        content += "FINDME_END\"}";
        QCOMPARE(content.size(), bytes);
        QVERIFY(writeFile(path, content));

        MainWindow window(false);
        window.disableDraftAutoSave();
        window.resize(1000, 650);
        window.show();
        QTest::qWait(20);
        window.currentView()->setWordWrap(true);
        QElapsedTimer elapsed;
        elapsed.start();
        qint64 previous = 0;
        qint64 maxGap = 0;
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, &window, [&]() {
            const auto now = elapsed.nsecsElapsed();
            maxGap = std::max(maxGap, now - previous);
            previous = now;
        });
        heartbeat.start(1);
        window.requestOpenFile(path, false);
        QVERIFY(waitFor([&]() { return !window.isOpeningFile(); }));
        auto* view = dynamic_cast<ScintillaEditorView*>(window.currentView());
        QVERIFY(view);
        QCOMPARE(view->document()->filePath(), path);
        QVERIFY(view->document()->usesLongLineMode());
        QVERIFY(!view->document()->isReadOnly());
        QCOMPARE(view->document()->lineCount(), 1);
        QCOMPARE(view->document()->byteLength(), bytes);
        view->viewport()->repaint();
        const auto openMs = elapsed.nsecsElapsed() / 1e6;
        double longestActionMs = 0;
        const auto measure = [&](const std::function<void()>& action) {
            QElapsedTimer timer;
            timer.start();
            action();
            view->viewport()->repaint();
            longestActionMs = std::max(longestActionMs, timer.nsecsElapsed() / 1e6);
            QCoreApplication::processEvents();
        };
        // 首尾和中间均触发真实排版；编辑并撤销必须逐字节恢复原文。
        for (auto position : {int64_t(0), int64_t(bytes / 2), int64_t(bytes)}) {
            if (unicode && position > 0 && position < bytes) {
                position = view->send(SCI_POSITIONAFTER,
                    static_cast<uptr_t>(view->send(SCI_POSITIONBEFORE, static_cast<uptr_t>(position))));
            }
            measure([&]() { view->setByteSelection(position, position); });
            measure([&]() { view->insertUtf8AtCaret("!"); });
            measure([&]() { view->document()->undo(); });
        }
        view->setByteSelection(0, 0);
        SearchOptions options;
        options.matchCase = true;
        FindResult hit;
        measure([&]() { hit = view->searchableDocument()->findNext(QStringLiteral("FINDME_END"), true, options); });
        QVERIFY(hit.found);
        QCOMPARE(hit.matchStart, int64_t(bytes - 12));
        bool saved = false;
        bool finished = false;
        connect(window.documentManager(), &DocumentManager::saveFinished, &window, [&](uint64_t, bool ok) {
            saved = ok;
            finished = true;
        });
        QElapsedTimer saveTimer;
        saveTimer.start();
        QVERIFY(window.saveDocumentAs(view, target, false));
        QVERIFY(waitFor([&]() { return finished; }));
        const auto saveMs = saveTimer.nsecsElapsed() / 1e6;
        QVERIFY(saved);
        QTest::qWait(20);
        maxGap = std::max(maxGap, elapsed.nsecsElapsed() - previous);
        heartbeat.stop();
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), content);
        QVERIFY(!view->document()->isModified());
        qInfo("LongLine bytes=%d unicode=%d open=%.2fms actionMax=%.2fms save=%.2fms eventLoopMaxGap=%.2fms",
            bytes, unicode, openMs, longestActionMs, saveMs, maxGap / 1e6);
    }
};

} // namespace litetext
