#include "IntegrationTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "core/storage/AppPaths.h"
#include "core/document/IEditorView.h"
#include "app/DocumentManager.h"
#include "app/IUserInteraction.h"
#include "core/storage/DraftStore.h"
#include <QAction>
#include <QPushButton>
#include "ui/widgets/ExternalChangeBanner.h"
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QScopeGuard>
#include <QSemaphore>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

bool IntegrationTests::saveAndWait(MainWindow& window, const std::function<bool()>& start) {
    QSignalSpy finished(window.documentManager(), &DocumentManager::saveFinished);
    if (!start() && !window.documentManager()->isSaving()) return false;
    if (finished.isEmpty() && !finished.wait(5000)) return false;
    return finished.last()[1].toBool();
}

bool IntegrationTests::flushDrafts(MainWindow& window) {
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

bool IntegrationTests::closeWindow(MainWindow& window) {
    QSignalSpy finished(&window, &MainWindow::closeFinished);
    QCloseEvent event;
    QApplication::sendEvent(&window, &event);
    if (event.isAccepted()) return true;
    if (finished.isEmpty() && !finished.wait(12000)) return false;
    return finished.last().at(0).toBool();
}

void IntegrationTests::test_slow_draft_timeout_keeps_events_alive_and_destruction_safe() {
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

void IntegrationTests::test_large_draft_snapshot_writes_off_ui_thread_and_preserves_bytes() {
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

void IntegrationTests::test_close_timeout_keeps_window_open_and_ignores_late_completion() {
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

void IntegrationTests::test_save_as_draft_path_waits_asynchronously_for_old_snapshot() {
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

namespace {
    struct MockPrompt final : IUserInteraction {
        int warningCount = 0;
        int savePromptCount = 0;
        ExternalConflictChoice conflict = ExternalConflictChoice::Cancel;
        std::function<void()> duringPrompt;
        SavePromptChoice nextChoice = SavePromptChoice::Cancel;

        void showWarning(const QString&, const QString&) override { ++warningCount; }
        void showInfo(const QString&, const QString&) override {}
        bool askConfirm(const QString&, const QString&, bool) override { return false; }
        bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
        SavePromptChoice askSaveBeforeClose(const QString&, bool) override {
            ++savePromptCount;
            if (duringPrompt) duringPrompt();
            return nextChoice;
        }
        ExternalConflictChoice askExternalConflict(const QString&, bool allowReload) override {
            return allowReload ? conflict : ExternalConflictChoice::Cancel;
        }
        QString askSaveFilePath(const QString&) override { return {}; }
    };
}

void IntegrationTests::test_draft_retyped_while_empty_snapshot_pending() {
    QTemporaryDir dir;
    auto entered = std::make_shared<QSemaphore>();
    auto release = std::make_shared<QSemaphore>();
    MainWindow window(false, nullptr, [=](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
        if (chunks.first() == "slow" && !entered->available()) {
            entered->release();
            if (!release->tryAcquire(1, 5000)) return false;
        }
        if (chunks.first() == "retyped") return false;
        return store.saveDraftContent(id, chunks.first());
    });
    auto unblock = qScopeGuard([release] { release->release(); });
    window.enableDraftAutoSave(dir.path());
    auto* first = window.currentView();
    first->insertUtf8AtCaret("previous");
    auto* second = window.createNewTab({}, "original", true);
    QVERIFY(flushDrafts(window));
    const auto id = first->draftId();
    first->setInitialContent({}, true);
    second->setInitialContent("slow", true);
    window.flushAllDrafts();
    QTRY_VERIFY_WITH_TIMEOUT(entered->available(), 3000);
    first->setInitialContent("retyped", true);
    release->release();
    QVERIFY(!flushDrafts(window));
    QByteArray saved;
    DraftStore store(dir.path());
    QVERIFY(store.loadDraftContent(id, saved));
    QCOMPARE(saved, "previous");
    QCOMPARE(store.loadSession().drafts.size(), 2);
    QVERIFY(!first->isDraftSynced());
}

void IntegrationTests::test_draft_directory_switch_failure_keeps_old_owner() {
    QTemporaryDir oldDir, blocked;
    QVERIFY(oldDir.isValid() && blocked.isValid());
    MainWindow window(false);
    auto settings = window.appSettings();
    settings.customDraftDir = oldDir.path();
    window.setAppSettings(settings);
    auto* view = window.currentView();
    view->insertUtf8AtCaret("old");
    QVERIFY(flushDrafts(window));
    const auto id = view->draftId();
    QVERIFY(QDir().mkpath(DraftStore(blocked.path()).sessionFilePath()));
    QSignalSpy changed(window.draftController(), &DraftSessionController::directorySwitchFinished);
    settings.customDraftDir = blocked.path();
    window.setAppSettings(settings);
    QCOMPARE(view->draftId(), id);
    QCOMPARE(window.appSettings().customDraftDir, oldDir.path());
    QTRY_COMPARE(changed.size(), 1);
    QVERIFY(!changed.first().first().toBool());
    QCOMPARE(window.draftDirectory(), oldDir.path());
    view->insertUtf8AtCaret(" updated");
    QVERIFY(flushDrafts(window));
    QByteArray saved;
    QVERIFY(DraftStore(oldDir.path()).loadDraftContent(id, saved));
    QCOMPARE(saved, "old updated");
}

void IntegrationTests::test_continuous_draft_input_is_checkpointed() {
    QTemporaryDir dir;
    MainWindow window(false);
    window.enableDraftAutoSave(dir.path());
    auto* view = window.currentView();
    const auto content = QByteArray("0123456789abcdef\n").repeated(600000);
    view->setInitialContent(content, true);
    QTimer typing;
    int edits = 0;
    connect(&typing, &QTimer::timeout, &window, [&] {
        view->setByteSelection(0, 0);
        view->insertUtf8AtCaret("x");
        ++edits;
    });
    typing.start(10);
    DraftStore store(dir.path());
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(store.sessionFilePath()), 4000);
    typing.stop();
    QVERIFY(edits > 1);
    QByteArray saved;
    QVERIFY(store.loadDraftContent(view->draftId(), saved));
    QVERIFY(saved.size() > content.size());
    QCOMPARE(saved, QByteArray(saved.size() - content.size(), 'x') + content);
    QVERIFY(flushDrafts(window));
    QVERIFY(store.loadDraftContent(view->draftId(), saved));
    QCOMPARE(saved, QByteArray(edits, 'x') + content);
}

void IntegrationTests::test_discard_failed_draft_removes_old_copy() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto writable = std::make_shared<std::atomic<bool>>(true);
    MainWindow win(false, nullptr, [writable](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
        return *writable && store.saveDraftContent(id, chunks.first());
    });
    MockPrompt prompt;
    win.setUserInteraction(&prompt);
    win.enableDraftAutoSave(dir.path());
    auto* view = win.currentView();
    view->insertUtf8AtCaret("persisted");
    QVERIFY(flushDrafts(win));
    const auto id = view->draftId();
    DraftStore reader(dir.path());
    QCOMPARE(reader.loadSession().drafts.size(), 1);
    *writable = false;
    view->insertUtf8AtCaret(" unsynced");
    prompt.nextChoice = SavePromptChoice::Cancel;
    QVERIFY(!closeWindow(win));
    QCOMPARE(reader.loadSession().drafts.size(), 1);
    prompt.nextChoice = SavePromptChoice::Discard;
    QVERIFY(closeWindow(win));
    QVERIFY(reader.loadSession().drafts.isEmpty());
    QVERIFY(!QFileInfo::exists(reader.draftFilePath(id)));
}

void IntegrationTests::test_deferred_save_rejects_changed_target() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow win(false);
    auto* view = win.currentView();
    view->setDraftId(DraftStore::generateDraftId());
    view->insertUtf8AtCaret("local");
    std::function<void()> resume;
    auto* docs = win.documentManager();
    docs->setDraftSaveDeferrer([&](std::function<void()> operation) {
        resume = std::move(operation);
        return true;
    });
    QFile external(dir.filePath("new.txt"));
    QVERIFY(!win.saveDocumentAs(view, external.fileName(), false));
    QVERIFY(resume && docs->isSaving());
    QVERIFY(external.open(QIODevice::WriteOnly));
    QCOMPARE(external.write("external"), 8);
    external.close();
    QSignalSpy finished(docs, &DocumentManager::saveFinished);
    resume();
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(!finished.first()[1].toBool());
    QVERIFY(view->document()->isModified());
    QVERIFY(external.open(QIODevice::ReadOnly));
    QCOMPARE(external.readAll(), QByteArray("external"));
}

void IntegrationTests::test_pending_save_keeps_blank_tab_identity() {
    QTemporaryDir dir;
    MainWindow win(false);
    auto* view = win.currentView();
    QFile other(dir.filePath("other.txt"));
    QVERIFY(other.open(QIODevice::WriteOnly));
    QCOMPARE(other.write("other"), 5);
    other.close();
    QSignalSpy finished(win.documentManager(), &DocumentManager::saveFinished);
    const auto target = dir.filePath("blank.txt");
    QVERIFY(win.saveDocumentAs(view, target, false));
    auto* opened = win.openFile(other.fileName(), false);
    QVERIFY(opened && opened != view);
    QCOMPARE(win.tabCount(), 2);
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(finished.first()[1].toBool());
    QCOMPARE(view->document()->filePath(), target);
    QCOMPARE(view->document()->byteLength(), 0);
    QVERIFY(!win.saveDocumentAs(opened, target, false));
    QCOMPARE(QFileInfo(target).size(), 0);
}

void IntegrationTests::test_ignore_external_change_until_next_write() {
    QTemporaryDir dir;
    MainWindow win(false);
    win.show();
    auto* view = win.currentView();
    view->insertUtf8AtCaret("initial");
    QFile file(dir.filePath("R&D.txt"));
    QVERIFY(saveAndWait(win, [&] { return win.saveDocumentAs(view, file.fileName(), false); }));
    QVERIFY(file.open(QIODevice::Append));
    QCOMPARE(file.write("1"), 1);
    file.close();
    QTRY_VERIFY(win.isExternalBannerVisible());
    auto* banner = win.findChild<ExternalChangeBanner*>();
    QVERIFY(banner);
    for (auto* button : banner->findChildren<QPushButton*>())
        if (button->text() == "忽略") button->click();
    win.createNewTab();
    win.setCurrentTabIndex(0);
    QVERIFY(!win.isExternalBannerVisible());
    QVERIFY(view->hasExternalModification());
    QVERIFY(file.open(QIODevice::Append));
    QCOMPARE(file.write("2"), 1);
    file.close();
    QTRY_VERIFY(win.isExternalBannerVisible());
}

void IntegrationTests::test_close_after_conflict_or_failed_save() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MockPrompt prompt;
    MainWindow win(false);
    win.setUserInteraction(&prompt);
    auto* docs = win.documentManager();
    auto* v = win.currentView();
    const auto id = v->document()->docId();
    const auto path = dir.filePath("reload.txt");
    v->insertUtf8AtCaret("original");
    QVERIFY(saveAndWait(win, [&] { return win.saveDocumentAs(v, path, false); }));
    v->insertUtf8AtCaret("local");
    QFile external(path);
    QVERIFY(external.open(QIODevice::WriteOnly));
    QCOMPARE(external.write("changed on disk"), 15);
    external.close();
    QSignalSpy status(docs, &DocumentManager::saveStatusChanged);
    QSignalSpy finished(docs, &DocumentManager::saveFinished);
    QVERIFY(docs->saveCurrentDocument(false));
    QVERIFY(!win.closeTab(0));
    QTRY_COMPARE(prompt.savePromptCount, 1);
    QVERIFY(!finished.last()[1].toBool());
    QVERIFY(v->document()->isModified());
    QSignalSpy reloaded(docs, &DocumentManager::documentReloaded);
    prompt.conflict = ExternalConflictChoice::Reload;
    prompt.nextChoice = SavePromptChoice::Save;
    QVERIFY(!win.closeTab(0));
    QTRY_COMPARE(finished.count(), 2);
    QTRY_COMPARE(reloaded.count(), 1);
    QCOMPARE(docs->findViewByDocId(id), v);
    QCOMPARE(v->document()->allBytes(), QByteArray("changed on disk"));
    QVERIFY(!v->document()->isModified());
    QVERIFY(!finished.last()[1].toBool());
    QVERIFY(status.last().first().toString().contains("已重新加载"));
    QCOMPARE(prompt.savePromptCount, 2);
#ifdef _WIN32
    auto* opened = win.openFile(path, false);
    QVERIFY(opened);
    auto* other = win.createNewTab("other", "local edits", false);
    HANDLE held = CreateFileW(path.toStdWString().c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY(held != INVALID_HANDLE_VALUE);
    const bool overwritten = win.saveDocumentAs(other, path, false);
    CloseHandle(held);
    QVERIFY(!overwritten);
    QSignalSpy changed(docs, &DocumentManager::externalFileModified);
    QVERIFY(external.open(QIODevice::WriteOnly));
    QVERIFY(external.write("edited again") > 0);
    external.close();
    QTRY_VERIFY(!changed.isEmpty());
#endif
}

void IntegrationTests::test_close_prompt_tracks_document_during_save() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (bool waitInsidePrompt : {false, true}) {
        MockPrompt prompt;
        MainWindow win(false);
        win.setUserInteraction(&prompt);
        auto* docs = win.documentManager();
        auto* a = win.currentView();
        a->insertUtf8AtCaret("aaa");
        auto* b = win.createNewTab("B", "bbb", false);
        auto* c = win.createNewTab("C", "ccc", false);
        const auto aId = a->document()->docId();
        const auto bId = b->document()->docId();
        const auto cId = c->document()->docId();
        QSignalSpy closed(docs, &DocumentManager::documentClosed);
        QVERIFY(win.saveDocumentAs(a, dir.filePath(waitInsidePrompt ? "one.txt" : "two.txt"), false));
        QVERIFY(!win.closeTab(win.indexOfView(a)));
        if (waitInsidePrompt) {
            // 模拟确认框的嵌套事件循环，等待 A 真正关闭后再放弃 B。
            prompt.duringPrompt = [&] { QVERIFY(closed.wait(5000)); };
            prompt.nextChoice = SavePromptChoice::Discard;
        } else {
            // B 的保存无法启动，不能覆盖 A 的延迟关闭请求。
            prompt.nextChoice = SavePromptChoice::Save;
        }
        QCOMPARE(win.closeTab(win.indexOfView(b)), waitInsidePrompt);
        QTRY_VERIFY(!docs->findViewByDocId(aId));
        QCOMPARE(bool(docs->findViewByDocId(bId)), !waitInsidePrompt);
        QCOMPARE(docs->findViewByDocId(cId), c);
        QCOMPARE(c->document()->allBytes(), QByteArray("ccc"));
        QVERIFY(c->document()->isModified());
        prompt.nextChoice = SavePromptChoice::Discard;
        prompt.duringPrompt = [c] { c->insertUtf8AtCaret("new"); };
        QVERIFY(!win.closeTab(win.indexOfView(c)));
        QCOMPARE(docs->findViewByDocId(cId), c);
    }
}

void IntegrationTests::test_close_after_save_rechecks_guards_data() {
    QTest::addColumn<bool>("pinned");
    QTest::newRow("pin") << true;
    QTest::newRow("replacement") << false;
}

void IntegrationTests::test_close_after_save_rechecks_guards() {
    QFETCH(bool, pinned);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow win(false);
    auto* docs = win.documentManager();
    auto* view = win.currentScintillaView();
    auto doc = view->scintillaDocument();
    view->insertUtf8AtCaret("saved");
    QSignalSpy finished(docs, &DocumentManager::saveFinished);
    QVERIFY(win.saveDocumentAs(view, dir.filePath("test.txt"), false));
    QVERIFY(!win.closeTab(0, false));
    // 在保存回调前改变关闭条件，不依赖磁盘写入耗时。
    if (pinned) {
        auto* pin = win.findChild<QAction*>("file.pin_tab");
        QVERIFY(pin);
        pin->trigger();
        QVERIFY(win.isTabPinned(0));
    } else {
        // 取快照前发起替换会使保存本身失败，等写盘成功后再进入替换阶段。
        connect(docs, &DocumentManager::documentSaved, &win, [doc] {
            QVERIFY(doc->beginReplacement(doc->contentVersion()));
        });
    }
    QVERIFY(finished.wait(5000));
    QVERIFY(finished.last()[1].toBool());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QVERIFY(docs->findViewByDocId(doc->docId()) == view);
    if (!pinned) {
        QVERIFY(doc->isApplyingReplacement());
        doc->finishReplacement(false, {});
    }
    QCOMPARE(doc->allBytes(), QByteArray("saved"));
}

void IntegrationTests::test_edit_immediately_after_draft_restore_data() {
    QTest::addColumn<bool>("editText");
    QTest::newRow("insert") << true;
    QTest::newRow("style") << false;
}

void IntegrationTests::test_edit_immediately_after_draft_restore() {
    QFETCH(bool, editText);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray bytes = QByteArray("abcdefg\n").repeated(64 * 1024);
    QString key;
    {
        MainWindow win(false);
        win.enableDraftAutoSave(dir.path());
        auto doc = win.currentScintillaView()->scintillaDocument();
        doc->insertUtf8AtCaret(bytes);
        doc->setByteSelection(1, 4);
        doc->applyMark(TextMarks::Bold);
        QVERIFY(closeWindow(win));
        key = TextMarks::draftKey(doc->draftId());
        QVERIFY(QFile::exists(TextMarks::storagePath(key)));
    }
    TextMarks::Spans expected;
    {
        MainWindow win(false);
        win.enableDraftAutoSave(dir.path());
        QCOMPARE(win.restoreDraftSession(), 1);
        auto doc = win.currentScintillaView()->scintillaDocument();
        // 恢复后不处理事件，直接输入或在旧标注上叠加新样式。
        if (editText) {
            doc->setByteSelection(0, 0);
            doc->insertUtf8AtCaret("字");
            bytes.prepend("字");
            expected = {{4, 7, {-1, -1, TextMarks::Bold}}};
        } else {
            doc->setByteSelection(1, 4);
            doc->applyMark(TextMarks::Italic);
            expected = {{1, 4, {-1, -1, TextMarks::Bold | TextMarks::Italic}}};
        }
        QCOMPARE(doc->allBytes(), bytes);
        QVERIFY(closeWindow(win));
    }
    const auto revision = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    TextMarks::Spans persisted;
    QVERIFY(TextMarks::read(key, revision, bytes.size(), persisted));
    QVERIFY(persisted == expected);
}

void IntegrationTests::test_close_waits_for_draft_marks_and_retries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto previous = AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    auto restore = qScopeGuard([&] { AppPaths::setPortableBaseDir(previous); });
    const auto drafts = dir.filePath("drafts");
    const QByteArray bytes = QByteArray("abcdefg\n").repeated(512 * 1024);
    TextMarks::Spans expected;
    {
        MainWindow win(false);
        win.enableDraftAutoSave(drafts);
        auto doc = win.currentScintillaView()->scintillaDocument();
        doc->insertUtf8AtCaret(bytes);
        doc->setByteSelection(1, 4);
        doc->applyMark(TextMarks::Bold);
        expected = doc->marks();
        QVERIFY(!expected.isEmpty());
        QVERIFY(closeWindow(win));
        QVERIFY(QFile::exists(TextMarks::storagePath(TextMarks::draftKey(doc->draftId()))));
    }
    {
        MainWindow win(false);
        win.enableDraftAutoSave(drafts);
        QCOMPARE(win.restoreDraftSession(), 1);
        auto doc = win.currentScintillaView()->scintillaDocument();
        QCOMPARE(doc->allBytes(), bytes);
        QTRY_VERIFY(doc->marks() == expected);
        // 用同名目录模拟标注文件不可写，确认关窗失败后原文和新样式都还在。
        const auto path = TextMarks::storagePath(TextMarks::draftKey(doc->draftId()));
        QVERIFY(QFile::rename(path, path + ".backup"));
        QVERIFY(QDir().mkdir(path));
        doc->setByteSelection(1, 4);
        doc->applyMark(TextMarks::Italic);
        QVERIFY(!closeWindow(win));
        QVERIFY(doc->marks() != expected);
        QCOMPARE(doc->allBytes(), bytes);
        expected = doc->marks();
        QVERIFY(QDir().rmdir(path));
        QVERIFY(closeWindow(win));
    }
    MainWindow reopened(false);
    reopened.enableDraftAutoSave(drafts);
    QCOMPARE(reopened.restoreDraftSession(), 1);
    QTRY_VERIFY(reopened.currentScintillaView()->scintillaDocument()->marks() == expected);
    QVERIFY(closeWindow(reopened));
}

void IntegrationTests::test_detach_preserves_latest_draft_marks() {
    const auto id = DraftStore::generateDraftId();
    const auto key = TextMarks::draftKey(id);
    const QByteArray bytes = QByteArray("abcdefg\n").repeated(128 * 1024);
    const auto revision = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    TextMarks::Spans expected;
    {
        ScintillaEditorView view;
        view.setInitialContent(bytes, true);
        auto doc = view.scintillaDocument();
        doc->setDraftId(id);
        doc->markDraftPersisted(doc->contentVersion());
        doc->setByteSelection(1, 4);
        // 不处理事件，保证第一个后台任务的完成回调晚于视图销毁。
        doc->applyMark(TextMarks::Bold);
        doc->applyMark(TextMarks::Italic);
        QVERIFY(doc->hasMark(TextMarks::Bold));
        QVERIFY(doc->hasMark(TextMarks::Italic));
        expected = doc->marks();
    }
    TextMarks::Spans actual;
    QTRY_VERIFY_WITH_TIMEOUT(TextMarks::read(key, revision, bytes.size(), actual) && actual == expected, 3000);
}

// 草稿写入失败时关闭窗口必须由用户确认。
void IntegrationTests::test_draft_flush_failure_blocks_silent_exit() {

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

} // namespace litetext
