#pragma once

#include "MockAiServer.h"
#include "ai/AiRequestBuilder.h"
#include "ai/AiTemplates.h"
#include "app/IUserInteraction.h"
#include "core/io/FileIO.h"
#include "core/storage/AppSettings.h"
#include "core/storage/DraftStore.h"
#include "ui/MainWindow.h"
#include "ui/ai/AiSidebar.h"
#include "ui/ai/AiChatPane.h"
#include "app/DraftSessionController.h"
#include "app/DocumentManager.h"
#include <QPlainTextEdit>
#include "ui/commands/CommandRegistry.h"
#include "ui/dialogs/AiSettingsDialog.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/theme/ThemeManager.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QAction>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QTemporaryDir>
#include <QSemaphore>
#include <QScopeGuard>
#include <QtTest/QtTest>

#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

class IntegrationTests : public QObject {
    Q_OBJECT
private:
    static bool saveAndWait(MainWindow& window, const std::function<bool()>& start) {
        QSignalSpy finished(window.documentManager(), &DocumentManager::saveFinished);
        if (!start() && !window.documentManager()->isSaving()) return false;
        if (finished.isEmpty() && !finished.wait(5000)) return false;
        return finished.last()[1].toBool();
    }

    static bool flushDrafts(MainWindow& window) {
        QSignalSpy finished(window.draftController(), &DraftSessionController::flushFinished);
        const auto request = window.flushAllDrafts(5000);
        QElapsedTimer deadline;
        deadline.start();
        while (deadline.elapsed() < 6000) {
            for (const auto& result : finished) {
                if (result.at(0).toULongLong() == request) return result.at(1).toBool();
            }
            if (!finished.wait(static_cast<int>(6000 - deadline.elapsed()))) break;
        }
        return false;
    }

    static bool closeWindow(MainWindow& window) {
        QSignalSpy finished(&window, &MainWindow::closeFinished);
        QCloseEvent event;
        QApplication::sendEvent(&window, &event);
        if (event.isAccepted()) return true;
        if (finished.isEmpty() && !finished.wait(12000)) return false;
        return finished.last().at(0).toBool();
    }

private slots:
    void test_slow_draft_timeout_keeps_events_alive_and_destruction_safe() {
        QTemporaryDir directory;
        MainWindow window(false);
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto unblock = qScopeGuard([release]() { release->release(); });
        auto controller = std::make_unique<DraftSessionController>(&window, window.documentManager(), nullptr,
            [entered, release](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
                entered->release();
                release->acquire();
                return store.saveDraftStream(id, [&chunks](const AtomicFileWriter::ChunkWriter& write) {
                    for (const auto& chunk : chunks) if (!write(chunk.constData(), chunk.size())) return false;
                    return true;
                });
            });
        controller->enable(directory.path());
        window.currentView()->insertUtf8AtCaret(QStringLiteral("慢 IO 仍需完整保留的正文").toUtf8());
        QSignalSpy finished(controller.get(), &DraftSessionController::flushFinished);
        const auto request = controller->requestFlush(100);
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 2000);
        bool heartbeat = false;
        QTimer::singleShot(0, &window, [&heartbeat]() { heartbeat = true; });
        QTRY_VERIFY_WITH_TIMEOUT(heartbeat, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
        QCOMPARE(finished[0][0].toULongLong(), request);
        QVERIFY(!finished[0][1].toBool());
        QVERIFY(controller->isFlushing());
        const auto id = window.currentView()->draftId();
        controller.reset();
        release->release();
        const DraftStore reader(directory.path());
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(reader.sessionFilePath()), 3000);
        QByteArray bytes;
        QVERIFY(reader.loadDraftContent(id, bytes));
        QCOMPARE(bytes, QStringLiteral("慢 IO 仍需完整保留的正文").toUtf8());
        QCOMPARE(finished.count(), 1);
    }

    void test_large_draft_snapshot_writes_off_ui_thread_and_preserves_bytes() {
        QTemporaryDir directory;
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto unblock = qScopeGuard([release]() { release->release(); });
        auto background = std::make_shared<std::atomic<bool>>(false);
        MainWindow window(false, nullptr,
            [entered, release, background](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
                background->store(QThread::currentThread() != QCoreApplication::instance()->thread());
                entered->release();
                release->acquire();
                return store.saveDraftStream(id, [&chunks](const AtomicFileWriter::ChunkWriter& write) {
                    for (const auto& chunk : chunks) if (!write(chunk.constData(), chunk.size())) return false;
                    return true;
                });
            });
        window.enableDraftAutoSave(directory.path());
        const QByteArray content = QStringLiteral("大草稿𠀀😀\n").toUtf8().repeated(400000);
        QVERIFY(content.size() > 4 * 1024 * 1024);
        window.currentView()->setInitialContent(content, true);
        QSignalSpy finished(window.draftController(), &DraftSessionController::flushFinished);
        const auto request = window.flushAllDrafts();
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 3000);
        QVERIFY(background->load());
        bool heartbeat = false;
        QTimer::singleShot(0, &window, [&heartbeat]() { heartbeat = true; });
        QTRY_VERIFY_WITH_TIMEOUT(heartbeat, 1000);
        release->release();
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty() && finished.last()[0].toULongLong() == request, 3000);
        QVERIFY(finished.last()[1].toBool());
        QVERIFY(window.currentView()->isDraftSynced());
        QByteArray saved;
        QVERIFY(DraftStore(directory.path()).loadDraftContent(window.currentView()->draftId(), saved));
        QCOMPARE(saved, content);
    }

    void test_close_timeout_keeps_window_open_and_ignores_late_completion() {
        QTemporaryDir directory;
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto unblock = qScopeGuard([release]() { release->release(); });
        auto firstWrite = std::make_shared<std::atomic<bool>>(true);
        MainWindow window(false, nullptr,
            [entered, release, firstWrite](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
                if (firstWrite->exchange(false)) {
                    entered->release();
                    release->acquire();
                }
                return store.saveDraftStream(id, [&chunks](const AtomicFileWriter::ChunkWriter& write) {
                    for (const auto& chunk : chunks) if (!write(chunk.constData(), chunk.size())) return false;
                    return true;
                });
            });
        window.enableDraftAutoSave(directory.path());
        window.currentView()->insertUtf8AtCaret("keep this window open");
        window.show();
        QSignalSpy closed(&window, &MainWindow::closeFinished);
        QVERIFY(!window.close());
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 2000);
        bool heartbeat = false;
        QTimer::singleShot(0, &window, [&heartbeat]() { heartbeat = true; });
        QTRY_VERIFY_WITH_TIMEOUT(heartbeat, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 12000);
        QVERIFY(!closed.last()[0].toBool());
        QVERIFY(window.isVisible());
        QVERIFY(window.centralWidget()->isEnabled());
        release->release();
        QTRY_VERIFY_WITH_TIMEOUT(window.currentView()->isDraftSynced() && !window.draftController()->isFlushing(), 3000);
        QCOMPARE(closed.count(), 1);
        QVERIFY(window.isVisible());
        QVERIFY(closeWindow(window));
    }

    void test_save_as_draft_path_waits_asynchronously_for_old_snapshot() {
        QTemporaryDir directory;
        MainWindow window(false);
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto unblock = qScopeGuard([release]() { release->release(); });
        DraftSessionController controller(&window, window.documentManager(), nullptr,
            [entered, release](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
                entered->release();
                release->acquire();
                return store.saveDraftStream(id, [&chunks](const AtomicFileWriter::ChunkWriter& write) {
                    for (const auto& chunk : chunks) if (!write(chunk.constData(), chunk.size())) return false;
                    return true;
                });
            });
        controller.enable(directory.path());
        window.documentManager()->setDraftSaveDeferrer([&controller](std::function<void()> operation) {
            return controller.deferUntilIdle(std::move(operation));
        });
        connect(window.documentManager(), &DocumentManager::documentSaved, &controller,
                [&controller](IEditorView* view, const QString& id) { controller.onDocumentSaved(id, view->document()->filePath()); });
        auto* view = window.currentView();
        view->insertUtf8AtCaret("old");
        controller.requestFlush();
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 2000);
        view->insertUtf8AtCaret(" latest");
        const QString target = DraftStore(directory.path()).draftFilePath(view->draftId());
        QSignalSpy deferred(window.documentManager(), &DocumentManager::saveDeferred);
        QVERIFY(!window.saveDocumentAs(view, target, false));
        QCOMPARE(deferred.count(), 1);
        QVERIFY(view->document()->isUntitled());
        release->release();
        QTRY_COMPARE_WITH_TIMEOUT(view->document()->filePath(), target, 3000);
        QSignalSpy finished(&controller, &DraftSessionController::flushFinished);
        const auto request = controller.drain();
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty() && finished.last()[0].toULongLong() == request, 3000);
        QVERIFY(finished.last()[1].toBool());
        QFile file(target);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("old latest"));
        window.documentManager()->setDraftSaveDeferrer({});
        controller.detachHost();
    }

    void test_replace_orchestrator_phases_cancel_and_commit() {
        MainWindow window(false);
        auto* view = window.currentView();
        view->setInitialContent("a a a", true);
        ReplaceOrchestrator orchestrator;
        QSignalSpy finished(&orchestrator, &ReplaceOrchestrator::replacementFinished);
        QSignalSpy phases(&orchestrator, &ReplaceOrchestrator::phaseChanged);
        auto request = [view]() {
            MatchCountRequest request;
            request.docId = view->document()->docId();
            request.docVersion = view->document()->contentVersion();
            request.query = "a";
            request.matchCase = true;
            request.replacement = QByteArray("bbb");
            return request;
        };
        const auto cancellation = connect(&orchestrator, &ReplaceOrchestrator::phaseChanged, &orchestrator,
            [&orchestrator](ReplaceOrchestrator::Phase phase) {
                if (phase == ReplaceOrchestrator::Phase::Applying) orchestrator.requestCancellation();
            });
        orchestrator.start(view->document(), view->searchableDocument(), request(), view->document()->byteLength());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 2000);
        QVERIFY(!finished.last()[0].toBool());
        QCOMPARE(view->document()->allBytes(), QByteArray("a a a"));
        QCOMPARE(orchestrator.phase(), ReplaceOrchestrator::Phase::Idle);
        QVERIFY(phases.count() >= 5);
        disconnect(cancellation);
        orchestrator.start(view->document(), view->searchableDocument(), request(), view->document()->byteLength());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 2000);
        QVERIFY(finished.last()[0].toBool());
        QCOMPARE(finished.last()[1].toLongLong(), 3LL);
        QCOMPARE(view->document()->allBytes(), QByteArray("bbb bbb bbb"));
        view->document()->undo();
        QCOMPARE(view->document()->allBytes(), QByteArray("a a a"));
    }

    // E01: Chinese path, CJK/Ext-B/Emoji, BOM/no-BOM, LF/CRLF/Mixed/No-trailing-NL byte-exact preservation
    void test_E01_utf8_bom_eol_and_chinese_path() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cnDirPath = QDir(tempDir.path()).filePath(QStringLiteral("中文目录_测试"));
        QVERIFY(QDir().mkpath(cnDirPath));

        struct Case {
            QString name;
            QByteArray raw;
            bool expectBom;
            EolStyle expectEol;
        };

        const QByteArray sampleText = QStringLiteral("汉字𠀀表情😀👨‍👩‍👧‍👦").toUtf8();
        const QVector<Case> cases = {
            {QStringLiteral("无BOM_LF.txt"),
             sampleText + "\n第二行\n第三行\n", false, EolStyle::LF},
            {QStringLiteral("带BOM_CRLF.txt"),
             QByteArray("\xEF\xBB\xBF", 3) + sampleText + "\r\n第二行\r\n", true, EolStyle::CRLF},
            {QStringLiteral("混合换行_无尾换行.txt"),
             sampleText + "\r\n中间LF\n末尾无换行", false, EolStyle::Mixed},
            {QStringLiteral("单行无换行.txt"),
             sampleText, false, EolStyle::None}
        };

        MainWindow win(false);
        for (const auto& c : cases) {
            const QString srcPath = QDir(cnDirPath).filePath(c.name);
            const QString dstPath = QDir(cnDirPath).filePath(QStringLiteral("另存_") + c.name);
            {
                QFile f(srcPath);
                QVERIFY(f.open(QIODevice::WriteOnly));
                QCOMPARE(f.write(c.raw), c.raw.size());
            }

            IEditorView* ed = win.openFile(srcPath, false);
            QVERIFY(ed != nullptr);
            QCOMPARE(ed->document()->encoding().hasBom, c.expectBom);
            QCOMPARE(ed->document()->encoding().eol, c.expectEol);

            QVERIFY(saveAndWait(win, [&]() { return win.saveDocumentAs(ed, dstPath, false); }));
            QFile outF(dstPath);
            QVERIFY(outF.open(QIODevice::ReadOnly));
            QCOMPARE(outF.readAll(), c.raw);
        }

        const QString mixedPath = QDir(cnDirPath).filePath(QStringLiteral("混合换行_局部改.txt"));
        const QByteArray mixedOrig = QByteArray("首行A\r\n二行B\n末行C");
        {
            QFile f(mixedPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(mixedOrig);
        }
        IEditorView* ed = win.openFile(mixedPath, false);
        QVERIFY(ed != nullptr);
        QVERIFY(ed->document()->replaceRange(0, QByteArray("首行A").size(), QByteArray("首行Z"), ed->document()->contentVersion()));
        QVERIFY(saveAndWait(win, [&]() { return win.saveCurrentDocument(false); }));

        QFile checkF(mixedPath);
        QVERIFY(checkF.open(QIODevice::ReadOnly));
        QCOMPARE(checkF.readAll(), QByteArray("首行Z\r\n二行B\n末行C"));
    }

    // E02 UI integration: MainWindow refuses invalid UTF-8 / binary without opening tabs
    void test_E02_window_blocks_invalid_files() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString badPath = QDir(tempDir.path()).filePath(QStringLiteral("bad.txt"));
        { QFile f(badPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("a\xFF\xFE", 3); }
        MainWindow win(false);
        QCOMPARE(win.openFile(badPath, false), nullptr);
    }

    // E03: Independent tabs, dedup open, read-only save failure & external modification detection
    void test_E03_tabs_readonly_and_external_change() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString p1 = QDir(tempDir.path()).filePath(QStringLiteral("a.txt"));
        const QString p2 = QDir(tempDir.path()).filePath(QStringLiteral("b.txt"));
        const QString pSaveAs = QDir(tempDir.path()).filePath(QStringLiteral("a_copy.txt"));
        {
            QFile f1(p1); QVERIFY(f1.open(QIODevice::WriteOnly)); f1.write("original A");
            QFile f2(p2); QVERIFY(f2.open(QIODevice::WriteOnly)); f2.write("original B");
        }

        MainWindow win(false);
        IEditorView* ed1 = win.openFile(p1, false);
        IEditorView* ed2 = win.openFile(p2, false);
        QVERIFY(ed1 && ed2);
        QCOMPARE(win.tabCount(), 2);

        QCOMPARE(win.openFile(p1, false), ed1);
        QCOMPARE(win.tabCount(), 2);
        QCOMPARE(win.currentView(), ed1);

        QVERIFY(ed1->document()->replaceRange(0, 8, "edited A", ed1->document()->contentVersion()));
        QVERIFY(ed2->document()->replaceRange(0, 8, "edited B", ed2->document()->contentVersion()));
        QVERIFY(ed1->document()->isModified());
        QVERIFY(ed2->document()->isModified());

#ifdef _WIN32
        const std::wstring p1W = QDir::toNativeSeparators(p1).toStdWString();
        QVERIFY(SetFileAttributesW(p1W.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
        const SaveResult roRes = ed1->saveToFile(p1, false);
        QCOMPARE(roRes.error, SaveError::ReadOnlyTarget);
        QVERIFY(ed1->document()->isModified());
        QCOMPARE(ed1->document()->allBytes(), QByteArray("edited A A"));
        {
            QFile check(p1); QVERIFY(check.open(QIODevice::ReadOnly));
            QCOMPARE(check.readAll(), QByteArray("original A"));
        }
        QVERIFY(saveAndWait(win, [&]() { return win.saveDocumentAs(ed1, pSaveAs, false); }));
        {
            QFile check(pSaveAs); QVERIFY(check.open(QIODevice::ReadOnly));
            QCOMPARE(check.readAll(), QByteArray("edited A A"));
        }
        SetFileAttributesW(p1W.c_str(), FILE_ATTRIBUTE_NORMAL);
#endif

        QTest::qWait(20);
        {
            QFile ext(p2); QVERIFY(ext.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ext.write("EXTERNALLY MODIFIED CONTENT");
        }
        QVERIFY(ed2->hasExternalModification());
        const SaveResult extRes = ed2->saveToFile(p2, true);
        QCOMPARE(extRes.error, SaveError::ExternallyModified);
        {
            QFile check(p2); QVERIFY(check.open(QIODevice::ReadOnly));
            QCOMPARE(check.readAll(), QByteArray("EXTERNALLY MODIFIED CONTENT"));
        }
    }

    // E04: Selection-only Replace All + single-step Undo/Redo
    void test_E04_selection_replace_all_and_single_undo() {
        MainWindow win(false);
        IEditorView* ed = win.currentView();
        const QByteArray initial = QStringLiteral("词条甲 词条甲\n词条甲 词条甲\n词条甲").toUtf8();
        ed->setInitialContent(initial, true);

        const int64_t line1Start = QStringLiteral("词条甲 词条甲\n").toUtf8().size();
        const int64_t line1Len = QStringLiteral("词条甲 词条甲").toUtf8().size();
        ed->setByteSelection(line1Start, line1Start + line1Len);

        SearchOptions opts;
        opts.matchCase = true;
        opts.scope.selectionOnly = true;
        const ReplaceAllResult r = ed->searchableDocument()->replaceAll(
            QStringLiteral("词条甲"), QStringLiteral("词条乙"), opts);
        QCOMPARE(r.replacedCount, 2);
        QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("词条甲 词条甲\n词条乙 词条乙\n词条甲"));

        ed->document()->undo();
        QCOMPARE(ed->document()->allBytes(), initial);

        ed->document()->redo();
        QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("词条甲 词条甲\n词条乙 词条乙\n词条甲"));
    }

    // A01: AI OFF sends zero requests; AI ON default proofread sends ONLY prompt + selection
    void test_A01_default_off_and_minimal_selection_scope() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setReplyChunks({QStringLiteral("今日天气晴朗。")});

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = false;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-model");
        win.setAiSettings(s);

        QTemporaryDir dir;
        const QString filePath = QDir(dir.path()).filePath(QStringLiteral("SECRET_FILE_NAME.txt"));
        const QString content = QStringLiteral("上下文头部\n同行前缀_UNSELECTED_LINE_MARKER 今日天气晴郎。 同行后缀\n上下文尾部");
        {
            QFile f(filePath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(content.toUtf8());
        }
        IEditorView* ed = win.openFile(filePath, false);
        QVERIFY(ed != nullptr);

        const QByteArray fullUtf8 = ed->document()->allBytes();
        const QByteArray selTarget = QStringLiteral("今日天气晴郎。").toUtf8();
        const int64_t selStart = fullUtf8.indexOf(selTarget);
        QVERIFY(selStart > 0);
        ed->setByteSelection(selStart, selStart + selTarget.size());

        const AiTemplate proofread = win.aiTemplates().first();
        QVERIFY(!win.invokeSelectionTemplate(proofread, false));
        QTest::qWait(30);
        QCOMPARE(server.capturedCount(), 0);

        s.enabled = true;
        win.setAiSettings(s);
        QVERIFY(win.invokeSelectionTemplate(proofread, false));
        QTRY_COMPARE_WITH_TIMEOUT(server.capturedCount(), 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(win.ensureAiSidebar()->currentProposal().has_value() &&
                                 win.ensureAiSidebar()->currentProposal()->complete, 2000);

        const QString sentBody = QString::fromUtf8(server.capturedRequests().first().body);
        QVERIFY(sentBody.contains(QStringLiteral("今日天气晴郎。")));
        QVERIFY(!sentBody.contains(QStringLiteral("UNSELECTED_LINE_MARKER")));
        QVERIFY(!sentBody.contains(QStringLiteral("SECRET_FILE_NAME")));
        QVERIFY(!sentBody.contains(QStringLiteral("上下文头部")));
        QVERIFY(!sentBody.contains(QStringLiteral("上下文尾部")));
    }

    // A02: Edit original / switch tab / close tab while waiting -> never miswrites, Replace disabled
    void test_A02_staleness_guard_on_edit_switch_close() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setInitialDelayMs(150);
        server.setReplyChunks({QStringLiteral("今日天气晴朗。")});

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-model");
        win.setAiSettings(s);

        IEditorView* tab1 = win.currentView();
        tab1->setInitialContent(QStringLiteral("今日天气晴郎。").toUtf8(), true);
        tab1->setByteSelection(0, tab1->document()->byteLength());

        IEditorView* tab2 = win.createNewTab(QStringLiteral("第二个标签"), QStringLiteral("完全不同的文件").toUtf8(), true);
        win.setCurrentTabIndex(0);

        QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
        tab1->insertUtf8AtCaret(QStringLiteral("手动改写").toUtf8());
        win.setCurrentTabIndex(1);

        QTRY_VERIFY_WITH_TIMEOUT(win.ensureAiSidebar()->currentProposal().has_value() &&
                                 win.ensureAiSidebar()->currentProposal()->complete, 2000);

        QCOMPARE(QString::fromUtf8(tab2->document()->allBytes()), QStringLiteral("完全不同的文件"));
        QVERIFY(QString::fromUtf8(tab1->document()->allBytes()).contains(QStringLiteral("手动改写")));
        QVERIFY(!win.ensureAiSidebar()->isReplaceSelectionEnabled());

        win.setCurrentTabIndex(0);
        QVERIFY(!win.ensureAiSidebar()->isReplaceSelectionEnabled());

        win.closeTab(0, false);
        QVERIFY(!win.ensureAiSidebar()->isReplaceSelectionEnabled());
    }

    // A04: Accept rewrite, Undo restores original, Open same suggestion in new tab is independent
    void test_A04_accept_undo_and_open_new_tab() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setReplyChunks({QStringLiteral("今日天气晴朗。")});

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-model");
        win.setAiSettings(s);

        IEditorView* orig = win.currentView();
        const QByteArray origBytes = QStringLiteral("今日天气晴郎。").toUtf8();
        orig->setInitialContent(origBytes, true);
        orig->setByteSelection(0, origBytes.size());

        QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
        auto* sb = win.ensureAiSidebar();
        QTRY_VERIFY_WITH_TIMEOUT(sb->currentProposal().has_value() && sb->currentProposal()->complete, 2000);
        QVERIFY(sb->isReplaceSelectionEnabled());

        const auto prop = *sb->currentProposal();
        QVERIFY(orig->document()->replaceRange(prop.selectionStart, prop.selectionEnd,
                                               prop.suggestedText.toUtf8(), prop.targetDocVersion));
        QCOMPARE(QString::fromUtf8(orig->document()->allBytes()), QStringLiteral("今日天气晴朗。"));

        orig->document()->undo();
        QCOMPARE(orig->document()->allBytes(), origBytes);

        const int beforeTabs = win.tabCount();
        IEditorView* newTab = win.createNewTab(QStringLiteral("AI-校对"), prop.suggestedText.toUtf8(), false);
        QCOMPARE(win.tabCount(), beforeTabs + 1);
        QVERIFY(newTab->document()->isModified());
        QVERIFY(newTab->document()->isUntitled());
        QCOMPARE(QString::fromUtf8(newTab->document()->allBytes()), QStringLiteral("今日天气晴朗。"));
        QCOMPARE(orig->document()->allBytes(), origBytes);
    }

    // A05: Chinese IME composition, normal Tab indent, ghost accept/cancel, late response dropped
    void test_A05_ime_tab_esc_and_inline_ghost_cancellation() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setInitialDelayMs(120);
        server.setReplyChunks({QStringLiteral("补全续写")});

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-model");
        s.grantInlineContextAuthorization();
        win.setAiSettings(s);

        ScintillaEditorView* ed = win.currentScintillaView();
        ed->setInitialContent(QStringLiteral("测试").toUtf8(), true);
        ed->setByteSelection(ed->document()->byteLength(), ed->document()->byteLength());

        {
            QKeyEvent tabEv(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
            QApplication::sendEvent(ed, &tabEv);
            const QString afterTab = QString::fromUtf8(ed->document()->allBytes());
            QVERIFY(afterTab.startsWith(QStringLiteral("测试 ")) && afterTab.size() > 2);
            ed->document()->undo();
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("测试"));
        }

        QVERIFY(win.triggerManualInlineCompletion(false));
        win.cancelInlineCompletion();
        QTest::qWait(180);
        QVERIFY(!ed->hasGhostSuggestion());
        QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("测试"));

        const bool wasCanUndo = ed->document()->canUndo();
        ed->setGhostSuggestion(QStringLiteral("世界"), ed->document()->contentVersion(), ed->document()->selection().caretByte);
        QVERIFY(ed->hasGhostSuggestion());
        QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("测试"));
        QCOMPARE(ed->document()->canUndo(), wasCanUndo);

        {
            QSignalSpy updates(ed, &ScintillaEditorView::documentStateChanged);
            const auto versionBefore = ed->document()->contentVersion();
            QInputMethodEvent imePreedit(QStringLiteral("nihao"), {});
            QApplication::sendEvent(ed, &imePreedit);
            QCOMPARE(updates.count(), 1);
            QCOMPARE(ed->document()->contentVersion(), versionBefore + 1);
            QVERIFY(ed->isImeComposing());
            QVERIFY(!ed->hasGhostSuggestion());

            QInputMethodEvent imeCommit;
            imeCommit.setCommitString(QStringLiteral("你好"));
            QApplication::sendEvent(ed, &imeCommit);
            QCOMPARE(updates.count(), 2);
            QCOMPARE(ed->document()->contentVersion(), versionBefore + 2);
            QVERIFY(!ed->isImeComposing());
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("测试你好"));
        }

        ed->setGhostSuggestion(QStringLiteral("候选A"), ed->document()->contentVersion(), ed->document()->selection().caretByte);
        QVERIFY(ed->hasGhostSuggestion());
        {
            QKeyEvent escEv(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QApplication::sendEvent(ed, &escEv);
            QVERIFY(!ed->hasGhostSuggestion());
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("测试你好"));
        }

        ed->setGhostSuggestion(QStringLiteral("世界"), ed->document()->contentVersion(), ed->document()->selection().caretByte);
        {
            QKeyEvent tabEv(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
            QApplication::sendEvent(ed, &tabEv);
            QVERIFY(!ed->hasGhostSuggestion());
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("测试你好世界"));
        }
    }

    // A07: Per-field authorization isolation (current_line, filename without directory, cursor_context)
    void test_A07_per_field_authorization_and_preview_match() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setReplyChunks({QStringLiteral("OK")});

        QTemporaryDir dir;
        const QString secretSubDir = QDir(dir.path()).filePath(QStringLiteral("SECRET_DIR_PATH"));
        QVERIFY(QDir().mkpath(secretSubDir));
        const QString filePath = QDir(secretSubDir).filePath(QStringLiteral("entry_007.txt"));
        const QString docText = QStringLiteral(
            "CTX_BEFORE_MARKER\n"
            "LINE_OUTSIDE_MARKER [SELECTED_CORE] LINE_TAIL_MARKER\n"
            "CTX_AFTER_MARKER");
        {
            QFile f(filePath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(docText.toUtf8());
        }

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-model");
        s.inlineContextAuthorized = false;
        win.setAiSettings(s);

        IEditorView* ed = win.openFile(filePath, false);
        QVERIFY(ed != nullptr);
        const QByteArray raw = ed->document()->allBytes();
        const QByteArray selBytes = QByteArray("[SELECTED_CORE]");
        const int64_t pos = raw.indexOf(selBytes);
        ed->setByteSelection(pos, pos + selBytes.size());

        AiTemplate richTpl;
        richTpl.id = QStringLiteral("rich");
        richTpl.name = QStringLiteral("全字段模板");
        richTpl.userPromptTemplate = QStringLiteral(
            "SEL={{selection}}\nLINE={{current_line}}\nFILE={{filename}}\nCTX={{cursor_context}}");

        const AiRequestSnapshot snapNone = AiRequestBuilder::buildSelectionSnapshot(s, richTpl, *ed->document(), ExtraField::None);
        QVERIFY(snapNone.buildHumanPreview().contains(QStringLiteral("[SELECTED_CORE]")));
        QVERIFY(!snapNone.buildHumanPreview().contains(QStringLiteral("LINE_OUTSIDE_MARKER")));
        QVERIFY(!snapNone.buildHumanPreview().contains(QStringLiteral("entry_007.txt")));
        QVERIFY(!snapNone.buildHumanPreview().contains(QStringLiteral("CTX_BEFORE_MARKER")));

        const AiRequestSnapshot snapFile = AiRequestBuilder::buildSelectionSnapshot(s, richTpl, *ed->document(), ExtraField::Filename);
        QVERIFY(win.invokeSelectionTemplate(richTpl, false, ExtraField::Filename, &snapFile));
        QTRY_COMPARE_WITH_TIMEOUT(server.capturedCount(), 1, 2000);
        const QString body1 = QString::fromUtf8(server.capturedRequests().last().body);
        QVERIFY(body1.contains(QStringLiteral("[SELECTED_CORE]")));
        QVERIFY(body1.contains(QStringLiteral("entry_007.txt")));
        QVERIFY(!body1.contains(QStringLiteral("SECRET_DIR_PATH")));
        QVERIFY(!body1.contains(QStringLiteral("LINE_OUTSIDE_MARKER")));
        QVERIFY(!body1.contains(QStringLiteral("CTX_BEFORE_MARKER")));

        QVERIFY(!win.triggerManualInlineCompletion(false));
        QCOMPARE(server.capturedCount(), 1);

        const AiRequestSnapshot snapLine = AiRequestBuilder::buildSelectionSnapshot(s, richTpl, *ed->document(), ExtraField::CurrentLine);
        QVERIFY(win.invokeSelectionTemplate(richTpl, false, ExtraField::CurrentLine, &snapLine));
        QTRY_COMPARE_WITH_TIMEOUT(server.capturedCount(), 2, 2000);
        const QString body2 = QString::fromUtf8(server.capturedRequests().last().body);
        QVERIFY(body2.contains(QStringLiteral("LINE_OUTSIDE_MARKER")));
        QVERIFY(!body2.contains(QStringLiteral("entry_007.txt")));
        QVERIFY(!body2.contains(QStringLiteral("CTX_BEFORE_MARKER")));
    }

    // A08: Changing selection or endpoint after preview invalidates snapshot; local disconnect never falls back to cloud
    void test_A08_snapshot_invalidation_and_no_cloud_fallback() {
        MockAiServer localServer;
        QVERIFY(localServer.start());
        localServer.setMode(MockAiServer::Mode::DropImmediately);

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = localServer.endpointUrl();
        s.model = QStringLiteral("local-llm");
        win.setAiSettings(s);

        IEditorView* ed = win.currentView();
        ed->setInitialContent(QStringLiteral("第一段 第二段").toUtf8(), true);
        const int64_t seg1Len = QStringLiteral("第一段").toUtf8().size();
        ed->setByteSelection(0, seg1Len);

        const AiTemplate tpl = win.aiTemplates().first();
        const AiRequestSnapshot snap = AiRequestBuilder::buildSelectionSnapshot(s, tpl, *ed->document(), ExtraField::None);
        QVERIFY(AiRequestBuilder::isSnapshotValidForSend(snap, s, ed->document()));

        ed->setByteSelection(0, ed->document()->byteLength());
        QVERIFY(!AiRequestBuilder::isSnapshotValidForSend(snap, s, ed->document()));
        QVERIFY(!win.invokeSelectionTemplate(tpl, false, ExtraField::None, &snap));
        QCOMPARE(localServer.capturedCount(), 0);

        ed->setByteSelection(0, seg1Len);
        s.grantInlineContextAuthorization();
        QVERIFY(s.isInlineContextAuthorizationValid());
        s.endpointUrl = QStringLiteral("https://example-cloud-never-call.invalid/v1/chat/completions");
        QVERIFY(!AiRequestBuilder::isSnapshotValidForSend(snap, s, ed->document()));
        QVERIFY(!s.isInlineContextAuthorizationValid());

        s.endpointUrl = localServer.endpointUrl();
        win.setAiSettings(s);
        const AiRequestSnapshot localSnap = AiRequestBuilder::buildSelectionSnapshot(s, tpl, *ed->document(), ExtraField::None);
        QVERIFY(win.invokeSelectionTemplate(tpl, false, ExtraField::None, &localSnap));
        QTRY_VERIFY_WITH_TIMEOUT(localServer.capturedCount() >= 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(win.ensureAiSidebar()->currentProposal().has_value() &&
                                 win.ensureAiSidebar()->currentProposal()->failed, 2000);
        QCOMPARE(localSnap.endpointUrl, localServer.endpointUrl());
    }

    // D01: Untitled drafts auto-save immediately to temp dir, close without prompt, auto-restore, clean up on Save As
    void test_D01_untitled_draft_autosave_no_close_prompt_and_restore() {
        QTemporaryDir draftTempDir;
        QVERIFY(draftTempDir.isValid());
        QTemporaryDir saveTempDir;
        QVERIFY(saveTempDir.isValid());

        QString draft1Id;
        QString draft2Id;

        {
            MainWindow win1(false);
            win1.enableDraftAutoSave(draftTempDir.path());

            IEditorView* ed1 = win1.currentView();
            QVERIFY(ed1 != nullptr && ed1->document()->isUntitled());
            ed1->insertUtf8AtCaret(QStringLiteral("第一份未命名草稿：今日天气晴朗。").toUtf8());

            QTRY_VERIFY_WITH_TIMEOUT(!ed1->draftId().isEmpty() && ed1->isDraftSynced(), 1000);
            draft1Id = ed1->draftId();
            QVERIFY(QFileInfo::exists(DraftStore(draftTempDir.path()).draftFilePath(draft1Id)));

            IEditorView* ed2 = win1.createNewTab();
            ed2->insertUtf8AtCaret(QStringLiteral("第二份草稿\r\n保留换行与光标").toUtf8());
            ed2->setWordWrap(true);
            ed2->setByteSelection(6, 12);

            ed1->insertUtf8AtCaret(QStringLiteral("追加内容").toUtf8());
            win1.setCurrentTabIndex(1);

            QVERIFY(closeWindow(win1));

            draft2Id = ed2->draftId();
            QVERIFY(!draft2Id.isEmpty());
            QVERIFY(QFileInfo::exists(DraftStore(draftTempDir.path()).sessionFilePath()));
            QVERIFY(QFileInfo::exists(DraftStore(draftTempDir.path()).draftFilePath(draft2Id)));
        }

        {
            MainWindow win2(false);
            win2.enableDraftAutoSave(draftTempDir.path());
            const int restored = win2.restoreDraftSession();
            QCOMPARE(restored, 2);
            QCOMPARE(win2.tabCount(), 2);

            IEditorView* r1 = win2.viewAt(0);
            IEditorView* r2 = win2.viewAt(1);
            QVERIFY(r1 && r2);
            QCOMPARE(QString::fromUtf8(r1->document()->allBytes()), QStringLiteral("第一份未命名草稿：今日天气晴朗。追加内容"));
            QCOMPARE(QString::fromUtf8(r2->document()->allBytes()), QStringLiteral("第二份草稿\r\n保留换行与光标"));
            QVERIFY(r2->wordWrap());
            QCOMPARE(r2->document()->selection().startByte, 6);
            QCOMPARE(r2->document()->selection().endByte, 12);
            QCOMPARE(win2.currentView(), r2);

            const QString formalPath = QDir(saveTempDir.path()).filePath(QStringLiteral("正式文档.txt"));
            QVERIFY(saveAndWait(win2, [&]() { return win2.saveDocumentAs(r1, formalPath, false); }));
            QVERIFY(!r1->document()->isUntitled());
            QVERIFY(r1->draftId().isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(DraftStore(draftTempDir.path()).draftFilePath(draft1Id)), 3000);
            QVERIFY(QFileInfo::exists(DraftStore(draftTempDir.path()).draftFilePath(draft2Id)));

            QFile f(formalPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromUtf8(f.readAll()), QStringLiteral("第一份未命名草稿：今日天气晴朗。追加内容"));
        }

        {
            MainWindow win3(false);
            win3.enableDraftAutoSave(draftTempDir.path());
            const int restored = win3.restoreDraftSession();
            QCOMPARE(restored, 1);
            QCOMPARE(win3.tabCount(), 1);
            QCOMPARE(QString::fromUtf8(win3.currentView()->document()->allBytes()), QStringLiteral("第二份草稿\r\n保留换行与光标"));
        }
    }

    // E06 + Regression for Bug #1: openFile & restoreDraftSession preserve user tabWidth/useSpacesForTab!
    void test_E06_preferences_default_save_dir_and_open_preserves_indent() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("app_settings.json"));
        const QString customSaveDir = QDir(tempDir.path()).filePath(QStringLiteral("我的默认保存目录"));
        const QString customDraftDir = QDir(tempDir.path()).filePath(QStringLiteral("自定义草稿目录"));

        AppSettings orig;
        orig.defaultSaveDir = customSaveDir;
        orig.defaultNewFileEol = EolStyle::LF;
        orig.draftAutoSaveEnabled = true;
        orig.customDraftDir = customDraftDir;
        orig.fontFamily = QStringLiteral("Consolas");
        orig.fontSizePt = 13;
        orig.tabWidth = 2;
        orig.useSpacesForTab = false;
        orig.defaultWordWrap = true;
        orig.showLineNumbers = false;
        orig.highlightCurrentLine = false;
        orig.showToolbarLabels = true;

        QVERIFY(AppSettingsStore::save(orig, cfgPath));
        const AppSettings loaded = AppSettingsStore::load(cfgPath);
        QCOMPARE(loaded.defaultSaveDir, customSaveDir);
        QCOMPARE(loaded.defaultNewFileEol, EolStyle::LF);
        QCOMPARE(loaded.draftAutoSaveEnabled, true);
        QCOMPARE(loaded.customDraftDir, customDraftDir);
        QCOMPARE(loaded.fontFamily, QStringLiteral("Consolas"));
        QCOMPARE(loaded.fontSizePt, 13);
        QCOMPARE(loaded.tabWidth, 2);
        QCOMPARE(loaded.useSpacesForTab, false);
        QCOMPARE(loaded.defaultWordWrap, true);
        QCOMPARE(loaded.showLineNumbers, false);
        QCOMPARE(loaded.highlightCurrentLine, false);
        QCOMPARE(loaded.showToolbarLabels, true);

        MainWindow win(false);
        win.setAppSettings(loaded, false);

        IEditorView* newTab = win.createNewTab(QStringLiteral("测试词条"));
        auto* sciNew = dynamic_cast<ScintillaEditorView*>(newTab);
        QVERIFY(sciNew != nullptr);
        QCOMPARE(newTab->document()->encoding().eol, EolStyle::LF);
        QVERIFY(newTab->wordWrap());
        QCOMPARE(static_cast<int>(sciNew->send(SCI_GETTABWIDTH)), 2);
        QCOMPARE(static_cast<int>(sciNew->send(SCI_GETUSETABS)), 1);
        QCOMPARE(static_cast<int>(sciNew->send(SCI_GETMARGINWIDTHN, 0)), 0);

        // Regression check for Bug #1: opening a disk file must keep tabWidth=2 & useTabs=1!
        const QString diskFile = QDir(tempDir.path()).filePath(QStringLiteral("sample.txt"));
        { QFile f(diskFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("hello\nworld\n"); }
        IEditorView* opened = win.openFile(diskFile, false);
        auto* sciOpened = dynamic_cast<ScintillaEditorView*>(opened);
        QVERIFY(sciOpened != nullptr);
        QCOMPARE(static_cast<int>(sciOpened->send(SCI_GETTABWIDTH)), 2);
        QCOMPARE(static_cast<int>(sciOpened->send(SCI_GETUSETABS)), 1);

        const QString resolvedSavePath = win.resolveInitialSavePath(newTab);
        QCOMPARE(QFileInfo(resolvedSavePath).absolutePath(), QDir::cleanPath(customSaveDir));
        QCOMPARE(QFileInfo(resolvedSavePath).fileName(), QStringLiteral("测试词条.txt"));
        QVERIFY(QDir(customSaveDir).exists());

        newTab->insertUtf8AtCaret(QStringLiteral("写入自定义草稿目录").toUtf8());
        QVERIFY(flushDrafts(win));
        QVERIFY(!newTab->draftId().isEmpty());
        QVERIFY(QFileInfo::exists(DraftStore(customDraftDir).draftFilePath(newTab->draftId())));
    }

    // Regression: when draft flush fails (e.g. unwritable draft dir), closeEvent MUST NOT silently exit!
    void test_draft_flush_failure_blocks_silent_exit() {
        struct MockPrompt final : IUserInteraction {
            int warningCount = 0;
            int savePromptCount = 0;
            SavePromptChoice nextChoice = SavePromptChoice::Cancel;

            void showWarning(const QString&, const QString&) override { ++warningCount; }
            void showInfo(const QString&, const QString&) override {}
            bool askConfirm(const QString&, const QString&, bool) override { return false; }
            bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
            SavePromptChoice askSaveBeforeClose(const QString&, bool) override {
                ++savePromptCount;
                return nextChoice;
            }
            ExternalConflictChoice askExternalConflict(const QString&) override { return ExternalConflictChoice::Cancel; }
            QString askSaveFilePath(const QString&) override { return {}; }
            bool askEnableAiSettings(const QString&, const QString&) override { return false; }
            void openAiSettings() override {}
            std::optional<AiRequestSnapshot> askSelectionRequestPreview(
                const AiSettings&, const AiTemplate&, const IDocument&) override { return std::nullopt; }
        };

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        // Create a regular file so using it as a parent directory deterministically fails mkpath / CreateFileW
        const QString blockerFile = QDir(tempDir.path()).filePath(QStringLiteral("not_a_directory"));
        {
            QFile f(blockerFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("block");
        }
        const QString unwritableDraftDir = blockerFile + QStringLiteral("/nested_drafts");

        MainWindow win(false);
        MockPrompt prompt;
        win.setUserInteraction(&prompt);
        win.enableDraftAutoSave(unwritableDraftDir);

        IEditorView* ed = win.currentView();
        ed->insertUtf8AtCaret(QStringLiteral("重要临时笔记，绝不能静默丢失").toUtf8());
        QVERIFY(!flushDrafts(win));
        QVERIFY(!ed->isDraftSynced());

        // Attempt close with user choosing Cancel -> MUST reject closeEvent and warn user!
        prompt.nextChoice = SavePromptChoice::Cancel;
        {
            QVERIFY(!closeWindow(win));
            QVERIFY(prompt.warningCount >= 1);
            QCOMPARE(prompt.savePromptCount, 1);
        }

        // Only if user explicitly chooses Discard should close proceed
        prompt.nextChoice = SavePromptChoice::Discard;
        {
            QVERIFY(closeWindow(win));
            QCOMPARE(prompt.savePromptCount, 2);
        }
    }

    // Regression: switching AI endpoint disables Retry button in sidebar so new API key cannot leak to old endpoint
    void test_ai_endpoint_switch_disables_retry_button() {
        MockAiServer serverA;
        MockAiServer serverB;
        QVERIFY(serverA.start());
        QVERIFY(serverB.start());
        serverA.setMode(MockAiServer::Mode::DropImmediately);

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = serverA.endpointUrl();
        s.apiKey = QStringLiteral("sk-key-A");
        s.model = QStringLiteral("model-A");
        win.setAiSettings(s);

        IEditorView* ed = win.currentView();
        ed->setInitialContent(QStringLiteral("需要校对的文本").toUtf8(), true);
        ed->setByteSelection(0, ed->document()->byteLength());

        QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
        auto* sb = win.ensureAiSidebar();
        QTRY_VERIFY_WITH_TIMEOUT(sb->currentProposal().has_value() && sb->currentProposal()->failed, 2000);
        // Same endpoint -> Retry allowed
        QVERIFY(sb->isProposalRetryEnabled());

        // Switch endpoint to serverB with a brand-new API key -> Retry on old snapshot MUST be disabled!
        s.endpointUrl = serverB.endpointUrl();
        s.apiKey = QStringLiteral("sk-SECRET-KEY-B");
        win.setAiSettings(s);
        QVERIFY(!sb->isProposalRetryEnabled());
    }

    // Verify theme switching & CommandRegistry dynamic action enable/disable synchronization
    void test_theme_switching_and_command_registry_sync() {
        MainWindow win(false);
        auto* cmd = win.commandRegistry();
        QVERIFY(cmd->action(CommandId::EditUndo) != nullptr);
        QVERIFY(!cmd->action(CommandId::EditUndo)->isEnabled());
        QVERIFY(!cmd->action(CommandId::EditCopy)->isEnabled());

        IEditorView* v = win.currentView();
        v->insertUtf8AtCaret("hello");
        QVERIFY(cmd->action(CommandId::EditUndo)->isEnabled());

        v->setByteSelection(0, 5);
        QVERIFY(cmd->action(CommandId::EditCopy)->isEnabled());

        // Theme switch roundtrip (Light -> Dark -> Light)
        AppSettings s = win.appSettings();
        s.themeId = QStringLiteral("dark");
        win.setAppSettings(s, false);
        QCOMPARE(ThemeManager::instance().currentThemeId(), QStringLiteral("dark"));

        s.themeId = QStringLiteral("light");
        win.setAppSettings(s, false);
        QCOMPARE(ThemeManager::instance().currentThemeId(), QStringLiteral("light"));
    }

    // Regression: Exact user repro for Unicode Kelvin sign (K U+212A = 3 bytes) + ASCII k (1 byte)
    // Original: "Kk", Selection: "K", Find: "k" (ignore case), Replace: "x" -> MUST yield "xk", NEVER "xx"!
    void test_unicode_kelvin_selection_replace_all_and_replace_one() {
        const QString kelvinText = QStringLiteral("\u212Ak");
        const int64_t kelvinBytes = QStringLiteral("\u212A").toUtf8().size();
        QCOMPARE(kelvinBytes, 3);

        // 1) ScintillaDocument::replaceAll in selection
        {
            MainWindow win(false);
            IEditorView* ed = win.currentView();
            ed->setInitialContent(kelvinText.toUtf8(), true);
            ed->setByteSelection(0, kelvinBytes); // select only "K"

            SearchOptions opts;
            opts.matchCase = false;
            opts.scope.selectionOnly = true;
            const ReplaceAllResult r = ed->searchableDocument()->replaceAll(
                QStringLiteral("k"), QStringLiteral("x"), opts);
            QCOMPARE(r.replacedCount, 1);
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("xk"));
        }

        // 2) FindReplaceBar single replace in locked selection
        {
            MainWindow win(false);
            IEditorView* ed = win.currentView();
            ed->setInitialContent(kelvinText.toUtf8(), true);
            ed->setByteSelection(0, kelvinBytes); // select only "K"

            auto* bar = win.findReplaceBar();
            bar->openReplace();
            bar->setMatchCase(false);
            bar->setSelectionOnly(true);
            bar->setQueryText(QStringLiteral("k"));
            bar->setReplaceText(QStringLiteral("x"));

            bar->replaceOneAction();
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("xk"));
            // Second Replace One MUST NOT escape the locked scope to overwrite trailing 'k'!
            bar->replaceOneAction();
            QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("xk"));
        }
    }

    // Regression: Selection-only Replace One MUST NEVER overwrite matches outside locked scope after caret moves!
    void test_selection_only_replace_one_never_escapes_locked_scope() {
        MainWindow win(false);
        IEditorView* ed = win.currentView();
        ed->setInitialContent(QByteArray("foo bar foo baz foo"), true);
        // Lock selection strictly around the middle "foo" [8, 11)
        ed->setByteSelection(8, 11);

        auto* bar = win.findReplaceBar();
        bar->openReplace();
        bar->setMatchCase(true);
        bar->setSelectionOnly(true);
        bar->setQueryText(QStringLiteral("foo"));
        bar->setReplaceText(QStringLiteral("XXX"));

        // Move selection OUTSIDE locked scope onto the first "foo" [0, 3)
        ed->setByteSelection(0, 3);
        bar->replaceOneAction();
        // Outside "foo" MUST remain untouched!
        QCOMPARE(ed->document()->allBytes(), QByteArray("foo bar foo baz foo"));

        // Next Replace One operates on the match inside locked scope [8, 11)
        bar->replaceOneAction();
        QCOMPARE(ed->document()->allBytes(), QByteArray("foo bar XXX baz foo"));

        // Moving onto trailing outside "foo" [16, 19) and clicking Replace One again MUST still refuse
        ed->setByteSelection(16, 19);
        bar->replaceOneAction();
        QCOMPARE(ed->document()->allBytes(), QByteArray("foo bar XXX baz foo"));
    }

    // Regression: Stale / wrong-tab / truncated AI proposals MUST disable Insert-at-Caret,
    // and insertUtf8AtCaret must not destroy an active selection!
    void test_ai_stale_and_truncated_proposal_disables_insert_at_caret() {
        // Part A: finish_reason=length disables BOTH Replace Selection and Insert at Caret
        {
            MockAiServer server;
            QVERIFY(server.start());
            server.setMode(MockAiServer::Mode::FinishReasonLength);
            server.setReplyChunks({QStringLiteral("截断结果")});

            MainWindow win(false);
            AiSettings s = win.aiSettings();
            s.enabled = true;
            s.endpointUrl = server.endpointUrl();
            s.model = QStringLiteral("mock-trunc");
            win.setAiSettings(s);

            IEditorView* tab1 = win.currentView();
            tab1->setInitialContent(QStringLiteral("原始正文").toUtf8(), true);
            tab1->setByteSelection(0, tab1->document()->byteLength());

            QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
            auto* sb = win.ensureAiSidebar();
            QTRY_VERIFY_WITH_TIMEOUT(sb->currentProposal().has_value() && sb->currentProposal()->failed, 2000);
            QVERIFY(!sb->currentProposal()->complete);
            QVERIFY(!sb->isReplaceSelectionEnabled());
            QVERIFY(!sb->isInsertAtCaretEnabled());
        }

        // Part B: Switching to another tab disables BOTH Replace Selection and Insert at Caret,
        // and insertUtf8AtCaret preserves existing selection rather than overwriting it.
        {
            MockAiServer server;
            QVERIFY(server.start());
            server.setReplyChunks({QStringLiteral("改写完成")});

            MainWindow win(false);
            AiSettings s = win.aiSettings();
            s.enabled = true;
            s.endpointUrl = server.endpointUrl();
            s.model = QStringLiteral("mock-ok");
            win.setAiSettings(s);

            IEditorView* tab1 = win.currentView();
            tab1->setInitialContent(QStringLiteral("标签一内容").toUtf8(), true);
            tab1->setByteSelection(0, tab1->document()->byteLength());

            IEditorView* tab2 = win.createNewTab(QStringLiteral("标签二"), QByteArray("KEEP_SELECTED"), true);
            win.setCurrentTabIndex(0);

            QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
            auto* sb = win.ensureAiSidebar();
            QTRY_VERIFY_WITH_TIMEOUT(sb->currentProposal().has_value() && sb->currentProposal()->complete, 2000);
            QVERIFY(sb->isReplaceSelectionEnabled());
            QVERIFY(sb->isInsertAtCaretEnabled());

            // Switch to Tab 2 with selected text -> BOTH buttons MUST be disabled!
            win.setCurrentTabIndex(1);
            tab2->setByteSelection(0, tab2->document()->byteLength());
            QVERIFY(!sb->isReplaceSelectionEnabled());
            QVERIFY(!sb->isInsertAtCaretEnabled());

            // Verify insertUtf8AtCaret inserts at caret without deleting selected text
            tab2->insertUtf8AtCaret(QByteArray("_INS"));
            QCOMPARE(tab2->document()->allBytes(), QByteArray("KEEP_SELECTED_INS"));
        }
    }

    // Regression: Editing the Replace box in FindReplaceBar MUST NOT trigger full-document rescans!
    void test_find_replace_bar_replace_edit_does_not_rescan_large_doc() {
        MainWindow win(false);
        IEditorView* ed = win.currentView();
        QByteArray buf;
        const QByteArray line("0123456_KWD_123456\r\n"); // 20 bytes
        buf.reserve(line.size() * 60000); // 1.2 MB > 256 KB async threshold
        for (int i = 0; i < 60000; ++i) buf.append(line);
        ed->setInitialContent(buf, true);

        auto* bar = win.findReplaceBar();
        bar->openReplace();
        bar->setMatchCase(true);
        bar->setQueryText(QStringLiteral("KWD"));

        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isCountingInBackground() && bar->cachedMatchCount() == 60000, 3000);

        const uint64_t scansBefore = bar->matchScanDispatchCount();
        bar->setReplaceText(QStringLiteral("X"));
        bar->setReplaceText(QStringLiteral("XY"));
        bar->setReplaceText(QStringLiteral("XYZ"));
        QTest::qWait(80);
        QCOMPARE(bar->matchScanDispatchCount(), scansBefore);
        QCOMPARE(bar->cachedMatchCount(), 60000LL);
    }

    // Regression P0-01: Switching AI services MUST isolate API keys, chat history, previous selection,
    // revoke cursor-context authorization, and cancel in-flight requests to the old service!
    void test_P0_01_cross_service_ai_isolation_full_matrix() {
        MockAiServer serverA;
        MockAiServer serverB;
        MockAiServer serverC;
        QVERIFY(serverA.start());
        QVERIFY(serverB.start());
        QVERIFY(serverC.start());
        serverA.setReplyChunks({QStringLiteral("来自服务A的回答")});
        serverB.setReplyChunks({QStringLiteral("来自服务B的回答")});
        serverC.setReplyChunks({QStringLiteral("来自服务C的回答")});

        MainWindow win(false);
        IEditorView* ed = win.currentView();
        ed->setInitialContent(QStringLiteral("机密段落_SECRET_SELECTION_FOR_A_ONLY").toUtf8(), true);
        ed->setByteSelection(0, ed->document()->byteLength());

        // 1. Configure Service A with Key A and granted inline cursor-context authorization
        AiSettings sA = win.aiSettings();
        sA.enabled = true;
        sA.endpointUrl = serverA.endpointUrl();
        sA.apiKey = QStringLiteral("sk-SECRET-KEY-FOR-A");
        sA.model = QStringLiteral("model-A");
        sA.grantInlineContextAuthorization();
        win.setAiSettings(sA);
        QVERIFY(win.aiSettings().isInlineContextAuthorizationValid());

        auto* sb = win.ensureAiSidebar();
        sb->setActiveDocument(ed->document());
        sb->sendChatMessage(QStringLiteral("问服务A"), /*attachSelection=*/true);
        QTRY_COMPARE_WITH_TIMEOUT(serverA.capturedCount(), 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!sb->isBusy() && sb->chatHistory().size() == 2, 2000);

        const auto reqA = serverA.capturedRequests().last();
        QCOMPARE(reqA.headers.value(QStringLiteral("authorization")), QStringLiteral("Bearer sk-SECRET-KEY-FOR-A"));
        QVERIFY(QString::fromUtf8(reqA.body).contains(QStringLiteral("SECRET_SELECTION_FOR_A_ONLY")));

        // 2. Open AiSettingsDialog, change ONLY endpoint URL to B -> key MUST clear & inline auth MUST uncheck!
        AiSettingsDialog dlg(win.aiSettings());
        dlg.setEndpointUrl(serverB.endpointUrl());
        QCOMPARE(dlg.apiKeyText(), QString());
        QVERIFY(!dlg.isInlineAuthChecked());

        const AiSettings sBFromDlg = dlg.resultSettings();
        QVERIFY(!sBFromDlg.isInlineContextAuthorizationValid());
        win.setAiSettings(sBFromDlg);
        QVERIFY(!win.aiSettings().isInlineContextAuthorizationValid());
        QVERIFY(sb->chatHistory().isEmpty());

        // 3. Send new question to B with attachSelection=false -> B MUST NOT receive A's key, history, or selection!
        sb->sendChatMessage(QStringLiteral("问服务B"), /*attachSelection=*/false);
        QTRY_COMPARE_WITH_TIMEOUT(serverB.capturedCount(), 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!sb->isBusy(), 2000);

        const auto reqB1 = serverB.capturedRequests().last();
        QVERIFY(!reqB1.headers.contains(QStringLiteral("authorization")));
        const QString bodyB1 = QString::fromUtf8(reqB1.body);
        QVERIFY(!bodyB1.contains(QStringLiteral("问服务A")));
        QVERIFY(!bodyB1.contains(QStringLiteral("来自服务A的回答")));
        QVERIFY(!bodyB1.contains(QStringLiteral("SECRET_SELECTION_FOR_A_ONLY")));

        // 4. Configure independent Key B and send again without selection -> B gets ONLY Key B, still no A history/selection
        AiSettings sBKey = win.aiSettings();
        sBKey.apiKey = QStringLiteral("sk-SECRET-KEY-FOR-B");
        win.setAiSettings(sBKey);
        sb->sendChatMessage(QStringLiteral("服务B第二问"), /*attachSelection=*/false);
        QTRY_COMPARE_WITH_TIMEOUT(serverB.capturedCount(), 2, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!sb->isBusy(), 2000);
        const auto reqB2 = serverB.capturedRequests().last();
        QCOMPARE(reqB2.headers.value(QStringLiteral("authorization")), QStringLiteral("Bearer sk-SECRET-KEY-FOR-B"));
        QVERIFY(!QString::fromUtf8(reqB2.body).contains(QStringLiteral("SECRET_SELECTION_FOR_A_ONLY")));

        // 5. Programmatically change ONLY endpointUrl to C without touching s.apiKey -> C MUST NOT receive B's key!
        AiSettings sOnlyUrlC = win.aiSettings();
        sOnlyUrlC.endpointUrl = serverC.endpointUrl();
        win.setAiSettings(sOnlyUrlC);
        sb->sendChatMessage(QStringLiteral("问服务C"), /*attachSelection=*/false);
        QTRY_COMPARE_WITH_TIMEOUT(serverC.capturedCount(), 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(!sb->isBusy(), 2000);
        QVERIFY(!serverC.capturedRequests().last().headers.contains(QStringLiteral("authorization")));

        // 6. Active in-flight request to A is cancelled immediately when switching endpoint to B
        serverA.setMode(MockAiServer::Mode::HangTimeout);
        AiSettings backToA = win.aiSettings();
        backToA.endpointUrl = serverA.endpointUrl();
        win.setAiSettings(backToA);
        sb->sendChatMessage(QStringLiteral("挂起中的A请求"), false);
        QTRY_VERIFY_WITH_TIMEOUT(sb->isBusy(), 2000);

        AiSettings switchOutToB = win.aiSettings();
        switchOutToB.endpointUrl = serverB.endpointUrl();
        win.setAiSettings(switchOutToB);
        QVERIFY(!sb->isBusy());
    }

    // Regression: HTTP 200 SSE {"error": {"message": "service failed"}} + [DONE] MUST fail and NEVER allow empty replace!
    void test_http200_sse_error_disables_replace_and_protects_text() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setMode(MockAiServer::Mode::Http200SseError);

        MainWindow win(false);
        AiSettings s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-sse-err");
        win.setAiSettings(s);

        IEditorView* ed = win.currentView();
        ed->setInitialContent(QStringLiteral("珍贵原文绝不可被空结果删除").toUtf8(), true);
        ed->setByteSelection(0, ed->document()->byteLength());

        QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
        auto* sb = win.ensureAiSidebar();
        QTRY_VERIFY_WITH_TIMEOUT(sb->currentProposal().has_value() && sb->currentProposal()->failed, 2000);
        QVERIFY(!sb->currentProposal()->complete);
        QVERIFY(sb->currentProposal()->errorMessage.contains(QStringLiteral("service failed")));
        QVERIFY(!sb->isReplaceSelectionEnabled());
        QVERIFY(!sb->isInsertAtCaretEnabled());
        QCOMPARE(QString::fromUtf8(ed->document()->allBytes()), QStringLiteral("珍贵原文绝不可被空结果删除"));
    }

    // Regression: Saving an untitled draft directly onto its OWN temporary draft file path MUST preserve the file!
    void test_draft_save_as_own_draft_path_preserves_target_file() {
        QTemporaryDir draftDir;
        QVERIFY(draftDir.isValid());

        MainWindow win(false);
        win.enableDraftAutoSave(draftDir.path());
        IEditorView* ed = win.currentView();
        ed->insertUtf8AtCaret(QStringLiteral("另存为自身草稿路径的正文内容").toUtf8());
        QVERIFY(flushDrafts(win));

        const QString draftId = ed->draftId();
        QVERIFY(!draftId.isEmpty());
        const QString ownDraftPath = DraftStore(draftDir.path()).draftFilePath(draftId);
        QVERIFY(QFileInfo::exists(ownDraftPath));

        const bool ok = saveAndWait(win, [&]() { return win.saveDocumentAs(ed, ownDraftPath, false); });
        QVERIFY(ok);
        QVERIFY(QFileInfo::exists(ownDraftPath));
        QFile f(ownDraftPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(f.readAll()), QStringLiteral("另存为自身草稿路径的正文内容"));
    }

    // Regression: two live windows sharing a draft dir stay isolated, and manifest write failure never fakes isDraftSynced
    void test_draft_two_windows_isolation_and_manifest_failure_sync_state() {
        QTemporaryDir draftDir;
        QVERIFY(draftDir.isValid());

        // Part A: Two live MainWindow instances sharing draftDir
        {
            MainWindow win1(false);
            win1.enableDraftAutoSave(draftDir.path());
            IEditorView* ed1 = win1.currentView();
            ed1->insertUtf8AtCaret(QStringLiteral("窗口1的未命名草稿").toUtf8());
            QVERIFY(flushDrafts(win1));
            const QString id1 = ed1->draftId();
            QVERIFY(QFileInfo::exists(DraftStore(draftDir.path()).draftFilePath(id1)));

            MainWindow win2(false);
            win2.enableDraftAutoSave(draftDir.path());
            // win2 MUST NOT double-restore win1's actively owned draft!
            QCOMPARE(win2.restoreDraftSession(), 0);
            IEditorView* ed2 = win2.currentView();
            ed2->insertUtf8AtCaret(QStringLiteral("窗口2临时内容").toUtf8());
            QVERIFY(flushDrafts(win2));
            // Clearing win2's draft MUST NOT delete win1's draft!
            ed2->setInitialContent(QByteArray(), true);
            QVERIFY(flushDrafts(win2));
            QVERIFY(QFileInfo::exists(DraftStore(draftDir.path()).draftFilePath(id1)));
        }

        // Part B: Draft file write succeeds, but session manifest save fails -> isDraftSynced MUST stay false!
        QTemporaryDir blockedManifestDir;
        QVERIFY(blockedManifestDir.isValid());
        // Create a directory with the exact manifest filename so manifest save deterministically fails
        const QString manifestPath = DraftStore(blockedManifestDir.path()).sessionFilePath();
        QVERIFY(QDir().mkpath(manifestPath));

        MainWindow winFail(false);
        winFail.enableDraftAutoSave(blockedManifestDir.path());
        IEditorView* edFail = winFail.currentView();
        edFail->insertUtf8AtCaret(QStringLiteral("清单写入失败时不得显示已同步").toUtf8());
        QVERIFY(!flushDrafts(winFail));
        QVERIFY(!edFail->isDraftSynced());
    }

    // Regression: Exact user repro — closing and reopening Replace bar with "Selection Only" MUST capture new selection!
    void test_find_replace_bar_reopen_replace_captures_new_selection() {
        MainWindow win(false);
        IEditorView* ed = win.currentView();
        ed->setInitialContent(QByteArray("a b a"), true);

        auto* bar = win.findReplaceBar();
        // 1-2. Select first 'a', open Replace bar, enable "Selection Only"
        ed->setByteSelection(0, 1);
        bar->openReplace(QStringLiteral("a"));
        bar->setSelectionOnly(true);
        // 3. Close Replace bar
        bar->hide();
        // 4. Select last 'a', reopen Replace bar (Ctrl+H flow)
        ed->setByteSelection(4, 5);
        bar->openReplace(QStringLiteral("a"));
        // 5. Replace all 'a' -> 'Z'
        bar->setReplaceText(QStringLiteral("Z"));
        bar->replaceAllAction();

        QCOMPARE(ed->document()->allBytes(), QByteArray("a b Z"));
    }

    void test_redirect_never_forwards_selection_or_credentials() {
        MockAiServer source, dest;
        QVERIFY(source.start() && dest.start());
        source.setRawResponse("HTTP/1.1 307 Temporary Redirect\r\nLocation: " + dest.endpointUrl().toUtf8() +
                              "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        MainWindow win(false);
        AiSettings s;
        s.enabled = true;
        s.endpointUrl = source.endpointUrl();
        s.apiKey = QStringLiteral("local-test-value");
        win.setAiSettings(s);
        auto* view = win.currentView();
        view->setInitialContent("local-only", true);
        view->setByteSelection(0, 10);
        auto* chat = win.ensureAiSidebar()->findChild<AiChatPane*>();
        QVERIFY(chat);
        chat->sendChatMessage(QStringLiteral("整理"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!chat->isBusy(), 2000);
        QCOMPARE(source.capturedCount(), 1);
        QVERIFY(source.capturedRequests().first().body.contains("local-only"));
        QCOMPARE(dest.capturedCount(), 0);
        QVERIFY(win.ensureAiSidebar()->chatHistory().isEmpty());
        s.endpointUrl = dest.endpointUrl();
        win.setAiSettings(s);
        // 保留原选区，只通过输入框和发送按钮操作，避免辅助方法自动重置复选框。
        auto* input = chat->findChild<QPlainTextEdit*>();
        QVERIFY(input);
        input->setPlainText(QStringLiteral("下一问"));
        QVERIFY(QMetaObject::invokeMethod(chat, "onSendClicked"));
        QTRY_VERIFY_WITH_TIMEOUT(!chat->isBusy(), 2000);
        QCOMPARE(dest.capturedCount(), 1);
        QVERIFY(!dest.capturedRequests().first().body.contains("local-only"));
        QVERIFY(!dest.capturedRequests().first().headers.contains(QStringLiteral("authorization")));
        chat->sendChatMessage(QStringLiteral("选区问题"), true);
        QTRY_VERIFY_WITH_TIMEOUT(!chat->isBusy(), 2000);
        view->setByteSelection(1, 2);
        QVERIFY(!chat->isRetryEnabled());
        QVERIFY(QMetaObject::invokeMethod(chat, "onRetryClicked"));
        QVERIFY(!chat->isBusy());
        QCOMPARE(dest.capturedCount(), 2);
    }

    void test_ai_response_integrity_and_json_fallback() {
        MockAiServer server;
        QVERIFY(server.start());
        MainWindow win(false);
        auto s = win.aiSettings();
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        win.setAiSettings(s);
        auto* v = win.currentView();
        v->setInitialContent("intact", true);
        v->setByteSelection(0, 6);
        auto* sb = win.ensureAiSidebar();
        const QByteArray stream = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
        const QByteArray first = "data: {\"choices\":[{\"delta\":{\"content\":\"part\"}}]}\n\n";
        const QByteArray end = "data: [DONE]\n\n";
        const QList<QByteArray> frames = {
            stream + first + "data: {\"choices\":[\n\n" + end,
            stream + "data: {\"choices\":[{\"delta\":{\"content\":\"   \"}}]}\n\n" + end,
            stream + first + "data: {\"choices\":[{}]}\n\n" + end,
            stream + first + "data: {\"choices\":[],\"usage\":{\"total_tokens\":8}}\n\n" + end,
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
            "{\n\"choices\":[{\"message\":{\"content\":\"完整\"},\"finish_reason\":\"stop\"}]}\n"
        };
        for (int i = 0; i < frames.size(); ++i) {
            server.setRawResponse(frames.at(i));
            QVERIFY(win.invokeSelectionTemplate(win.aiTemplates().first(), false));
            QTRY_VERIFY_WITH_TIMEOUT(!sb->isBusy(), 2000);
            QCOMPARE(sb->isReplaceSelectionEnabled(), i >= 3);
            QCOMPARE(sb->isInsertAtCaretEnabled(), i >= 3);
            QCOMPARE(v->document()->allBytes(), QByteArray("intact"));
        }
        QCOMPARE(sb->currentProposal()->suggestedText, QStringLiteral("完整"));
    }

    void test_draft_toggle_keeps_exclusive_owner_and_save_as_releases() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow first(false);
        AppSettings s = first.appSettings();
        s.customDraftDir = dir.path();
        first.setAppSettings(s);
        auto* v = first.currentView();
        v->insertUtf8AtCaret("note");
        QVERIFY(flushDrafts(first));
        const QString id = v->draftId();
        s.draftAutoSaveEnabled = false;
        first.setAppSettings(s);
        MainWindow second(false);
        second.enableDraftAutoSave(dir.path());
        QCOMPARE(second.restoreDraftSession(), 0);
        v->insertUtf8AtCaret("-change");
        s.draftAutoSaveEnabled = true;
        first.setAppSettings(s);
        QCOMPARE(v->draftId(), id);
        QCOMPARE(second.restoreDraftSession(), 0);
        QVERIFY(saveAndWait(first, [&]() { return first.saveDocumentAs(v, dir.filePath("saved.txt"), false); }));
        DraftStore reader(dir.path());
        QTRY_VERIFY_WITH_TIMEOUT(reader.loadSession().drafts.isEmpty(), 3000);
        QVERIFY(!QFileInfo::exists(reader.draftFilePath(id)));
        QFile saved(dir.filePath("saved.txt"));
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), QByteArray("note-change"));
    }

    void test_draft_save_as_own_path_survives_manifest_retry() {
#ifdef _WIN32
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow win(false);
        win.enableDraftAutoSave(dir.path());
        auto* view = win.currentView();
        view->insertUtf8AtCaret("draft");
        QVERIFY(flushDrafts(win));
        DraftStore store(dir.path());
        const QString path = store.draftFilePath(view->draftId());
        view->insertUtf8AtCaret(" saved");
        HANDLE lock = CreateFileW(store.sessionFilePath().toStdWString().c_str(), GENERIC_READ,
                                  FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(lock != INVALID_HANDLE_VALUE);
        const bool saved = saveAndWait(win, [&]() { return win.saveDocumentAs(view, path, false); });
        CloseHandle(lock);
        QVERIFY(saved);
        QVERIFY(flushDrafts(win));
        QVERIFY(store.loadSession().drafts.isEmpty());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("draft saved"));
#else
        QSKIP("需要 Windows 文件共享锁");
#endif
    }

    void test_draft_restore_requires_manifest_commit_and_retries_locked_files() {
#ifdef _WIN32
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString id = DraftStore::generateDraftId();
        DraftStore reader(dir.path());
        {
            DraftStore seed(dir.path());
            QVERIFY(seed.saveDraftContent(id, "keep this"));
            DraftSession s;
            s.drafts.push_back({id, QStringLiteral("未命名")});
            QVERIFY(seed.saveSession(s));
        }
        const auto lock = [](const QString& path, DWORD share) {
            return CreateFileW(path.toStdWString().c_str(), GENERIC_READ, share, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        };
        HANDLE manifest = lock(reader.sessionFilePath(), FILE_SHARE_READ);
        QVERIFY(manifest != INVALID_HANDLE_VALUE);
        MainWindow w(false), other(false);
        w.enableDraftAutoSave(dir.path());
        other.enableDraftAutoSave(dir.path());
        QSignalSpy retry(w.draftController(), &DraftSessionController::recoveryPending);
        const int n1 = w.restoreDraftSession();
        const int n2 = other.restoreDraftSession();
        CloseHandle(manifest);
        QCOMPARE(n1, 0);
        QCOMPARE(n2, 0);
        QVERIFY(!retry.isEmpty() && retry.last().first().toBool());
        HANDLE draft = lock(reader.draftFilePath(id), 0);
        QVERIFY(draft != INVALID_HANDLE_VALUE);
        const int n3 = w.restoreDraftSession();
        CloseHandle(draft);
        QCOMPARE(n3, 0);
        QVERIFY(w.currentView());
        QVERIFY(flushDrafts(w));
        QCOMPARE(reader.loadSession().drafts.size(), 1);
        QCOMPARE(other.restoreDraftSession(), 0);
        QCOMPARE(w.restoreDraftSession(), 1);
        QCOMPARE(w.currentView()->document()->allBytes(), QByteArray("keep this"));
        QVERIFY(!retry.last().first().toBool());
        QCOMPARE(w.restoreDraftSession(), 0);
        QCOMPARE(w.tabCount(), 1);
#else
        QSKIP("需要 Windows 文件共享锁");
#endif
    }

    void test_find_range_and_counts_follow_document_edits() {
        MainWindow win(false);
        auto* ed = win.currentView();
        auto* bar = win.findReplaceBar();
        ed->setInitialContent("a b a", true);
        ed->setByteSelection(4, 5);
        bar->openReplace("a");
        bar->setSelectionOnly(true);
        bar->setReplaceText("Z");
        ed->setByteSelection(0, 0);
        ed->insertUtf8AtCaret("xxxx");
        bar->replaceAllAction();
        QCOMPARE(ed->document()->allBytes(), QByteArray("xxxxa b Z"));
        ed->document()->undo();
        bar->setSelectionOnly(false);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 2000);
        ed->setByteSelection(0, 0);
        ed->insertUtf8AtCaret("a ");
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        const auto scans = bar->matchScanDispatchCount();
        bar->setReplaceText("Y");
        QCOMPARE(bar->matchScanDispatchCount(), scans);
        ed->setInitialContent(QByteArray("a\n").repeated(200000), true);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 200000LL, 3000);
        ed->setByteSelection(0, 0);
        ed->insertUtf8AtCaret("a ");
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 200001LL, 3000);
    }

    void test_background_open_cancel_deduplicate_and_keep_new_input() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("词典.txt"));
        const QByteArray rows = QStringLiteral("汉字词义𠀀\r\n").toUtf8().repeated(220000);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("\xef\xbb\xbf", 3), 3);
        QCOMPARE(file.write(rows), rows.size());
        file.close();
        MainWindow win(false);
        auto* original = win.currentView();
        win.requestOpenFile(path, false);
        QVERIFY(win.isOpeningFile());
        win.cancelFileOpen();
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 2000);
        QCOMPARE(win.currentView(), original);
        QCOMPARE(win.tabCount(), 1);
        win.requestOpenFile(path, false);
        win.requestOpenFile(path, false);
        original->insertUtf8AtCaret("keep typing");
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 5000);
        QCOMPARE(win.tabCount(), 2);
        QCOMPARE(original->document()->allBytes(), QByteArray("keep typing"));
        auto* loaded = win.currentView();
        QVERIFY(loaded != original);
        QVERIFY(loaded->document()->encoding().hasBom);
        QCOMPARE(loaded->document()->allBytes(), rows);
        QVERIFY(!loaded->document()->isModified());
        loaded->insertUtf8AtCaret("changed");
        QVERIFY(loaded->document()->canUndo());
        loaded->document()->undo();
        QCOMPARE(loaded->document()->allBytes(), rows);

        QFile invalid(dir.filePath("invalid.bin"));
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        QCOMPARE(invalid.write("x\0y", 3), 3);
        invalid.close();
        win.requestOpenFile(invalid.fileName(), false);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 2000);
        QCOMPARE(win.tabCount(), 2);
        QCOMPARE(win.currentView(), loaded);
    }

    void test_bulk_replace_cancellation_and_stale_snapshot() {
        MainWindow win(false);
        auto* view = win.currentView();
        const QByteArray text = QByteArray("test example\n").repeated(300000);
        view->setInitialContent(text, true);
        view->setByteSelection(0, 0);
        auto* bar = win.findReplaceBar();
        bar->openReplace("test");
        bar->setReplaceText("changed");
        bar->replaceAllAction();
        QVERIFY(bar->isReplacing());
        bar->cancelReplacement();
        QVERIFY(!bar->isReplacing());
        QCOMPARE(view->document()->allBytes(), text);
        bar->replaceAllAction();
        view->insertUtf8AtCaret("first");
        QVERIFY(!bar->isReplacing());
        QTest::qWait(120);
        QCOMPARE(view->document()->allBytes(), QByteArray("first") + text);
        bar->replaceAllAction();
        win.createNewTab({}, "other", true);
        QVERIFY(!bar->isReplacing());
        QCOMPARE(win.currentView()->document()->allBytes(), QByteArray("other"));
        QCOMPARE(view->document()->allBytes(), QByteArray("first") + text);
    }

    void test_bulk_cancel_before_writing_keeps_previous_redo() {
        MainWindow win(false);
        auto* view = win.currentView();
        auto* doc = view->document();
        view->insertUtf8AtCaret("abc");
        doc->undo();
        QVERIFY(doc->canRedo());
        auto* search = view->searchableDocument();
        QVERIFY(search->beginReplacement(doc->contentVersion()));
        search->finishReplacement(false, {});
        QVERIFY(doc->canRedo());
        doc->redo();
        QCOMPARE(doc->allBytes(), QByteArray("abc"));
    }

    void test_bulk_cancellation_in_slices_preserves_earlier_edits() {
        MainWindow win(false);
        auto* view = win.currentView();
        auto* doc = view->document();
        auto* search = view->searchableDocument();
        view->setInitialContent(QByteArray(100, 'x'), true);
        view->insertUtf8AtCaret("a");
        const auto original = doc->allBytes();
        const auto version = doc->contentVersion();
        for (bool interrupt : {false, true}) {
            QVERIFY(search->beginReplacement(version));
            for (int i = 0; i < 50; ++i) {
                QVERIFY(search->applyReplacementBlock(1, 2, i % 2 ? "abc" : ""));
            }
            QVERIFY(!search->rollbackReplacementSlice());
            QVERIFY(doc->isReadOnly());
            QVERIFY(doc->isApplyingReplacement());
            QVERIFY(!win.saveCurrentDocument(false));
            if (!interrupt) {
                int steps = 0;
                while (!search->rollbackReplacementSlice()) QVERIFY(++steps <= 50);
            }
            search->finishReplacement(false, {});
            QCOMPARE(doc->allBytes(), original);
            QCOMPARE(doc->contentVersion(), version);
            QVERIFY(!doc->canRedo());
            QVERIFY(!doc->isReadOnly());
        }
        doc->undo();
        QCOMPARE(doc->allBytes(), QByteArray(100, 'x'));
    }

    void test_bulk_rollback_cannot_redo_partial_edit() {
        MainWindow win(false);
        auto* view = win.currentView();
        auto* doc = view->document();
        view->setInitialContent("abc", true);
        view->setByteSelection(3, 3);
        view->insertUtf8AtCaret("123");
        auto* search = view->searchableDocument();
        QVERIFY(search->beginReplacement(doc->contentVersion()));
        QVERIFY(search->applyReplacementBlock(0, 1, "XYZ"));
        QVERIFY(search->applyReplacementBlock(3, 4, ""));
        search->finishReplacement(false, {});
        QCOMPARE(doc->allBytes(), QByteArray("abc123"));
        QVERIFY(!doc->canRedo());
        doc->undo();
        QCOMPARE(doc->allBytes(), QByteArray("abc"));
        doc->redo();
        QCOMPARE(doc->allBytes(), QByteArray("abc123"));
        QVERIFY(!doc->canRedo());
    }

    void test_bulk_replace_unicode_scope_undo_redo_and_delete() {
        MainWindow win(false);
        auto* view = win.currentView();
        auto* bar = win.findReplaceBar();
        const QByteArray block = QStringLiteral("Kk汉字\r\n").toUtf8().repeated(50000);
        const QByteArray initial = "k" + block + "k";
        view->setInitialContent(initial, true);
        view->setByteSelection(1, 1 + block.size());
        bar->openReplace("k");
        bar->setSelectionOnly(true);
        bar->setReplaceText("XYZ");
        bar->replaceAllAction();
        QVERIFY(bar->isReplacing());
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing(), 5000);
        QCOMPARE(bar->lastReplacementCount(), 100000LL);
        const auto changed = "k" + QStringLiteral("XYZXYZ汉字\r\n").toUtf8().repeated(50000) + "k";
        QCOMPARE(view->document()->allBytes(), changed);
        QVERIFY(!view->document()->isReadOnly());
        QCOMPARE(view->document()->selection().endByte, changed.size() - 1);
        view->document()->undo();
        QCOMPARE(view->document()->allBytes(), initial);
        view->document()->redo();
        QCOMPARE(view->document()->allBytes(), changed);
        bar->setSelectionOnly(false);
        bar->setQueryText("XYZ");
        bar->setReplaceText("");
        bar->replaceAllAction();
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing(), 5000);
        QCOMPARE(view->document()->allBytes(), "k" + QStringLiteral("汉字\r\n").toUtf8().repeated(50000) + "k");
        view->document()->undo();
        QCOMPARE(view->document()->allBytes(), changed);
    }

};

} // namespace litetext
