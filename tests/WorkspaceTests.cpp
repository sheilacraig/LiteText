#include "IntegrationTests.h"
#include "app/IUserInteraction.h"
#include "core/storage/AppPaths.h"
#include "core/storage/DraftFileLock.h"
#include "core/storage/JsonConfigStore.h"
#include "ui/MainWindow.h"
#include "ui/WorkspaceController.h"
#include "ui/editor/EditorTools.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QFile>
#include <QLockFile>
#include <QMenu>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <cstdlib>

namespace litetext {
namespace {
struct Profile {
    QTemporaryDir dir;
    QString old = AppPaths::portableBaseDir();
    Profile() { AppPaths::setPortableBaseDir(dir.path()); }
    ~Profile() {
        SerialTaskQueue::waitForRetiredWorkers();
        AppPaths::setPortableBaseDir(old);
    }
    QString path(const QString& name) const { return dir.filePath(name); }
    QStringList copies() const {
        return QDir(path("data/workspace")).entryList({"*.utf8", "*.ltdiff"}, QDir::Files);
    }
};

bool putText(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

QByteArray readText(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
} // namespace

void IntegrationTests::test_workspace_tabs_and_history() {
    Profile p;
    const auto first = p.path("词典.txt"), second = p.path("b.txt");
    const auto lines = QByteArray("abcdefg\n").repeated(300);
    QVERIFY(putText(first, lines));
    QVERIFY(putText(second, "second"));
    {
        MainWindow w(true);
        w.show();
        auto* a = w.openFile(first, false);
        QVERIFY(a);
        a->setWordWrap(true);
        a->document()->setLanguage(TextLanguage::Python);
        a->setByteSelection(503, 501);
        a->setReadOnlyMode(true);
        auto* draft = w.createNewTab("临时笔记", "note", false);
        draft->setByteSelection(3, 1);
        auto* b = w.openFile(second, false);
        QVERIFY(b);
        auto* pin = w.findChild<QAction*>("file.pin_tab");
        QVERIFY(pin);
        pin->trigger();
        QCOMPARE(w.viewAt(0), b);
        QVERIFY(w.isTabPinned(0));
        QVERIFY(!w.closeTab(0, false));
        w.setCurrentTabIndex(1);
        QCoreApplication::processEvents();
        w.currentScintillaView()->send(SCI_SETFIRSTVISIBLELINE, 50);
        QCOMPARE(w.currentScintillaView()->send(SCI_GETFIRSTVISIBLELINE), 50);
        QVERIFY(closeWindow(w));
    }
    {
        MainWindow w(true);
        w.show();
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.tabCount(), 3);
        QCOMPARE(w.currentTabIndex(), 1);
        QVERIFY(w.isTabPinned(0));
        QCOMPARE(w.viewAt(0)->document()->filePath(), second);
        QCOMPARE(w.viewAt(2)->document()->allBytes(), QByteArray("note"));
        const auto selection = w.viewAt(2)->document()->selection();
        QCOMPARE(selection.startByte, 1);
        QCOMPARE(selection.endByte, 3);
        QCOMPARE(selection.caretByte, 1);
        auto* view = w.currentScintillaView();
        QCOMPARE(view->document()->filePath(), first);
        QCOMPARE(view->document()->languageSelection(), TextLanguage::Python);
        QVERIFY(view->document()->isReadOnly() && view->wordWrap());
        QCOMPARE(view->send(SCI_GETCURRENTPOS), 501);
        QCOMPARE(view->send(SCI_GETANCHOR), 503);
        QCOMPARE(view->send(SCI_GETFIRSTVISIBLELINE), 50);
        auto* menu = w.findChild<QMenu*>("recentFilesMenu");
        QVERIFY(menu);
        QVERIFY(QMetaObject::invokeMethod(menu, "aboutToShow"));
        QCOMPARE(menu->actions().size(), 4);
        QVERIFY(menu->actions().first()->text().endsWith("b.txt"));
        QVERIFY(w.closeTab(1, false));
        auto* reopen = w.findChild<QAction*>("file.reopen_closed");
        QVERIFY(reopen && reopen->isEnabled());
        QCOMPARE(reopen->shortcut(), QKeySequence("Ctrl+Shift+T"));
        w.activateWindow();
        w.currentScintillaView()->setFocus();
        QCoreApplication::processEvents();
        if (w.currentScintillaView()->hasFocus()) {
            QTest::keyClick(w.currentScintillaView(), Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
        } else {
            reopen->trigger();
        }
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.currentTabIndex(), 1);
        QCOMPARE(w.currentView()->document()->filePath(), first);
        QCOMPARE(w.currentScintillaView()->send(SCI_GETCURRENTPOS), 501);
        QVERIFY(w.currentView()->document()->isReadOnly());
        menu->actions().last()->trigger();
        QVERIFY(closeWindow(w));
    }
    QVERIFY(WorkspaceStore().recentFiles().isEmpty());
}

void IntegrationTests::test_workspace_skips_multiple_missing_files() {
    Profile p;
    const auto first = p.path("first.txt"), second = p.path("second.txt"), kept = p.path("kept.txt");
    QVERIFY(putText(first, "one") && putText(second, "two") && putText(kept, "survivor"));
    {
        MainWindow w(true);
        QVERIFY(w.openFile(first, false));
        QVERIFY(w.openFile(second, false));
        auto* view = w.openFile(kept, false);
        QVERIFY(view);
        view->setByteSelection(1, 5);
        QVERIFY(closeWindow(w));
    }
    QVERIFY(QFile::rename(first, first + ".moved"));
    QVERIFY(QFile::rename(second, second + ".moved"));
    MainWindow w(true);
    QTRY_VERIFY(!w.isOpeningFile());
    QCOMPARE(w.tabCount(), 1);
    auto* doc = w.currentView()->document();
    QCOMPARE(doc->filePath(), kept);
    QCOMPARE(doc->selection().startByte, 1);
    QCOMPARE(doc->selection().endByte, 5);
    QVERIFY(closeWindow(w));
}

void IntegrationTests::test_workspace_crash_recovery() {
    // 子进程跳过退出事件和析构，验证真实的进程锁释放、恢复副本以及磁盘原文。
    const auto childDir = qEnvironmentVariable("LITETEXT_TEST_CRASH_PROFILE");
    if (!childDir.isEmpty()) {
        AppPaths::setPortableBaseDir(childDir);
        MainWindow w(true);
        auto* first = w.openFile(QDir(childDir).filePath("one.txt"), false);
        QVERIFY(first);
        first->setByteSelection(3, 3);
        first->insertUtf8AtCaret(" edited");
        first->setByteSelection(0, 3);
        w.currentScintillaView()->scintillaDocument()->applyMark(TextMarks::Bold);
        first->setByteSelection(4, 10);
        w.currentScintillaView()->scintillaDocument()->applyMark(TextMarks::Italic);
        auto* second = w.openFile(QDir(childDir).filePath("two.txt"), false);
        QVERIFY(second);
        second->setByteSelection(3, 3);
        second->insertUtf8AtCaret("recovered");
        QSignalSpy saved(w.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
        QTRY_VERIFY_WITH_TIMEOUT(saved.size() >= 2, 8000);
        std::_Exit(27);
    }
    Profile p;
    const auto one = p.path("one.txt"), two = p.path("two.txt");
    QVERIFY(putText(one, "one") && putText(two, "two"));
    // 预先给磁盘原件保存字体标注，验证崩溃恢复后字形样式不会因 backingDocumentReset 丢失。
    {
        MainWindow prep(true);
        auto* v = prep.openFile(one, false);
        QVERIFY(v);
        v->setByteSelection(0, 3);
        prep.currentScintillaView()->scintillaDocument()->applyMark(TextMarks::Underline);
        QVERIFY(prep.closeTab(0, false));
        QVERIFY(closeWindow(prep));
    }
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("LITETEXT_TEST_CRASH_PROFILE", p.dir.path());
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {"--suite", "integration", "test_workspace_crash_recovery"});
    QVERIFY(child.waitForFinished(15000));
    QCOMPARE(child.exitCode(), 27);
    QCOMPARE(p.copies().size(), 2);
    QCOMPARE(readText(one), QByteArray("one"));
    QCOMPARE(readText(two), QByteArray("two"));
    QVERIFY(putText(two, "external update"));
    {
        NullUserInteraction discard;
        MainWindow w(true);
        w.setUserInteraction(&discard);
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.tabCount(), 3);
        auto* edited = w.viewAt(0);
        QCOMPARE(edited->document()->filePath(), one);
        QCOMPARE(edited->document()->allBytes(), QByteArray("one edited"));
        QVERIFY(edited->document()->isModified());
        auto* editedView = w.scintillaViewAt(0);
        editedView->setByteSelection(0, 3);
        QVERIFY(editedView->scintillaDocument()->hasMark(TextMarks::Bold));
        editedView->setByteSelection(4, 10);
        QVERIFY(editedView->scintillaDocument()->hasMark(TextMarks::Italic));
        // 字形变体样式 160（加粗）与 168（斜体）必须已重新配置。
        QCOMPARE(editedView->send(SCI_STYLEGETBOLD, 160), 1);
        QCOMPARE(editedView->send(SCI_STYLEGETITALIC, 168), 1);
        auto* recovered = w.currentView();
        QVERIFY(recovered->document()->isUntitled());
        QCOMPARE(recovered->document()->allBytes(), QByteArray("tworecovered"));
        QCOMPARE(readText(two), QByteArray("external update"));
        QVERIFY(w.closeTab(w.indexOfView(recovered), false));
        QVERIFY(closeWindow(w));
    }
    QVERIFY(p.copies().isEmpty());
    MainWindow w(true);
    QTRY_VERIFY(!w.isOpeningFile());
    QCOMPARE(w.tabCount(), 2);
    QCOMPARE(w.viewAt(0)->document()->allBytes(), QByteArray("one"));
    QVERIFY(!w.viewAt(0)->document()->isModified());
    QCOMPARE(w.viewAt(1)->document()->allBytes(), QByteArray("external update"));
}

void IntegrationTests::test_workspace_paged_and_isolation() {
    Profile p;
    const auto path = p.path("log.txt");
    const auto original = QByteArray("abc123\n").repeated(200000);
    QVERIFY(putText(path, original));
    {
        MainWindow a(true);
        FileLimits limits;
        limits.forcePaged = true;
        QVERIFY(a.openFile(path, false, limits));
        auto doc = a.currentScintillaView()->scintillaDocument();
        doc->navigate(ScintillaDocument::PageAction::Jump, 350000);
        QTRY_COMPARE(doc->pageStart(), 350000);
        doc->setByteSelection(5, 5);
        doc->insertUtf8AtCaret("EDIT");
        QSignalSpy saved(a.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
        QTRY_VERIFY(!saved.isEmpty());
        QCOMPARE(p.copies().size(), 1);
        QVERIFY(p.copies().first().endsWith(".ltdiff"));
        QVERIFY(QFileInfo(p.path("data/workspace/" + p.copies().first())).size() < 1024);
        MainWindow b(true);
        QVERIFY(!b.isOpeningFile() && b.currentView()->document()->isUntitled());
        QVERIFY(putText(p.path("other.txt"), "other"));
        QVERIFY(b.openFile(p.path("other.txt"), false));
        QVERIFY(closeWindow(b));
    }
    SerialTaskQueue::waitForRetiredWorkers();
    NullUserInteraction discard;
    MainWindow w(true);
    w.setUserInteraction(&discard);
    QTRY_VERIFY(!w.isOpeningFile());
    QCOMPARE(w.tabCount(), 2);
    const int index = w.viewAt(0)->document()->filePath() == path ? 0 : 1;
    auto doc = w.scintillaViewAt(index)->scintillaDocument();
    QVERIFY(doc->isPaged() && doc->isModified());
    QCOMPARE(doc->pageStart(), 350000);
    QCOMPARE(doc->selection().caretByte, 9);
    QCOMPARE(doc->pagedSnapshot()->read(350005, 4), QByteArray("EDIT"));
    QCOMPARE(readText(path), original);
    QVERIFY(closeWindow(w));
    QVERIFY(p.copies().isEmpty());
}

void IntegrationTests::test_workspace_encoding_and_disable() {
    Profile p;
    const auto path = p.path("encoding.txt");
    QVERIFY(putText(path, "ABCD"));
    {
        MainWindow w(true);
        FileLimits limits;
        limits.requestedEncoding = "UTF-16LE";
        QVERIFY(w.openFile(path, false, limits));
        QCOMPARE(w.currentView()->document()->encoding().name, QString("UTF-16LE"));
        QVERIFY(closeWindow(w));
    }
    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.currentView()->document()->encoding().name, QString("UTF-16LE"));
        auto settings = w.appSettings();
        settings.restoreWorkspace = false;
        w.setAppSettings(settings, true);
        w.createNewTab("独立草稿", "note", false);
        QVERIFY(closeWindow(w));
    }
    MainWindow w(true);
    QVERIFY(!w.appSettings().restoreWorkspace);
    QVERIFY(!w.isOpeningFile());
    QCOMPARE(w.tabCount(), 1);
    QCOMPARE(w.currentView()->document()->allBytes(), QByteArray("note"));
}

void IntegrationTests::test_workspace_isolates_unavailable_copies() {
    Profile p;
    const auto source = p.path("source.log");
    const auto other = p.path("other.txt");
    QVERIFY(putText(source, "source") && putText(other, "other"));
    {
        MainWindow w(true);
        FileLimits limits;
        limits.forcePaged = true;
        auto* log = w.openFile(source, false, limits);
        QVERIFY(log);
        log->insertUtf8AtCaret("prefix");
        QVERIFY(putText(source, "external edit"));
        auto* v = w.openFile(other, false);
        QVERIFY(v);
        v->insertUtf8AtCaret("modified ");
        QSignalSpy saved(w.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 5000);
        QCOMPARE(p.copies().size(), 1);
        QVERIFY(p.copies().first().endsWith(".utf8"));
    }
    SerialTaskQueue::waitForRetiredWorkers();
    const auto damaged = p.path("data/workspace/" + p.copies().first());
    QVERIFY(putText(damaged, "tampered other"));
    QVERIFY(QFile::remove(source));
    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.tabCount(), 1);
        QCOMPARE(w.currentView()->document()->allBytes(), QByteArray("other"));
        QVERIFY(!w.currentView()->document()->isModified());
        // 关闭该标签后，已隔离的损坏副本不应在下次启动重新打开该文件，且副本本身仍保留。
        QVERIFY(w.closeTab(0, false));
        QVERIFY(closeWindow(w));
    }
    QCOMPARE(readText(damaged), QByteArray("tampered other"));
    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        auto* isolated = w.findChild<QMenu*>("isolatedCopiesMenu");
        QVERIFY(isolated && isolated->menuAction()->isVisible());
        QVERIFY(isolated->actions().last()->text().contains(QFileInfo(damaged).fileName()));
        QCOMPARE(w.tabCount(), 1);
        QVERIFY(w.currentView()->document()->isUntitled());
        QVERIFY(closeWindow(w));
    }
    QCOMPARE(readText(damaged), QByteArray("tampered other"));
    // 孤儿副本（未被清单引用且无其他活跃窗口）在启动认领时被清理。
    const auto orphan = p.path("data/workspace/" + WorkspaceStore::newName(false));
    QVERIFY(putText(orphan, "orphan"));
    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        QVERIFY(closeWindow(w));
    }
    QVERIFY(!QFile::exists(orphan));
    QCOMPARE(readText(damaged), QByteArray("tampered other"));
    // 损坏的 recent.json 不应被新记录静默清空覆盖。
    const auto recentPath = p.path("data/workspace/recent.json");
    QVERIFY(putText(recentPath, "{corrupt"));
    QVERIFY(WorkspaceStore().updateRecent(other));
    const QDir workspace(p.path("data/workspace"));
    const auto recentCopies = workspace.entryList({"recent.json.corrupt-*.bak"}, QDir::Files);
    QCOMPARE(recentCopies.size(), 1);
    QCOMPARE(readText(workspace.filePath(recentCopies.first())), QByteArray("{corrupt"));
    QVERIFY(WorkspaceStore().recentFiles().contains(other));
    const auto manifest = p.path("data/workspace/sessions.json");
    QVERIFY(putText(manifest, "{invalid"));
    {
        MainWindow w(true);
        QVERIFY(!w.isOpeningFile());
        QVERIFY(closeWindow(w));
    }
    const auto copies = workspace.entryList({"sessions.json.corrupt-*.bak"}, QDir::Files);
    QCOMPARE(copies.size(), 1);
    QCOMPARE(readText(workspace.filePath(copies.first())), QByteArray("{invalid"));
    QCOMPARE(readText(damaged), QByteArray("tampered other"));
    QVERIFY(WorkspaceStore().recoveryPath("../../other.txt").isEmpty());
}

void IntegrationTests::test_workspace_reopen_split_and_close_edge_cases() {
    Profile p;
    const auto first = p.path("a.txt"), second = p.path("b.txt");
    QVERIFY(putText(first, QByteArray("\xff\xfe" "A\0B\0", 6)));
    QVERIFY(putText(second, "second"));
    {
        MainWindow w(true);
        auto* a = w.openFile(first, false);
        QVERIFY(a);
        QCOMPARE(a->document()->encoding().name, QString("UTF-16LE"));
        auto* b = w.openFile(second, false);
        QVERIFY(b);
        // 分屏切换焦点时，固定标签菜单状态应随活动窗格同步。
        w.setCurrentTabIndex(0);
        auto* pin = w.findChild<QAction*>("file.pin_tab");
        QVERIFY(pin);
        pin->trigger();
        QVERIFY(pin->isChecked());
        w.editorTools()->split(Qt::Horizontal, 1);
        w.editorTools()->activateSplit(true);
        QVERIFY(!pin->isChecked());
        w.editorTools()->activateSplit(false);
        QVERIFY(pin->isChecked());
        w.editorTools()->unsplit();
        // 取消固定并关闭后，原件外部改写为 UTF-8，Ctrl+Shift+T 仍应成功重开。
        pin->trigger();
        QVERIFY(!pin->isChecked());
        QVERIFY(w.closeTab(0, false));
        QVERIFY(putText(first, "utf8 now"));
        auto* reopen = w.findChild<QAction*>("file.reopen_closed");
        QVERIFY(reopen && reopen->isEnabled());
        reopen->trigger();
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.currentView()->document()->filePath(), first);
        QCOMPARE(w.currentView()->document()->encoding().name, QString("UTF-8"));
        QCOMPARE(w.currentView()->document()->allBytes(), QByteArray("utf8 now"));
        // 占用 sessions.lock 模拟关窗提交失败，NullUserInteraction 不应弹出阻塞对话框。
        NullUserInteraction nonInteractive;
        w.setUserInteraction(&nonInteractive);
        {
            const auto path = p.path("data/workspace/sessions.lock");
#ifdef _WIN32
            // Windows 使用独占句柄，释放后锁文件仍可存在。
            DraftFileLock lock(path, 0);
            QVERIFY(lock.isLocked());
#else
            QLockFile lock(path);
            QVERIFY(lock.tryLock());
#endif
            QVERIFY(!closeWindow(w));
        }
        QVERIFY(closeWindow(w));
    }
    // 禁用恢复后启动会清理旧普通会话，重新开启恢复不会复活历史标签。
    {
        auto settings = AppSettingsStore::load();
        settings.restoreWorkspace = false;
        QVERIFY(AppSettingsStore::save(settings));
        MainWindow w(true);
        QVERIFY(!w.isOpeningFile());
        settings.restoreWorkspace = true;
        w.setAppSettings(settings, true);
        QVERIFY(closeWindow(w));
    }
    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.tabCount(), 1);
        QVERIFY(w.currentView()->document()->isUntitled());
        QVERIFY(w.openFile(first, false));
        QVERIFY(closeWindow(w));
    }
    // 恢复尚在进行中即直接析构窗口，不应在析构期间崩溃或重建标签。
    {
        MainWindow w(true);
        QVERIFY(w.isOpeningFile());
    }
}

void IntegrationTests::test_workspace_handoff_crash_no_duplicate() {
    const auto phase = qEnvironmentVariable("LITETEXT_TEST_HANDOFF_PHASE");
    const auto childDir = qEnvironmentVariable("LITETEXT_TEST_HANDOFF_PROFILE");
    if (!phase.isEmpty() && !childDir.isEmpty()) {
        AppPaths::setPortableBaseDir(childDir);
        if (phase == "1") {
            MainWindow w(true);
            auto* v = w.openFile(QDir(childDir).filePath("two.txt"), false);
            QVERIFY(v);
            v->setByteSelection(3, 3);
            v->insertUtf8AtCaret("recovered");
            QSignalSpy saved(w.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
            QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 8000);
            std::_Exit(27);
        }
        if (phase == "2") {
            // 模拟交接竞态窗口：草稿刚落盘（draftsFlushed）而工作区尚未提交新清单即崩溃。
            MainWindow w(true);
            QObject::connect(w.draftController(), &DraftSessionController::draftsFlushed, &w, [&] {
                for (int i = 0; i < w.tabCount(); ++i) {
                    auto* v = w.viewAt(i);
                    if (v && v->document()->isUntitled() && v->isDraftSynced() &&
                        v->draftId().startsWith("draft_recovery_")) {
                        std::_Exit(28);
                    }
                }
            });
            QTRY_VERIFY_WITH_TIMEOUT(false, 8000);
        }
    }

    Profile p;
    const auto two = p.path("two.txt");
    QVERIFY(putText(two, "two"));

    auto runChild = [&](const char* step, int expectedExit) {
        QProcess child;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("LITETEXT_TEST_HANDOFF_PROFILE", p.dir.path());
        env.insert("LITETEXT_TEST_HANDOFF_PHASE", step);
        child.setProcessEnvironment(env);
        child.start(QCoreApplication::applicationFilePath(),
            {"--suite", "integration", "test_workspace_handoff_crash_no_duplicate"});
        QVERIFY(child.waitForFinished(15000));
        QCOMPARE(child.exitCode(), expectedExit);
    };

    // 1. 首次崩溃：产生 two.txt 的恢复副本，随后外部改写 two.txt 触发独立恢复标签。
    runChild("1", 27);
    QCOMPARE(p.copies().size(), 1);
    const auto copyName = p.copies().first();
    const auto expectedDraftId = QStringLiteral("draft_recovery_") + copyName.left(32);
    QVERIFY(putText(two, "external update"));

    // 2. 第二次崩溃：草稿仓库已落盘 draft_recovery_<stem>，但工作区清单仍保留旧 copy。
    runChild("2", 28);
    QCOMPARE(p.copies(), QStringList{copyName});
    QVERIFY(QFile::exists(p.path("data/temp_drafts/" + expectedDraftId + ".ltdraft")));

    // 3. 再次启动（原件仍为外部改写状态）：只应还原出 1 份恢复副本，不能重复生成两份。
    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        int recoveryTabs = 0;
        for (int i = 0; i < w.tabCount(); ++i) {
            auto* v = w.viewAt(i);
            if (v->document()->isUntitled() && v->document()->allBytes() == QByteArray("tworecovered")) {
                ++recoveryTabs;
                QCOMPARE(v->draftId(), expectedDraftId);
            }
        }
        QCOMPARE(recoveryTabs, 1);
        QSignalSpy saved(w.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 5000);
        QVERIFY(p.copies().isEmpty());
        QVERIFY(closeWindow(w));
    }

    // 4. 原件 stamp 仍一致且工作区清单同时残留旧 copy 条目与 draft 条目：
    //    原件标签必须保持未修改，不得把旧 copy 再次套用到原件上，恢复副本仍只出现 1 份。
    Profile p2;
    const auto one = p2.path("one.txt");
    QVERIFY(putText(one, "one"));
    {
        MainWindow w(true);
        auto* v = w.openFile(one, false);
        QVERIFY(v);
        v->setByteSelection(3, 3);
        v->insertUtf8AtCaret(" edited");
        QSignalSpy saved(w.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 5000);
    }
    SerialTaskQueue::waitForRetiredWorkers();
    QCOMPARE(p2.copies().size(), 1);
    const auto copy2 = p2.copies().first();
    const auto draft2 = QStringLiteral("draft_recovery_") + copy2.left(32);
    // 手工把该副本落盘为同名交接草稿，并在 sessions.json 中同时放入原件干净项、旧 copy 项与 draft 项。
    {
        DraftStore store(p2.path("data/temp_drafts"));
        QVERIFY(store.saveDraftContent(draft2, "one edited"));
        DraftSession ds;
        DraftEntry de;
        de.draftId = draft2;
        de.title = QStringLiteral("one.txt（恢复副本）");
        ds.drafts.push_back(de);
        QVERIFY(store.saveSession(ds));
    }
    const auto manifestPath = p2.path("data/workspace/sessions.json");
    auto root = JsonConfigStore::readObject(manifestPath);
    QVERIFY(root.has_value());
    auto windows = root->value("windows").toObject();
    QVERIFY(!windows.isEmpty());
    const auto winId = windows.keys().first();
    auto entries = windows.value(winId).toArray();
    QCOMPARE(entries.size(), 1);
    auto cleanEntry = entries.at(0).toObject();
    cleanEntry.remove("copy");
    cleanEntry.remove("sha256");
    cleanEntry.remove("size");
    cleanEntry.remove("marked");
    entries.prepend(cleanEntry);
    entries.append(QJsonObject{{"draft", draft2}, {"active", true}});
    windows.insert(winId, entries);
    root->insert("windows", windows);
    QVERIFY(JsonConfigStore::writeObject(manifestPath, *root));

    {
        MainWindow w(true);
        QTRY_VERIFY(!w.isOpeningFile());
        QCOMPARE(w.tabCount(), 2);
        int cleanFileTabs = 0, recoveryDraftTabs = 0;
        for (int i = 0; i < w.tabCount(); ++i) {
            auto* v = w.viewAt(i);
            if (!v->document()->isUntitled()) {
                ++cleanFileTabs;
                QCOMPARE(v->document()->filePath(), one);
                QCOMPARE(v->document()->allBytes(), QByteArray("one"));
                QVERIFY(!v->document()->isModified());
            } else {
                ++recoveryDraftTabs;
                QCOMPARE(v->draftId(), draft2);
                QCOMPARE(v->document()->allBytes(), QByteArray("one edited"));
            }
        }
        QCOMPARE(cleanFileTabs, 1);
        QCOMPARE(recoveryDraftTabs, 1);
        QVERIFY(closeWindow(w));
    }
    QVERIFY(p2.copies().isEmpty());
}

void IntegrationTests::test_workspace_large_snapshot() {
    Profile p;
    const auto path = p.path("big.txt");
    const int lines = qEnvironmentVariableIsSet("LITETEXT_PHASE_BENCH") ? 1000000 : 100000;
    const auto input = (QByteArray(99, 'A') + "\n").repeated(lines);
    QVERIFY(putText(path, input));
    {
        MainWindow w(true);
        auto* view = w.openFile(path, false);
        QVERIFY(view);
        view->insertUtf8AtCaret("x");
        QSignalSpy saved(w.findChild<WorkspaceController*>(), &WorkspaceController::checkpointSaved);
        QElapsedTimer watch;
        watch.start();
        QTRY_VERIFY_WITH_TIMEOUT(!saved.isEmpty(), 8000);
        qInfo("workspaceBytes=%lld backupMs=%lld", qint64(input.size()), watch.elapsed());
        const auto names = p.copies();
        QCOMPARE(names.size(), 1);
        view->setByteSelection(32, 18);
        QTRY_VERIFY_WITH_TIMEOUT(saved.size() >= 2, 5000);
        QCOMPARE(p.copies(), names);
    }
    SerialTaskQueue::waitForRetiredWorkers();
    QElapsedTimer watch;
    watch.start();
    MainWindow w(true);
    QTRY_VERIFY_WITH_TIMEOUT(!w.isOpeningFile(), 10000);
    qInfo("workspaceRestoreMs=%lld", watch.elapsed());
    QCOMPARE(w.currentView()->document()->allBytes(), "x" + input);
    QCOMPARE(w.currentView()->document()->selection().caretByte, 18);
    QVERIFY(w.currentView()->document()->isModified());
    QVERIFY(saveAndWait(w, [&] { return w.saveCurrentDocument(false); }));
    QVERIFY(closeWindow(w));
    QCOMPARE(readText(path), "x" + input);
    QVERIFY(p.copies().isEmpty());
}

} // namespace litetext
