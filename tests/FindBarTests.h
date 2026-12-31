#pragma once

#include "core/text/ReplaceOrchestrator.h"
#include "ui/MainWindow.h"
#include "ui/editor/EditorTools.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/theme/ThemeManager.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QCheckBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

class FindBarTests : public QObject {
    Q_OBJECT
private:
    static bool highlighted(ScintillaEditorView* view, int64_t position, bool current = false) {
        return view->send(SCI_INDICATORVALUEAT,
            current ? ScintillaEditorView::kCurrentSearchMatchIndicator : ScintillaEditorView::kSearchMatchIndicator,
            position) != 0;
    }
    static QPushButton* countButton(FindReplaceBar* bar) {
        return bar->findChild<QPushButton*>(QStringLiteral("findCountButton"));
    }

private slots:
    void test_regular_tab_search_yields_and_cancels() {
        MainWindow window(false);
        auto* first = window.currentView();
        auto* large = window.createNewTab({}, QByteArray(4 * 1024 * 1024, 'a') + "needle", true);
        window.setCurrentTabIndex(0);
        auto* bar = window.findReplaceBar();
        bar->openFind("needle");
        bar->setAllTabs(true);
        bar->findNextAction();
        QCOMPARE(window.currentView(), first);
        bar->setQueryText("missing");
        bar->findNextAction();
        QTRY_VERIFY_WITH_TIMEOUT(bar->matchStatusText().contains("未找到"), 5000);
        QCOMPARE(window.currentView(), first);
        bar->setQueryText("needle");
        bar->findNextAction();
        QTRY_COMPARE_WITH_TIMEOUT(window.currentView(), large, 5000);
        QCOMPARE(large->document()->selection().startByte, 4 * 1024 * 1024);
        large->setInitialContent(QByteArray(256 * 1024 - 1, 'a') + QStringLiteral("K中").toUtf8() +
                                 QByteArray(300000, 'a'), true);
        bar->setQueryText(QStringLiteral("k中"));
        bar->setMatchCase(false);
        large->setByteSelection(0, 0);
        bar->findNextAction();
        QTRY_COMPARE(large->document()->selection().selectedBytes(), 6);
        large->setByteSelection(large->document()->byteLength(), large->document()->byteLength());
        bar->findPreviousAction();
        QTRY_COMPARE(large->document()->selection().startByte, 256 * 1024 - 1);
        QCOMPARE(large->document()->selection().selectedBytes(), 6);
    }

    void test_all_tabs_scope_navigation_and_count() {
        MainWindow window(false);
        window.show();
        auto* first = window.currentScintillaView();
        first->setInitialContent("foo foo", true);
        auto* miss = window.createNewTab({}, "other", true);
        miss->setByteSelection(1, 4);
        auto* last = window.createNewTab({}, "a FOO foo", true);
        last->setByteSelection(9, 9);
        window.setCurrentTabIndex(0);
        first->setByteSelection(4, 7);
        auto* bar = window.findReplaceBar();
        bar->openFind("foo");
        auto* box = bar->findChild<QCheckBox*>("findAllTabs");
        QVERIFY(box && box->isVisible() && !box->isChecked());
        bar->findNextAction();
        QCOMPARE(window.currentTabIndex(), 0);
        QCOMPARE(first->document()->selection().startByte, 0);
        bar->setSelectionOnly(true);
        box->click();
        QVERIFY(bar->allTabs() && !bar->selectionOnly());
        bar->setSelectionOnly(true);
        QVERIFY(!bar->allTabs() && bar->selectionOnly());
        bar->setAllTabs(true);
        bar->setMatchCase(false);
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 4LL);
        bar->findNextAction();
        QCOMPARE(first->document()->selection().startByte, 4);
        bar->findNextAction();
        QCOMPARE(window.currentView(), last);
        QCOMPARE(last->document()->selection().startByte, 2);
        QCOMPARE(miss->document()->selection().selectedBytes(), 3);
        QVERIFY(highlighted(window.currentScintillaView(), 2, true));
        QVERIFY(!highlighted(first, 4, true));
        bar->findPreviousAction();
        QCOMPARE(window.currentTabIndex(), 0);
        QCOMPARE(first->document()->selection().startByte, 4);
        bar->findPreviousAction();
        bar->findPreviousAction();
        QCOMPARE(window.currentView(), last);
        QCOMPARE(last->document()->selection().startByte, 6);
        bar->findNextAction();
        QCOMPARE(window.currentTabIndex(), 0);
        QCOMPARE(first->document()->selection().startByte, 0);
        QCOMPARE(bar->cachedMatchCount(), 4LL);
        const auto scans = bar->matchScanDispatchCount();
        bar->openReplace();
        bar->setReplaceText("bar");
        QCOMPARE(bar->matchScanDispatchCount(), scans);
        QVERIFY(bar->previewStatusText().contains("4"));
        last->setInitialContent("foo", true);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 3LL);
        QVERIFY(window.closeTab(2, false));
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->setQueryText("absent");
        bar->findNextAction();
        QCOMPARE(window.currentTabIndex(), 0);
        QCOMPARE(first->document()->selection().selectedBytes(), 3);
        QVERIFY(bar->matchStatusText().contains(QStringLiteral("未找到")));
    }

    void test_all_tabs_replace_one_and_all_skip_read_only_and_undo_per_tab() {
        MainWindow window(false);
        auto* first = window.currentView();
        first->setInitialContent("k", true);
        auto* middle = window.createNewTab({}, "none", true);
        const auto original = QStringLiteral("K K").toUtf8();
        auto* last = window.createNewTab({}, original, true);
        auto* locked = window.createNewTab({}, "k", true);
        locked->setReadOnlyMode(true);
        auto* bar = window.findReplaceBar();
        bar->openReplace("k");
        bar->setMatchCase(false);
        bar->setReplaceText("X");
        bar->setAllTabs(true);
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 4LL);
        bar->replaceOneAction();
        QCOMPARE(window.currentView(), first);
        QCOMPARE(first->document()->selection().selectedBytes(), 1);
        QCOMPARE(bar->cachedMatchCount(), 4LL);
        bar->replaceOneAction();
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(first->document()->allBytes(), QByteArray("X"));
        QCOMPARE(window.currentView(), last);
        QCOMPARE(last->document()->selection().selectedBytes(), 3);
        QCOMPARE(last->document()->allBytes(), original);
        first->document()->undo();
        window.setCurrentTabIndex(3);
        bar->setReplaceText("");
        bar->replaceAllAction();
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(bar->lastReplacementCount(), 3LL);
        QCOMPARE(window.currentView(), locked);
        QCOMPARE(locked->document()->allBytes(), QByteArray("k"));
        QCOMPARE(first->document()->allBytes(), QByteArray());
        QCOMPARE(last->document()->allBytes(), QByteArray(" "));
        QVERIFY(!middle->document()->isModified());
        QVERIFY(bar->matchStatusText().contains(QStringLiteral("跳过 1 个只读")));
        first->document()->undo();
        QCOMPARE(first->document()->allBytes(), QByteArray("k"));
        QCOMPARE(last->document()->allBytes(), QByteArray(" "));
        last->document()->undo();
        QCOMPARE(last->document()->allBytes(), original);
        bar->setAllTabs(false);
        window.setCurrentTabIndex(0);
        bar->replaceAllAction();
        QCOMPARE(first->document()->allBytes(), QByteArray());
        QCOMPARE(last->document()->allBytes(), original);
    }

    void test_all_tabs_paged_full_file_navigation_replace_and_undo() {
        QTemporaryDir dir;
        QFile file(dir.filePath("paged.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const auto original = QByteArray("line\n").repeated(80000) + "NEEDLE\n";
        QCOMPARE(file.write(original), original.size());
        file.close();
        MainWindow window(false);
        auto* first = window.currentView();
        first->setInitialContent("needle", true);
        FileLimits limits;
        limits.forcePaged = true;
        QVERIFY(window.openFile(file.fileName(), false, limits));
        auto paged = window.currentScintillaView()->scintillaDocument();
        QVERIFY(paged->isPaged() && !paged->allBytes().contains("NEEDLE"));
        window.setCurrentTabIndex(0);
        first->setByteSelection(0, 6);
        auto* bar = window.findReplaceBar();
        bar->openReplace("needle");
        bar->setMatchCase(false);
        bar->setAllTabs(true);
        bar->setReplaceText("hit");
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 2LL);
        bar->findNextAction();
        QTRY_COMPARE(paged->selection().selectedBytes(), 6);
        QCOMPARE(window.currentTabIndex(), 1);
        QCOMPARE(paged->pageStart() + paged->selection().startByte, original.size() - 7);
        bar->findNextAction();
        QTRY_COMPARE(window.currentTabIndex(), 0);
        bar->findPreviousAction();
        QTRY_COMPARE(window.currentTabIndex(), 1);
        bar->findPreviousAction();
        QTRY_COMPARE(window.currentTabIndex(), 0);
        bar->replaceAllAction();
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(bar->lastReplacementCount(), 2LL);
        QCOMPARE(first->document()->allBytes(), QByteArray("hit"));
        QCOMPARE(paged->pagedSnapshot()->read(original.size() - 7, 4), QByteArray("hit\n"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), original);
        file.close();
        paged->undo();
        QCOMPARE(paged->pagedSnapshot()->read(0, original.size()), original);
    }

    void test_all_tabs_cancel_and_invalidate_pending_work() {
        MainWindow window(false);
        auto* first = window.currentView();
        const auto original = QByteArray("foo\n").repeated(50000);
        first->setInitialContent(original, true);
        auto* last = window.createNewTab({}, "foo", true);
        auto* bar = window.findReplaceBar();
        bar->openReplace("foo");
        bar->setAllTabs(true);
        bar->setReplaceText("updated");
        bar->countMatchesAction();
        QVERIFY(bar->isCountingInBackground());
        bar->countMatchesAction();
        QVERIFY(!bar->isCountingInBackground());
        bar->replaceAllAction();
        QVERIFY(bar->isReplacing());
        bar->replaceAllAction();
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(first->document()->allBytes(), original);
        QCOMPARE(last->document()->allBytes(), QByteArray("foo"));
        QSignalSpy interrupted(bar, &FindReplaceBar::tabReplacementInterrupted);
        bar->replaceAllAction();
        last->setInitialContent("edited foo", true);
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(last->document()->allBytes(), QByteArray("edited foo"));
        QCOMPARE(bar->lastReplacementCount(), 50000LL);
        QCOMPARE(interrupted.count(), 1);
        QVERIFY(bar->matchStatusText().contains(QStringLiteral("已停止")));
        first->document()->undo();
        QCOMPARE(first->document()->allBytes(), original);
        bar->countMatchesAction();
        QVERIFY(window.closeTab(0, false));
        QVERIFY(!bar->isCountingInBackground());
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 1LL);
    }

    void test_all_tabs_split_shortcuts_and_reopen() {
        MainWindow window(false);
        window.show();
        window.activateWindow();
        QTRY_VERIFY(window.isActiveWindow());
        auto* first = window.currentScintillaView();
        first->setInitialContent("a", true);
        auto* second = window.createNewTab({}, "aa", true);
        window.editorTools()->split(Qt::Horizontal, 1);
        auto* right = window.editorTools()->secondView();
        QVERIFY(right);
        right->focusEditor();
        QTRY_COMPARE(window.currentScintillaView(), right);
        QTest::keyClick(right, Qt::Key_F, Qt::ControlModifier);
        auto* bar = window.findReplaceBar();
        QTRY_VERIFY(bar->isVisible());
        bar->setQueryText("a");
        bar->setAllTabs(true);
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 3LL);
        QTest::keyClick(bar, Qt::Key_H, Qt::ControlModifier);
        QVERIFY(bar->allTabs());
        bar->setReplaceText("aa");
        bar->replaceAllAction();
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(bar->lastReplacementCount(), 3LL);
        QCOMPARE(first->document()->allBytes(), QByteArray("aa"));
        QCOMPARE(second->document()->allBytes(), QByteArray("aaaa"));
        right->setByteSelection(3, 4);
        QTest::keyClick(bar, Qt::Key_F3);
        QTRY_COMPARE(window.currentScintillaView(), first);
        QTest::keyClick(bar, Qt::Key_F3, Qt::ShiftModifier);
        QTRY_COMPARE(window.currentView(), second);
        QCOMPARE(second->document()->selection().startByte, 3);
        QTest::keyClick(bar, Qt::Key_Escape);
        QVERIFY(bar->isHidden());
        QVERIFY(!bar->allTabs());
        bar->openReplace();
        QVERIFY(!bar->allTabs());
    }

    void test_all_tabs_close_resets_hidden_f3_and_tab_move_cancels_pending_work() {
        MainWindow window(false);
        window.show();
        auto* first = window.currentScintillaView();
        first->setInitialContent("foo bar foo", true);
        auto* second = window.createNewTab({}, "foo", true);
        window.setCurrentTabIndex(0);
        auto* bar = window.findReplaceBar();
        bar->openFind("foo");
        bar->setAllTabs(true);
        QVERIFY(bar->allTabs());
        QTest::keyClick(bar, Qt::Key_Escape);
        QVERIFY(bar->isHidden());
        QVERIFY(!bar->allTabs());
        first->setByteSelection(8, 11);
        bar->findNextAction();
        QCOMPARE(window.currentView(), first);
        QCOMPARE(first->document()->selection().startByte, 0);

        const auto big = QByteArray("foo\n").repeated(50000);
        first->setInitialContent(big, true);
        auto* tabWidget = window.findChild<QTabWidget*>();
        QVERIFY(tabWidget && tabWidget->tabBar());
        bar->openReplace("foo");
        bar->setAllTabs(true);
        bar->setReplaceText("bar");
        bar->countMatchesAction();
        QVERIFY(bar->isCountingInBackground());
        tabWidget->tabBar()->moveTab(0, 1);
        QVERIFY(!bar->isCountingInBackground());
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE(bar->cachedMatchCount(), 50001LL);

        QTemporaryDir dir;
        QFile pagedFile(dir.filePath("paged-move.txt"));
        QVERIFY(pagedFile.open(QIODevice::WriteOnly));
        const auto pagedBytes = QByteArray("line\n").repeated(80000) + "NEEDLE\n";
        QCOMPARE(pagedFile.write(pagedBytes), pagedBytes.size());
        pagedFile.close();
        FileLimits limits;
        limits.forcePaged = true;
        QVERIFY(window.openFile(pagedFile.fileName(), false, limits));
        auto* tail = window.createNewTab({}, "NEEDLE", true);
        window.setCurrentTabIndex(0);
        bar->setQueryText("NEEDLE");
        bar->findNextAction();
        tabWidget->tabBar()->moveTab(0, 1);
        QTest::qWait(50);
        QCOMPARE(window.currentTabIndex(), 1);
        bar->findNextAction();
        QTRY_COMPARE(window.currentTabIndex(), 2);
        QTRY_COMPARE(window.currentView()->document()->selection().selectedBytes(), 6);
        bar->findNextAction();
        QTRY_COMPARE(window.currentView(), tail);

        window.setCurrentTabIndex(0);
        bar->setQueryText("foo");
        bar->replaceAllAction();
        QVERIFY(bar->isReplacingAllTabs());
        QVERIFY(!window.saveDocumentAs(second, dir.filePath("blocked.txt"), false));
        QVERIFY(!window.saveDocumentAs(tail, dir.filePath("blocked2.txt"), false));
        tabWidget->tabBar()->moveTab(0, 1);
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(first->document()->allBytes(), big);
        QCOMPARE(second->document()->allBytes(), QByteArray("foo"));
    }

    void test_all_tabs_paged_saving_guards_destructor_safety_and_count_abort() {
        QTemporaryDir dir;
        QFile file(dir.filePath("saving-paged.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const auto original = QByteArray("line\n").repeated(80000) + "NEEDLE\n";
        QCOMPARE(file.write(original), original.size());
        file.close();
        MainWindow window(false);
        auto* first = window.currentView();
        first->setInitialContent("needle", true);
        FileLimits limits;
        limits.forcePaged = true;
        QVERIFY(window.openFile(file.fileName(), false, limits));
        auto paged = window.currentScintillaView()->scintillaDocument();
        QVERIFY(paged->isPaged() && !paged->allBytes().contains("NEEDLE"));
        window.setCurrentTabIndex(0);
        first->setByteSelection(0, 6);
        paged->lockPagedSave(true);
        const auto unlock = qScopeGuard([&]() { paged->lockPagedSave(false); });
        auto* bar = window.findReplaceBar();
        bar->openReplace("needle");
        bar->setMatchCase(false);
        bar->setAllTabs(true);
        bar->setReplaceText("hit");
        bar->findNextAction();
        QTRY_COMPARE(window.currentTabIndex(), 1);
        QVERIFY(bar->matchStatusText().contains(QStringLiteral("正在保存")));
        window.setCurrentTabIndex(0);
        bar->replaceAllAction();
        QTRY_VERIFY(!bar->isReplacing());
        QCOMPARE(bar->lastReplacementCount(), 1LL);
        QVERIFY(bar->matchStatusText().contains(QStringLiteral("正在保存")));
        QVERIFY(!bar->matchStatusText().contains(QStringLiteral("只读")));
        QCOMPARE(first->document()->allBytes(), QByteArray("hit"));
        first->document()->undo();
        paged->lockPagedSave(false);

        const auto large = QByteArray("foo\n").repeated(50000);
        first->setInitialContent("foo", true);
        auto* extra = window.createNewTab({}, large, true);
        window.setCurrentTabIndex(0);
        {
            auto detached = std::make_unique<FindReplaceBar>(nullptr, &window);
            QSignalSpy interrupted(detached.get(), &FindReplaceBar::tabReplacementInterrupted);
            QEventLoop loop;
            QObject::connect(window.scintillaViewAt(0), &ScintillaEditorView::documentStateChanged, &loop, [&]() {
                if (first->document()->allBytes() == QByteArray("bar")) loop.quit();
            });
            detached->setTargetView(first);
            detached->openReplace("foo");
            detached->setAllTabs(true);
            detached->setReplaceText("bar");
            detached->replaceAllAction();
            if (first->document()->allBytes() != QByteArray("bar")) loop.exec();
            QCOMPARE(first->document()->allBytes(), QByteArray("bar"));
            QVERIFY(detached->isReplacingAllTabs());
            detached.reset();
            QCOMPARE(interrupted.count(), 0);
        }
        QVERIFY(!extra->document()->isApplyingReplacement());
        QCOMPARE(extra->document()->allBytes(), large);

        struct ShortReadDoc final : IDocument {
            uint64_t docId() const override { return 999999; }
            uint64_t contentVersion() const override { return 1; }
            TextLanguage languageSelection() const override { return TextLanguage::PlainText; }
            TextLanguage effectiveLanguage() const override { return TextLanguage::PlainText; }
            void setLanguage(TextLanguage) override {}
            QString filePath() const override { return {}; }
            QString displayName() const override { return QStringLiteral("short"); }
            EncodingInfo encoding() const override { return {}; }
            bool isModified() const override { return false; }
            bool isReadOnly() const override { return false; }
            int64_t byteLength() const override { return 64; }
            int64_t lineCount() const override { return 1; }
            QByteArray readRange(int64_t, int64_t) const override { return {}; }
            QByteArray lineBytes(int64_t) const override { return {}; }
            SelectionRange selection() const override { return {}; }
            bool replaceRange(int64_t, int64_t, const QByteArray&, uint64_t) override { return false; }
            void beginUndoAction() override {}
            void endUndoAction() override {}
            bool canUndo() const override { return false; }
            bool canRedo() const override { return false; }
            void undo() override {}
            void redo() override {}
        } shortDoc;
        ReplaceOrchestrator orchestrator;
        QSignalSpy countDone(&orchestrator, &ReplaceOrchestrator::countFinished);
        MatchCountRequest req;
        req.docId = shortDoc.docId();
        req.docVersion = shortDoc.contentVersion();
        req.query = QStringLiteral("foo");
        orchestrator.start(&shortDoc, nullptr, std::move(req), shortDoc.byteLength());
        QTRY_COMPARE(countDone.count(), 1);
        const auto res = countDone.first().first().value<MatchCountResult>();
        QVERIFY(res.cancelled);
        QVERIFY(!res.error.isEmpty());
        QCOMPARE(orchestrator.phase(), ReplaceOrchestrator::Phase::Idle);
    }

    void test_highlights_remain_visible_with_find_focus_and_both_themes() {
        QTemporaryDir screenshots;
        QVERIFY(screenshots.isValid());
        auto& theme = ThemeManager::instance();
        const auto originalTheme = theme.selectedThemeId();
        const auto restoreTheme = qScopeGuard([&]() { theme.setThemeById(originalTheme); });
        MainWindow window(false);
        window.resize(1100, 650);
        window.show();
        auto* view = window.currentScintillaView();
        const auto text = QStringLiteral("Alpha alpha ALPHA\n中文查找：中文匹配，中文高亮。\n").toUtf8();
        view->setInitialContent(text, true);
        auto* bar = window.findReplaceBar();
        QVERIFY(bar->matchCase());
        bar->setMatchCase(false);
        bar->openFind(QStringLiteral("alpha"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 0) && highlighted(view, 6) && highlighted(view, 12), 2000);
        QCOMPARE(view->document()->selection().selectedBytes(), 0);
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        bar->findNextAction();
        QVERIFY(highlighted(view, 0, true));
        QVERIFY(!view->hasFocus());
        bar->findNextAction();
        QVERIFY(!highlighted(view, 0, true));
        QVERIFY(highlighted(view, 6, true));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        for (const auto& name : {QStringLiteral("light"), QStringLiteral("dark")}) {
            theme.setThemeById(name);
            bar->setQueryText(QStringLiteral("中文"));
            const auto first = text.indexOf(QStringLiteral("中文").toUtf8());
            QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, first), 2000);
            bar->findNextAction();
            bar->countMatchesAction();
            QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
            QTest::qWait(30);
            QVERIFY(window.grab().save(screenshots.path() +
                QStringLiteral("/find-highlight-%1.png").arg(name)));
        }
        QCOMPARE(view->document()->allBytes(), text);
        QVERIFY(!view->document()->isModified());
    }

    void test_count_is_explicit_and_editing_invalidates_without_recount() {
        MainWindow window(false);
        window.show();
        auto* view = window.currentScintillaView();
        view->setInitialContent("foo foo FOO", true);
        auto* bar = window.findReplaceBar();
        QVERIFY(bar->matchCase());
        bar->setMatchCase(false);
        bar->openReplace(QStringLiteral("foo"));
        auto* button = countButton(bar);
        QVERIFY(button);
        QTest::qWait(80);
        QCOMPARE(button->text(), QStringLiteral("计数"));
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        QTest::mouseClick(button, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        QCOMPARE(button->text(), QStringLiteral("计数：3"));
        bar->findNextAction();
        bar->findPreviousAction();
        bar->setReplaceText(QStringLiteral("新文本"));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(1));
        QCOMPARE(bar->cachedMatchCount(), 3LL);
        view->setByteSelection(0, 0);
        view->insertUtf8AtCaret("foo ");
        QTest::qWait(80);
        QCOMPARE(button->text(), QStringLiteral("计数"));
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(1));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 4LL, 2000);
        bar->setMatchCase(true);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        bar->setQueryText(QStringLiteral("not found"));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 0LL, 2000);
        QCOMPARE(button->text(), QStringLiteral("计数：0"));
        QVERIFY(!bar->matchStatusText().contains(QStringLiteral("第")));

        view->setInitialContent(QByteArray("x\n").repeated(200000), true);
        bar->setQueryText(QStringLiteral("x"));
        button->click();
        QVERIFY(bar->isCountingInBackground());
        QCOMPARE(button->text(), QStringLiteral("取消计数"));
        button->click();
        QVERIFY(!bar->isCountingInBackground());
        QTest::qWait(80);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(button->text(), QStringLiteral("计数"));
    }

    void test_async_selection_stays_inside_original_range() {
        for (const QByteArray& replacement : {QByteArray("xyz"), QByteArray("xy"), QByteArray("x")}) {
            MainWindow window(false);
            auto* view = window.currentScintillaView();
            QByteArray prefix("xy:prefix:");
            QByteArray middle(70000, 'a');
            middle += "xy";
            view->setInitialContent(prefix + middle + ":xy", true);
            view->setByteSelection(prefix.size(), prefix.size() + middle.size());
            auto* bar = window.findReplaceBar();
            bar->openReplace("xy");
            bar->setSelectionOnly(true);
            bar->setReplaceText(QString::fromUtf8(replacement));
            bar->replaceAllAction();
            QVERIFY(bar->isReplacing());
            bar->openFind("must not interrupt");
            QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing(), 5000);
            QCOMPARE(view->document()->allBytes(), prefix + QByteArray(70000, 'a') + replacement + ":xy");
            bar->setQueryText(QString::fromUtf8(replacement));
            bar->setReplaceText("done");
            bar->replaceAllAction();
            QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing(), 5000);
            QCOMPARE(view->document()->allBytes(), prefix + QByteArray(70000, 'a') + "done:xy");
        }
    }

    void test_unicode_folding_and_locked_selection_highlights_agree_with_count() {
        MainWindow window(false);
        window.show();
        auto* view = window.currentScintillaView();
        const auto text = QStringLiteral("k 外 K K k 外 k\nß ss\nﬃ ffi\n").toUtf8();
        view->setInitialContent(text, true);
        const auto first = text.indexOf(QStringLiteral("K").toUtf8());
        const auto last = text.indexOf(" k", first) + 2;
        view->setByteSelection(first, last);
        auto* bar = window.findReplaceBar();
        bar->setMatchCase(false);
        bar->openFind(QStringLiteral("k"));
        bar->setSelectionOnly(true);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, first), 2000);
        QVERIFY(!highlighted(view, 0));
        QVERIFY(!highlighted(view, text.lastIndexOf('k')));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        view->setByteSelection(0, 0);
        view->insertUtf8AtCaret("prefix ");
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, first + 7), 2000);
        QVERIFY(!highlighted(view, 7));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        bar->setSelectionOnly(false);
        for (const auto& query : {QStringLiteral("ss"), QStringLiteral("ffi")}) {
            bar->setQueryText(query);
            const auto folded = view->document()->allBytes().indexOf(
                (query == QStringLiteral("ss") ? QStringLiteral("ß") : QStringLiteral("ﬃ")).toUtf8());
            QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, folded), 2000);
            bar->countMatchesAction();
            QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 2000);
        }
    }

    void test_stale_counts_tab_switch_hide_and_close_clear_highlights() {
        MainWindow window(false);
        window.show();
        auto* first = window.currentScintillaView();
        first->setInitialContent("foo bar foo", true);
        auto* bar = window.findReplaceBar();
        bar->openFind(QStringLiteral("foo"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 0), 2000);
        bar->countMatchesAction();
        bar->setQueryText(QStringLiteral("bar"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 4), 2000);
        QTest::qWait(50);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QVERIFY(!highlighted(first, 0));
        auto* second = dynamic_cast<ScintillaEditorView*>(window.createNewTab({}, "bar bar", true));
        QVERIFY(second);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(second, 0), 2000);
        QVERIFY(!highlighted(first, 4));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 2000);
        window.setCurrentTabIndex(0);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 4), 2000);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QVERIFY(!highlighted(second, 0));
        bar->hide();
        QVERIFY(!highlighted(first, 4));
        bar->openFind();
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 4), 2000);
        bar->countMatchesAction();
        QVERIFY(window.closeTab(0, false));
        QTRY_COMPARE(window.currentView(), second);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(second, 0), 2000);
    }

    void test_scroll_rebuilds_only_visible_highlights() {
        MainWindow window(false);
        window.resize(1000, 600);
        window.show();
        auto* view = window.currentScintillaView();
        const QByteArray line("needle text\n");
        view->setInitialContent(line.repeated(10000), true);
        auto* bar = window.findReplaceBar();
        bar->openFind(QStringLiteral("needle"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 0), 2000);
        QVERIFY(!highlighted(view, line.size() * 9000));
        view->send(SCI_SETFIRSTVISIBLELINE, 9000);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, line.size() * 9000), 2000);
        QVERIFY(!highlighted(view, 0));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        QVERIFY(view->lastHighlightScanBytes() < 65536);
    }

    void test_100mb_single_line_highlighting_reads_only_horizontal_viewport() {
        MainWindow window(false);
        window.resize(1000, 600);
        window.show();
        auto* view = window.currentScintillaView();
        QByteArray text(100'000'000, 'x');
        text.replace(40, 6, "needle");
        text.replace(95'000'000, 6, "needle");
        view->setInitialContent(text, true);
        auto* bar = window.findReplaceBar();
        bar->setMatchCase(true);
        QElapsedTimer timer;
        timer.start();
        bar->openFind(QStringLiteral("needle"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 40), 3000);
        const auto initialMs = timer.nsecsElapsed() / 1e6;
        QVERIFY(!highlighted(view, 95'000'000));
        QVERIFY(view->lastHighlightScanBytes() < 65536);
        bar->findNextAction();
        bar->findNextAction();
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 95'000'000), 3000);
        QVERIFY(highlighted(view, 95'000'000, true));
        QVERIFY(!highlighted(view, 40));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        const auto scanBytes = view->lastHighlightScanBytes();
        QVERIFY(scanBytes < 65536);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 5000);
        qInfo("FindHighlight100MB initial=%.2fms viewportBytes=%lld fullCounts=%llu", initialMs,
            static_cast<long long>(scanBytes), static_cast<unsigned long long>(bar->matchScanDispatchCount()));
        QCOMPARE(view->document()->allBytes(), text);
        QVERIFY(!view->document()->isModified());
    }
};

} // namespace litetext
