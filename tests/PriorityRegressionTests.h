#pragma once

#include "app/DocumentManager.h"
#include "core/text/AsyncMatchCounter.h"
#include "core/text/GraphemeUtils.h"
#include "core/text/LiteralMatcher.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QToolBar>
#include <QUrl>
#include <QWindow>
#include <QtTest/QtTest>

namespace litetext {

class PriorityRegressionTests : public QObject {
    Q_OBJECT
private:
    static QByteArray readFile(const QString& path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return {};
        return file.readAll();
    }
    static bool writeFile(const QString& path, const QByteArray& bytes) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
    }

private slots:
    void test_literal_unicode_ranges_agree_with_scintilla() {
        const QStringList queries{QStringLiteral("ss"), QStringLiteral("ß"), QStringLiteral("s"),
            QStringLiteral("ffi"), QStringLiteral("ff"), QStringLiteral("İ"), QStringLiteral("i\u0307"),
            QStringLiteral("k"), QStringLiteral("σ"), QString::fromUcs4(U"𐐨"), QStringLiteral("中")};
        const auto sample = QStringLiteral("Straße STRASSE s ß ﬃ ffi ff İ i\u0307 K K Σ σ ς 𐐀𐐨 中\r\n").toUtf8();
        ScintillaEditorView view;
        for (const auto& query : queries) {
            for (bool matchCase : {false, true}) {
                for (int repeats : {1, 9000}) {
                    const auto text = sample.repeated(repeats);
                    view.setInitialContent(text, true);
                    const auto needle = query.toUtf8();
                    QVector<QPair<int64_t, int64_t>> expected;
                    view.send(SCI_SETSEARCHFLAGS, matchCase ? SCFIND_MATCHCASE : 0);
                    int64_t pos = 0;
                    while (pos < text.size()) {
                        view.send(SCI_SETTARGETSTART, static_cast<uptr_t>(pos));
                        view.send(SCI_SETTARGETEND, static_cast<uptr_t>(text.size()));
                        const auto start = view.send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                            reinterpret_cast<sptr_t>(needle.constData()));
                        if (start < 0) break;
                        pos = view.send(SCI_GETTARGETEND);
                        expected.push_back({start, pos});
                    }
                    QVector<QPair<int64_t, int64_t>> actual;
                    QVERIFY(scanLiteralMatches(text, needle, matchCase, [&](int64_t start, int64_t end) {
                        actual.push_back({start, end});
                        return true;
                    }));
                    QVERIFY2(actual == expected, qPrintable(QStringLiteral("查询=%1，大小写=%2，重复=%3").arg(query).arg(matchCase).arg(repeats)));
                }
            }
        }
    }

    void test_large_unicode_replacement_uses_original_byte_ranges() {
        ScintillaEditorView view;
        const auto initial = QStringLiteral("ß ss ﬃ ffi İ i\u0307\r\n").toUtf8().repeated(14000);
        view.setInitialContent(initial, true);
        FindReplaceBar bar;
        bar.setTargetView(&view);
        bar.setMatchCase(false);
        bar.openReplace(QStringLiteral("ss"));
        bar.setReplaceText(QStringLiteral("替"));
        bar.replaceAllAction();
        QTRY_VERIFY_WITH_TIMEOUT(!bar.isReplacing(), 10000);
        QCOMPARE(bar.lastReplacementCount(), 28000);
        QCOMPARE(view.document()->allBytes(), QStringLiteral("替 替 ﬃ ffi İ i\u0307\r\n").toUtf8().repeated(14000));
        view.document()->undo();
        QCOMPARE(view.document()->allBytes(), initial);
    }

    void test_superseded_pending_search_releases_snapshot_and_long_prefix_cancels() {
        AsyncMatchCounter counter;
        QSignalSpy done(&counter, &AsyncMatchCounter::countFinished);
        MatchCountRequest slow;
        slow.haystack = QByteArray(32 * 1024 * 1024, 'a');
        slow.query = QString(20000, QLatin1Char('a')) + QLatin1Char('b');
        counter.startCount(std::move(slow));
        QByteArray retired("这份待执行快照应立即释放");
        MatchCountRequest pending;
        pending.haystack = retired;
        pending.query = QStringLiteral("旧");
        counter.startCount(std::move(pending));
        QVERIFY(!retired.isDetached());
        MatchCountRequest latest;
        latest.haystack = "latest latest";
        latest.query = QStringLiteral("latest");
        QElapsedTimer latency;
        latency.start();
        const auto id = counter.startCount(std::move(latest));
        QVERIFY(retired.isDetached());
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 1000);
        const auto result = done[0][0].value<MatchCountResult>();
        QCOMPARE(result.jobId, id);
        QCOMPARE(result.totalMatches, 2);
        QVERIFY2(latency.elapsed() < 200, "长公共前缀的旧任务应及时响应取消");
    }

    void test_large_selection_and_long_line_metrics_are_exact_and_discard_stale_results() {
        MainWindow window(false);
        auto* view = window.currentView();
        const auto line = QStringLiteral("中😀e\u0301👩‍💻🇨🇳\r\n").toUtf8();
        const auto text = line.repeated(100000);
        view->setInitialContent(text, true);
        view->setByteSelection(0, text.size());
        QCOMPARE(view->document()->selection().selectedGraphemes, -1);
        bool pendingLabel = false;
        for (const auto* label : window.findChildren<QLabel*>()) pendingLabel |= label->text().contains(QStringLiteral("字符数正在统计"));
        QVERIFY(pendingLabel);
        const auto expected = GraphemeUtils::countGraphemes(line) * 100000;
        QTRY_COMPARE_WITH_TIMEOUT(view->document()->selection().selectedGraphemes, expected, 10000);
        view->setByteSelection(0, text.size() - line.size());
        view->document()->selection();
        QCoreApplication::processEvents();
        view->setByteSelection(0, 3);
        QTest::qWait(100);
        QCOMPARE(view->document()->selection().selectedGraphemes, 1);

        const auto longLine = QString(300000, QChar(u'中')).toUtf8();
        view->setInitialContent(longLine, true);
        view->setByteSelection(longLine.size(), longLine.size());
        QTRY_COMPARE_WITH_TIMEOUT(view->document()->selection().graphemeColumn, 300000, 5000);
    }

    void test_async_save_preserves_bom_new_edits_and_target_identity() {
        QTemporaryDir directory;
        const auto path = directory.filePath(QStringLiteral("正文.txt"));
        const QByteArray bom("\xEF\xBB\xBF", 3);
        QVERIFY(writeFile(path, bom + "old"));
        MainWindow window(false);
        auto* view = window.openFile(path, false);
        QVERIFY(view);
        const auto snapshotBytes = QStringLiteral("保存的正文\r\n").toUtf8();
        QVERIFY(view->document()->replaceRange(0, 3, snapshotBytes, view->document()->contentVersion()));
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto offThread = std::make_shared<std::atomic<bool>>(false);
        auto unblock = qScopeGuard([release]() { release->release(); });
        QVERIFY(window.documentManager()->setSaveWriter([entered, release, offThread](const SaveSnapshot& snapshot) {
            offThread->store(QThread::currentThread() != QCoreApplication::instance()->thread());
            entered->release();
            release->acquire();
            return SaveController::writeSnapshot(snapshot);
        }));
        QSignalSpy saved(window.documentManager(), &DocumentManager::saveFinished);
        QVERIFY(window.saveCurrentDocument(false));
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 3000);
        QVERIFY(offThread->load());
        bool heartbeat = false;
        QTimer::singleShot(0, &window, [&heartbeat]() { heartbeat = true; });
        view->setByteSelection(snapshotBytes.size(), snapshotBytes.size());
        view->insertUtf8AtCaret("later");
        window.createNewTab();
        QTRY_VERIFY_WITH_TIMEOUT(heartbeat, 1000);
        QCOMPARE(readFile(path), bom + "old");
        release->release();
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 3000);
        QVERIFY(saved[0][1].toBool());
        QCOMPARE(readFile(path), bom + snapshotBytes);
        QCOMPARE(view->document()->allBytes(), snapshotBytes + "later");
        QVERIFY(view->document()->isModified());
        QVERIFY(window.currentView()->document()->isUntitled());
        view->document()->undo();
        view->document()->undo();
        QVERIFY(view->document()->isModified());
        QVERIFY(window.documentManager()->setSaveWriter({}));
        window.setCurrentTabIndex(window.indexOfView(view));
        QVERIFY(window.saveCurrentDocument(false));
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 2, 3000);
        QVERIFY(!view->document()->isModified());
        QCOMPARE(readFile(path), bom + view->document()->allBytes());
    }

    void test_async_save_conflicts_preserve_external_contents() {
        for (bool existing : {false, true}) {
            QTemporaryDir directory;
            const auto path = directory.filePath(QStringLiteral("conflict.txt"));
            if (existing) QVERIFY(writeFile(path, "original"));
            MainWindow window(false);
            auto* view = existing ? window.openFile(path, false) : window.currentView();
            QVERIFY(view);
            view->setByteSelection(0, 0);
            view->insertUtf8AtCaret("edited");
            auto entered = std::make_shared<QSemaphore>();
            auto release = std::make_shared<QSemaphore>();
            auto unblock = qScopeGuard([release]() { release->release(); });
            QVERIFY(window.documentManager()->setSaveWriter([entered, release](const SaveSnapshot& snapshot) {
                entered->release();
                release->acquire();
                return SaveController::writeSnapshot(snapshot);
            }));
            QSignalSpy saved(window.documentManager(), &DocumentManager::saveFinished);
            QVERIFY(existing ? window.saveCurrentDocument(false) : window.saveDocumentAs(view, path, false));
            QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 3000);
            QVERIFY(writeFile(path, "EXTERNAL_CONTENT_MUST_SURVIVE"));
            release->release();
            QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 3000);
            QVERIFY(!saved[0][1].toBool());
            QCOMPARE(readFile(path), QByteArray("EXTERNAL_CONTENT_MUST_SURVIVE"));
            QVERIFY(view->document()->isModified());
            QCOMPARE(view->document()->isUntitled(), !existing);
        }
    }

    void test_close_waits_for_save_and_cancel_ignores_late_completion() {
        for (bool cancelClose : {false, true}) {
            QTemporaryDir directory;
            MainWindow window(false);
            window.currentView()->insertUtf8AtCaret("must survive");
            auto entered = std::make_shared<QSemaphore>();
            auto release = std::make_shared<QSemaphore>();
            auto unblock = qScopeGuard([release]() { release->release(); });
            QVERIFY(window.documentManager()->setSaveWriter([entered, release](const SaveSnapshot& snapshot) {
                entered->release();
                release->acquire();
                return SaveController::writeSnapshot(snapshot);
            }));
            QSignalSpy saved(window.documentManager(), &DocumentManager::saveFinished);
            QSignalSpy closed(&window, &MainWindow::closeFinished);
            const auto path = directory.filePath(QStringLiteral("saved.txt"));
            QVERIFY(window.saveDocumentAs(window.currentView(), path, false));
            QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 3000);
            QCloseEvent event;
            QApplication::sendEvent(&window, &event);
            QVERIFY(!event.isAccepted());
            QCOMPARE(closed.count(), 0);
            if (cancelClose) {
                bool clicked = false;
                for (auto* button : window.findChildren<QPushButton*>()) {
                    if (button->text() == QStringLiteral("取消关闭")) { button->click(); clicked = true; break; }
                }
                QVERIFY(clicked);
                QCOMPARE(closed.count(), 1);
                QVERIFY(!closed[0][0].toBool());
            }
            release->release();
            QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 3000);
            if (cancelClose) {
                QTest::qWait(100);
                QCOMPARE(closed.count(), 1);
            } else {
                QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 3000);
                QVERIFY(closed[0][0].toBool());
            }
            QCOMPARE(readFile(path), QByteArray("must survive"));
        }
    }

    void test_sliced_save_restarts_after_edits_and_keeps_events_alive() {
        QTemporaryDir directory;
        ScintillaEditorView view;
        const auto initial = (QByteArray(99, 'a') + '\n').repeated(640000);
        view.setInitialContent(initial, true);
        SaveController saver;
        SaveRequest request;
        request.docId = view.document()->docId();
        request.version = view.document()->contentVersion();
        request.targetPath = directory.filePath(QStringLiteral("large.txt"));
        request.expectedDiskMeta = FileDiskMeta{};
        bool done = false;
        bool ok = false;
        uint64_t savedVersion = 0;
        connect(&saver, &SaveController::finished, this, [&](const SaveRequest& saved, const SaveResult& result) {
            savedVersion = saved.version;
            ok = result.error == SaveError::None;
            done = true;
        });
        QVERIFY(saver.start(request, [&view]() { return view.document(); }));
        bool edited = false;
        QTimer::singleShot(0, &view, [&]() {
            edited = view.document()->replaceRange(0, 1, "b", view.document()->contentVersion());
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
        QVERIFY(edited);
        QVERIFY(ok);
        QCOMPARE(savedVersion, view.document()->contentVersion());
        auto expected = initial;
        expected[0] = 'b';
        QCOMPARE(readFile(request.targetPath), expected);
    }

    void test_save_as_own_draft_path_blocks_new_draft_writes_until_complete() {
        QTemporaryDir directory;
        MainWindow window(false);
        window.enableDraftAutoSave(directory.path());
        auto* view = window.currentView();
        view->insertUtf8AtCaret("snapshot");
        QSignalSpy flushed(window.draftController(), &DraftSessionController::flushFinished);
        window.flushAllDrafts();
        QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 1, 3000);
        QVERIFY(flushed[0][1].toBool());
        const auto path = DraftStore(directory.path()).draftFilePath(view->draftId());
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto unblock = qScopeGuard([release]() { release->release(); });
        QVERIFY(window.documentManager()->setSaveWriter([entered, release](const SaveSnapshot& snapshot) {
            entered->release();
            release->acquire();
            return SaveController::writeSnapshot(snapshot);
        }));
        QSignalSpy saved(window.documentManager(), &DocumentManager::saveFinished);
        window.saveDocumentAs(view, path, false);
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 3000);
        view->insertUtf8AtCaret(" later");
        QTest::qWait(200);
        QCOMPARE(readFile(path), QByteArray("snapshot"));
        QVERIFY(!window.draftController()->isFlushing());
        release->release();
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 3000);
        QVERIFY(saved[0][1].toBool());
        window.flushAllDrafts();
        QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 2, 3000);
        QVERIFY(flushed[1][1].toBool());
        QCOMPARE(readFile(path), QByteArray("snapshot"));
        QCOMPARE(view->document()->allBytes(), QByteArray("snapshot later"));
        QVERIFY(view->document()->isModified());
    }

    void test_failed_save_keeps_close_pending_document_open() {
        QTemporaryDir directory;
        MainWindow window(false);
        auto* view = window.currentView();
        view->insertUtf8AtCaret("never discard");
        auto entered = std::make_shared<QSemaphore>();
        auto release = std::make_shared<QSemaphore>();
        auto unblock = qScopeGuard([release]() { release->release(); });
        QVERIFY(window.documentManager()->setSaveWriter([entered, release](const SaveSnapshot&) {
            entered->release();
            release->acquire();
            return SaveResult{SaveError::WriteFailed, QStringLiteral("模拟磁盘失败"), {}};
        }));
        QSignalSpy closed(&window, &MainWindow::closeFinished);
        QVERIFY(window.saveDocumentAs(view, directory.filePath(QStringLiteral("failed.txt")), false));
        QTRY_VERIFY_WITH_TIMEOUT(entered->available() > 0, 3000);
        QCloseEvent event;
        QApplication::sendEvent(&window, &event);
        QVERIFY(!event.isAccepted());
        release->release();
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, 3000);
        QVERIFY(!closed[0][0].toBool());
        QCOMPARE(window.currentView(), view);
        QVERIFY(view->document()->isUntitled());
        QVERIFY(view->document()->isModified());
        QCOMPARE(view->document()->allBytes(), QByteArray("never discard"));
    }

    void test_file_drop_on_editor_viewport_opens_files_and_preserves_text_drag() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString fileA = directory.filePath(QStringLiteral("拖放测试 #1.txt"));
        const QString fileB = directory.filePath(QStringLiteral("second file.md"));
        const QString fileC = directory.filePath(QStringLiteral("from_toolbar.txt"));
        QVERIFY(writeFile(fileA, QByteArray("alpha content\n")));
        QVERIFY(writeFile(fileB, QByteArray("# beta\n")));
        QVERIFY(writeFile(fileC, QByteArray("gamma\n")));

        MainWindow window(false);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCoreApplication::processEvents();

        auto* editor = window.currentScintillaView();
        QVERIFY(editor != nullptr);
        QWindow* topWindow = window.windowHandle();
        QVERIFY(topWindow != nullptr);

        const QPoint dropPos = editor->viewport()->mapTo(&window, editor->viewport()->rect().center());
        QVERIFY(window.childAt(dropPos) == editor->viewport());

        // 1. Drop local files directly onto the editor viewport via QWidgetWindow (real OS->Qt dispatch path)
        {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(fileA), QUrl::fromLocalFile(fileB)});

            QDragEnterEvent enter(dropPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &enter);
            QVERIFY2(enter.isAccepted(), "拖入本地文件到编辑区时 DragEnter 应被接受");

            QDragMoveEvent move(dropPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &move);
            QVERIFY2(move.isAccepted(), "在编辑区移动本地文件时 DragMove 应被接受");

            QDropEvent drop(dropPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &drop);
            QVERIFY2(drop.isAccepted(), "在编辑区松开本地文件时 Drop 应被接受");
        }

        QTRY_VERIFY_WITH_TIMEOUT(!window.isOpeningFile() && window.tabCount() == 2, 5000);
        QCOMPARE(QFileInfo(window.viewAt(0)->document()->filePath()).canonicalFilePath(),
                 QFileInfo(fileA).canonicalFilePath());
        QCOMPARE(window.viewAt(0)->document()->allBytes(), QByteArray("alpha content\n"));
        QCOMPARE(QFileInfo(window.viewAt(1)->document()->filePath()).canonicalFilePath(),
                 QFileInfo(fileB).canonicalFilePath());
        QCOMPARE(window.viewAt(1)->document()->allBytes(), QByteArray("# beta\n"));

        // 2. Dragging across toolbar (MainWindow target) into editor viewport must also open the file
        auto* toolBar = window.findChild<QToolBar*>();
        QVERIFY(toolBar != nullptr);
        auto* editorAfterOpen = window.currentScintillaView();
        QVERIFY(editorAfterOpen != nullptr);
        const QPoint toolbarPos = toolBar->mapTo(&window, toolBar->rect().center());
        const QPoint editorPos = editorAfterOpen->viewport()->mapTo(&window, editorAfterOpen->viewport()->rect().center());
        {
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(fileC)});

            QDragEnterEvent enter(toolbarPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &enter);
            QVERIFY(enter.isAccepted());

            QDragMoveEvent moveToolbar(toolbarPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &moveToolbar);
            QVERIFY(moveToolbar.isAccepted());

            QDragMoveEvent moveEditor(editorPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &moveEditor);
            QVERIFY2(moveEditor.isAccepted(), "从工具栏拖入编辑区时 DragMove 应持续接受");

            QDropEvent drop(editorPos, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &drop);
            QVERIFY(drop.isAccepted());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!window.isOpeningFile() && window.tabCount() == 3, 5000);
        QCOMPARE(QFileInfo(window.viewAt(2)->document()->filePath()).canonicalFilePath(),
                 QFileInfo(fileC).canonicalFilePath());
        QCOMPARE(window.viewAt(2)->document()->allBytes(), QByteArray("gamma\n"));

        // 3. Non-local URLs (e.g. https) must be rejected cleanly and not open tabs
        {
            QMimeData webMime;
            webMime.setUrls({QUrl(QStringLiteral("https://example.com/doc.txt"))});

            QDragEnterEvent enter(editorPos, Qt::CopyAction, &webMime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &enter);

            QDragMoveEvent move(editorPos, Qt::CopyAction, &webMime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &move);
            QVERIFY2(!move.isAccepted(), "非本地文件 URL 不应被接受为可打开的文件拖放");

            QDragLeaveEvent leave;
            QApplication::sendEvent(topWindow, &leave);
        }
        QCOMPARE(window.tabCount(), 3);

        // 4. Plain-text drag onto the editor viewport must still insert text via Scintilla
        auto* activeEditor = window.currentScintillaView();
        QVERIFY(activeEditor != nullptr);
        activeEditor->setInitialContent("hello ", true);
        const QPoint textDropPos = activeEditor->viewport()->mapTo(&window, activeEditor->viewport()->rect().center());
        {
            QMimeData textMime;
            textMime.setText(QStringLiteral("world"));

            QDragEnterEvent enter(textDropPos, Qt::CopyAction, &textMime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &enter);
            QVERIFY2(enter.isAccepted(), "拖入纯文本到编辑区时应仍由 Scintilla 接受");

            QDragMoveEvent move(textDropPos, Qt::CopyAction, &textMime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &move);
            QVERIFY(move.isAccepted());

            QDropEvent drop(textDropPos, Qt::CopyAction, &textMime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(topWindow, &drop);
            QVERIFY(drop.isAccepted());
        }
        QVERIFY(activeEditor->document()->allBytes().contains("world"));
    }
};

} // namespace litetext
