#pragma once

#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ScintillaQt.h"
#include "UndoHistory.h"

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
    void test_windowed_layout_navigation();
    void test_long_line_ime_context();
    void test_windowed_layout_cache_and_resize();
    void test_document_cache_line_changes();
    void test_windowed_brace_styles_and_positions();

    void test_undo_blocks_validate_bounds_and_preserve_redo() {
        Scintilla::Internal::ScrapStack stack;
        QVERIFY(!stack.CurrentText(1));
        QVERIFY(!stack.TextAt(1));
        const std::string large(1024 * 1024 + 1, 'x');
        stack.Push("abc", 3);
        stack.Push(large.data(), large.size());
        stack.Push(nullptr, 0);
        QVERIFY(!stack.TextAt(2, 2));
        QVERIFY(!stack.TextAt(large.size() + 4));
        stack.MoveBack(large.size());
        QCOMPARE(QByteArray(stack.CurrentText(3, 3), 3), QByteArray("abc"));
        QVERIFY(!stack.CurrentText(4));
        // 用长度溢出可重复地触发分配前的异常路径，不实际耗尽内存。
        QVERIFY_EXCEPTION_THROWN(stack.Push("x", SIZE_MAX), std::length_error);
        QVERIFY(stack.CurrentText(0, large.size()));
        QCOMPARE(stack.CurrentText(0, large.size())[large.size()-1], 'x');
        stack.MoveBack(1);
        stack.Push("de", 2);
        QCOMPARE(QByteArray(stack.TextAt(0, 4), 4), QByteArray("abde"));
        QVERIFY(!stack.TextAt(0, 5));
        stack.SetCurrent(100);
        QVERIFY_EXCEPTION_THROWN(stack.Push("x", 1), std::out_of_range);

        Scintilla::Internal::UndoHistory history;
        bool sequence = false;
        using Scintilla::Internal::ActionType;
        history.AppendAction(ActionType::insert, 0, "abc", 3, sequence);
        QVERIFY_EXCEPTION_THROWN(history.SetCurrent(-1, 3), std::out_of_range);
        QVERIFY_EXCEPTION_THROWN(history.SetCurrent(2, 3), std::out_of_range);
        QCOMPARE(history.Current(), 1);
        history.PushUndoActionType(static_cast<int>(ActionType::insert), 3);
        QVERIFY_EXCEPTION_THROWN(history.ChangeLastUndoActionText(SIZE_MAX, "x"), std::length_error);
        QCOMPARE(history.Length(1), 0);
        history.ChangeLastUndoActionText(1, "d");
        QCOMPARE(history.Text(1), std::string_view("d"));
    }

    void test_page_cache_reuses_lines_and_evicts_oldest_by_bytes() {
        using Scintilla::Internal::LineLayoutCache;
        LineLayoutCache cache;
        cache.SetLevel(Scintilla::LineCache::Page);
        const auto retrieve = [&](int line) { return cache.Retrieve(line, 1, 300000, 0, 32, 500); };
        auto first = retrieve(1);
        const auto compactBytes = first->MemoryBytes();
        first->SetUniformPositions(9.25);
        QCOMPARE(first->GetPosition(299999), 299999 * 9.25);
        QCOMPARE(first->PositionMemoryBytes(), size_t(0));
        auto second = retrieve(2);
        second->ClearPositions();
        QVERIFY(second->MemoryBytes() > compactBytes);
        std::weak_ptr oldest = second;
        second.reset();
        QCOMPARE(retrieve(1).get(), first.get());
        // 模拟即将分配的位置缓冲区，验证只清退最久未用的那一行。
        const auto reserve = LineLayoutCache::byteBudget - cache.MemoryBytes() + 1;
        cache.TrimToBudget(nullptr, reserve);
        QVERIFY(oldest.expired());
        QVERIFY(cache.MemoryBytes() + reserve <= LineLayoutCache::byteBudget);
        QCOMPARE(retrieve(1).get(), first.get());
        first->ClearPositions();
        QVERIFY(!first->HasUniformPositions());
        QVERIFY(first->PositionMemoryBytes() > 0);
    }

    void test_multiple_long_lines_scroll_hit_test_and_highlight() {
        ScintillaEditorView view;
        view.resize(910, 510);
        view.show();
        QByteArray row(300000, 'a');
        row.replace(row.size() - 6, 6, "needle");
        const auto pair = row + "\r\n" + QByteArray(400000, 'b') + '\n';
        const auto content = pair.repeated(25);
        view.setInitialContent(content, true);
        view.setSearchHighlights(QStringLiteral("needle"), {});
        QTest::qWait(30);
        QCOMPARE(view.send(SCI_GETLAYOUTCACHE), SC_CACHE_PAGE);
        QCOMPARE(view.send(SCI_GETENDSTYLED), content.size());
        const auto x = [&](int pos) { return view.send(SCI_POINTXFROMPOSITION, 0, pos); };
        const auto width = x(10000) - x(0);
        QVERIFY(width > 0);
        QVERIFY(qAbs(x(row.size()) - x(0) - width * 30) <= 30);
        view.send(SCI_SETXOFFSET, x(row.size()) - x(0) - 350);
        for (const int index : {0, 12, 3, 0}) {
            view.send(SCI_SETFIRSTVISIBLELINE, index * 2);
            view.viewport()->repaint();
            const int hit = index * pair.size() + row.size() - 6;
            const auto y = view.send(SCI_POINTYFROMPOSITION, 0, hit) + view.send(SCI_TEXTHEIGHT, 0) / 2;
            QVERIFY(x(hit) > 0 && x(hit) < view.viewport()->width());
            QCOMPARE(view.send(SCI_POSITIONFROMPOINTCLOSE, x(hit), y), hit);
            QTRY_VERIFY_WITH_TIMEOUT(view.send(SCI_INDICATORVALUEAT, ScintillaEditorView::kSearchMatchIndicator, hit), 2000);
            QVERIFY(view.lastHighlightScanBytes() < 65536);
        }
        QCOMPARE(view.document()->allBytes(), content);
        QVERIFY(!view.document()->isModified());
    }

    void test_long_line_layout_fallback_and_invalidation() {
        ScintillaEditorView view;
        view.resize(900, 500);
        view.show();
        const QByteArray original(300000, 'i');
        view.setInitialContent(original, true);
        const auto x = [&](int pos) { return view.send(SCI_POINTXFROMPOSITION, 0, pos); };
        const auto originalWidthTotal = x(original.size()) - x(0);
        const auto originalWidth = x(12001) - x(12000);
        QVERIFY(originalWidth > 0);
        // 等长替换也必须使旧坐标失效。制表符跨四列，撤销后恢复等宽索引。
        view.send(SCI_SETTABWIDTH, 4);
        QVERIFY(view.document()->replaceRange(12000, 12001, "\t", view.document()->contentVersion()));
        QVERIFY(x(12001) - x(12000) > originalWidth * 2);
        view.document()->undo();
        QCOMPARE(x(original.size()) - x(0), originalWidthTotal);
        const auto utf8 = QStringLiteral("中😀").toUtf8();
        QVERIFY(view.document()->replaceRange(12000, 12001, utf8, view.document()->contentVersion()));
        QVERIFY(x(12000 + utf8.size()) > x(12000));
        QCOMPARE(view.send(SCI_POSITIONAFTER, 12000), 12003);
        view.document()->undo();
        view.send(SCI_STYLESETSIZE, 1, 24);
        view.send(SCI_STARTSTYLING, 12000);
        view.send(SCI_SETSTYLING, 1, 1);
        QVERIFY(x(12001) - x(12000) > originalWidth);
        view.send(SCI_CLEARDOCUMENTSTYLE);
        AppSettings settings;
        settings.fontFamily = QStringLiteral("Arial");
        view.applyEditorPreferences(settings);
        // 无窗口平台可能只提供等宽替代字体，以同字体、同内容的短行实测宽度为准。
        const auto mixed = QByteArray("WWWWWWWWWWiiiiiiiiii");
        view.setInitialContent(mixed + '\n' + original, true);
        const auto offset = mixed.size() + 1;
        QVERIFY(view.document()->replaceRange(offset, offset + mixed.size(), mixed, view.document()->contentVersion()));
        for (int pos : {10, 20})
            QCOMPARE(x(offset + pos) - x(offset), x(pos) - x(0));
        if (QGuiApplication::platformName() == QStringLiteral("windows"))
            QVERIFY(x(offset + 10) - x(offset) > x(offset + 20) - x(offset + 10));
        view.document()->undo();
        QCOMPARE(view.document()->allBytes(), mixed + '\n' + original);
    }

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
        QTest::newRow("unicode-100MB") << 100'000'000 << true;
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
        const double openGapMs = std::max(maxGap, elapsed.nsecsElapsed() - previous) / 1e6;
        double longestActionMs = 0;
        const auto measure = [&](const char* name, int64_t pos, const std::function<void()>& action) {
            QElapsedTimer timer;
            timer.start();
            action();
            const auto actionMs = timer.nsecsElapsed() / 1e6;
            view->viewport()->repaint();
            const auto totalMs = timer.nsecsElapsed() / 1e6;
            longestActionMs = std::max(longestActionMs, totalMs);
            if (bytes >= 50'000'000)
                qInfo("position=%lld %s=%.3fms repaint=%.3fms", static_cast<long long>(pos), name, actionMs, totalMs - actionMs);
            QCoreApplication::processEvents();
        };
        // 首尾和中间均触发真实排版；编辑并撤销必须逐字节恢复原文。
        for (auto position : {int64_t(0), int64_t(bytes / 2), int64_t(bytes)}) {
            if (unicode && position > 0 && position < bytes) {
                position = view->send(SCI_POSITIONAFTER,
                    static_cast<uptr_t>(view->send(SCI_POSITIONBEFORE, static_cast<uptr_t>(position))));
            }
            measure("jump", position, [&]() { view->setByteSelection(position, position); });
            measure("insert", position, [&]() { view->insertUtf8AtCaret("!"); });
            measure("undo", position, [&]() { view->document()->undo(); });
        }
        view->setByteSelection(0, 0);
        SearchOptions options;
        options.matchCase = true;
        FindResult hit;
        measure("find", bytes - 12, [&]() { hit = view->searchableDocument()->findNext(QStringLiteral("FINDME_END"), true, options); });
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
        // 继续派发真实事件，避免 qWait 内部睡眠干扰心跳间隔。
        QEventLoop settle;
        QTimer::singleShot(20, &settle, &QEventLoop::quit);
        settle.exec();
        maxGap = std::max(maxGap, elapsed.nsecsElapsed() - previous);
        heartbeat.stop();
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), content);
        QVERIFY(!view->document()->isModified());
        qInfo("LongLine bytes=%d unicode=%d open=%.2fms openGap=%.2fms actionMax=%.2fms save=%.2fms eventLoopMaxGap=%.2fms",
            bytes, unicode, openMs, openGapMs, longestActionMs, saveMs, maxGap / 1e6);
        // 为共享测试机保留调度余量，同时拦截整行重排引起的秒级停顿。
        if (bytes >= 50'000'000) {
            QVERIFY2(longestActionMs < 250, "单次编辑或重绘阻塞界面超过 250 毫秒");
            QVERIFY2(maxGap < 250'000'000, "事件循环停顿超过 250 毫秒");
        }
    }
};

} // namespace litetext
