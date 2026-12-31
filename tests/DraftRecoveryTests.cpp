#include "IntegrationTests.h"
#include "ui/MainWindow.h"
#include "core/document/IEditorView.h"
#include "app/DocumentManager.h"
#include "app/DraftSessionController.h"
#include "core/storage/DraftStore.h"
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

void IntegrationTests::test_draft_directory_cleanup_retries_independently() {
#ifdef _WIN32
    QTemporaryDir oldDir, newDir;
    QVERIFY(oldDir.isValid() && newDir.isValid());
    MainWindow window(false);
    window.enableDraftAutoSave(oldDir.path());
    auto* view = window.currentView();
    view->insertUtf8AtCaret("saved in new directory");
    QVERIFY(flushDrafts(window));
    DraftStore oldStore(oldDir.path()), newStore(newDir.path());
    HANDLE lock = CreateFileW(oldStore.sessionFilePath().toStdWString().c_str(), GENERIC_READ,
                              FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY(lock != INVALID_HANDLE_VALUE);
    window.enableDraftAutoSave(newDir.path());
    const bool saved = flushDrafts(window);
    CloseHandle(lock);
    QVERIFY(saved && view->isDraftSynced());
    QCOMPARE(newStore.loadSession().drafts.size(), 1);
    QVERIFY(QFile::exists(oldStore.sessionFilePath()));
    QVERIFY(flushDrafts(window));
    QVERIFY(!QFile::exists(oldStore.sessionFilePath()));
#endif
}

// D01: Untitled drafts auto-save immediately to temp dir, close without prompt, auto-restore, clean up on Save As
void IntegrationTests::test_D01_untitled_draft_autosave_no_close_prompt_and_restore() {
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
        DraftStore reader(draftTempDir.path());
        QVERIFY(QFile::remove(reader.draftFilePath(draft1Id)));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(reader.draftFilePath(draft1Id)) && ed1->isDraftSynced(), 3000);
        QVERIFY(QFile::remove(reader.draftFilePath(draft1Id)));
        QVERIFY(flushDrafts(win1));
        QByteArray recovered;
        QVERIFY(reader.loadDraftContent(draft1Id, recovered));
        QCOMPARE(recovered, ed1->document()->allBytes());
        QVERIFY(ed1->isDraftSynced());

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

// Regression: Saving an untitled draft directly onto its OWN temporary draft file path MUST preserve the file!
void IntegrationTests::test_draft_save_as_own_draft_path_preserves_target_file() {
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
    // 保存完成后才异步释放草稿，等清单完成清理，再确认同名正式文件仍存在。
    QVERIFY(flushDrafts(win));
    QVERIFY(DraftStore(draftDir.path()).loadSession().drafts.isEmpty());
    QVERIFY(QFileInfo::exists(ownDraftPath));
    QFile f(ownDraftPath);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(f.readAll()), QStringLiteral("另存为自身草稿路径的正文内容"));
}

// Regression: two live windows sharing a draft dir stay isolated, and manifest write failure never fakes isDraftSynced
void IntegrationTests::test_draft_two_windows_isolation_and_manifest_failure_sync_state() {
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

void IntegrationTests::test_draft_toggle_keeps_exclusive_owner_and_save_as_releases() {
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

void IntegrationTests::test_draft_save_as_own_path_survives_manifest_retry() {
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
    QSignalSpy failed(win.draftController(), &DraftSessionController::cleanupFailed);
    const bool saved = saveAndWait(win, [&]() { return win.saveDocumentAs(view, path, false); });
    // 清单仍被占用时，关窗不能把未完成的清理当作成功。
    const bool closed = saved && closeWindow(win);
    CloseHandle(lock);
    QVERIFY(saved);
    QVERIFY(!failed.isEmpty());
    QVERIFY(!closed);
    QVERIFY(flushDrafts(win));
    QVERIFY(store.loadSession().drafts.isEmpty());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("draft saved"));
#else
    QSKIP("需要 Windows 文件共享锁");
#endif
}

void IntegrationTests::test_draft_restore_requires_manifest_commit_and_retries_locked_files() {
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

} // namespace litetext
