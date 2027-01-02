#include "IntegrationTests.h"
#include "ui/MainWindow.h"
#include "ui/data/DataTools.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"
#include "core/text/ReplaceOrchestrator.h"
#include <QCheckBox>
#include <QDockWidget>
#include <QFile>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void IntegrationTests::test_replace_orchestrator_phases_cancel_and_commit() {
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

// E04: Selection-only Replace All + single-step Undo/Redo
void IntegrationTests::test_E04_selection_replace_all_and_single_undo() {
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

// Regression: Exact user repro for Unicode Kelvin sign (K U+212A = 3 bytes) + ASCII k (1 byte)
// Original: "Kk", Selection: "K", Find: "k" (ignore case), Replace: "x" -> MUST yield "xk", NEVER "xx"!
void IntegrationTests::test_unicode_kelvin_selection_replace_all_and_replace_one() {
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
void IntegrationTests::test_selection_only_replace_one_never_escapes_locked_scope() {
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

// Regression: Editing the Replace box in FindReplaceBar MUST NOT trigger full-document rescans!
void IntegrationTests::test_find_replace_bar_replace_edit_does_not_rescan_large_doc() {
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

// Regression: Exact user repro — closing and reopening Replace bar with "Selection Only" MUST capture new selection!
void IntegrationTests::test_find_replace_bar_reopen_replace_captures_new_selection() {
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
    QVERIFY(bar->selectionOnly());
    // 5. Replace all 'a' -> 'Z'
    bar->setReplaceText(QStringLiteral("Z"));
    bar->replaceAllAction();

    QCOMPARE(ed->document()->allBytes(), QByteArray("a b Z"));
    bar->hide();
    ed->setByteSelection(0, 0);
    bar->openReplace(QStringLiteral("a"));
    QVERIFY(!bar->selectionOnly());
}

void IntegrationTests::test_find_range_and_counts_follow_document_edits() {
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

void IntegrationTests::test_bulk_replace_cancellation_and_stale_snapshot() {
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

void IntegrationTests::test_bulk_cancel_before_writing_keeps_previous_redo() {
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

void IntegrationTests::test_bulk_cancellation_in_slices_preserves_earlier_edits() {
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

void IntegrationTests::test_bulk_rollback_cannot_redo_partial_edit() {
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

void IntegrationTests::test_bulk_replace_unicode_scope_undo_redo_and_delete() {
    MainWindow win(false);
    auto* view = win.currentView();
    auto* bar = win.findReplaceBar();
    const QByteArray block = QStringLiteral("Kk汉字\r\n").toUtf8().repeated(50000);
    const QByteArray initial = "k" + block + "k";
    view->setInitialContent(initial, true);
    view->setByteSelection(1, 1 + block.size());
    bar->openReplace("k");
    bar->setMatchCase(false);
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

void IntegrationTests::test_replace_all_collapses_multicursor_and_defaults_to_case_sensitive() {
    MainWindow win(false);
    win.disableDraftAutoSave();
    win.show();
    auto* view = win.currentScintillaView();
    auto* doc = view->document();
    auto* bar = win.findReplaceBar();

    // 1. FindReplaceBar 默认勾选「区分大小写」，不误替大小写或 Unicode 折叠字符
    const QByteArray sample = QStringLiteral("alpha Alpha ALPHA ss ß k \u212A\n").toUtf8();
    view->setInitialContent(sample, true);
    bar->openReplace("ss");
    QVERIFY(bar->matchCase());
    bar->setReplaceText("ZZ");
    bar->replaceAllAction();
    QCOMPARE(bar->lastReplacementCount(), 1LL);
    QCOMPARE(QString::fromUtf8(doc->allBytes()), QStringLiteral("alpha Alpha ALPHA ZZ ß k \u212A\n"));

    // 主动取消「区分大小写」后仍保留 Unicode 完整大小写折叠
    doc->undo();
    bar->setMatchCase(false);
    bar->replaceAllAction();
    QCOMPARE(bar->lastReplacementCount(), 2LL);
    QCOMPARE(QString::fromUtf8(doc->allBytes()), QStringLiteral("alpha Alpha ALPHA ZZ ZZ k \u212A\n"));
    bar->setMatchCase(true);

    // 2. SearchPanel（正则检索面板）默认勾选「区分大小写」，稀疏替换后同样收拢多光标
    view->setInitialContent("foo FOO foo\n", true);
    view->setByteSelection(0, 3);
    view->send(SCI_ADDSELECTION, 11, 8);
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(2));
    data::openSearch(&win, 0, false);
    auto* panel = win.findChild<QDockWidget*>("dataSearch");
    QVERIFY(panel);
    QCheckBox* caseBox = nullptr;
    for (auto* box : panel->findChildren<QCheckBox*>()) {
        if (box->text() == QStringLiteral("区分大小写")) {
            caseBox = box;
            break;
        }
    }
    QVERIFY(caseBox && caseBox->isChecked());
    panel->findChild<QPlainTextEdit*>()->setPlainText("foo");
    for (auto* e : panel->findChildren<QLineEdit*>())
        if (e->placeholderText().startsWith(QStringLiteral("替换为"))) e->setText("bar");
    QPushButton *searchBtn = nullptr, *applyBtn = nullptr;
    for (auto* b : panel->findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("查找并预览")) searchBtn = b;
        if (b->text() == QStringLiteral("应用勾选")) applyBtn = b;
    }
    QVERIFY(searchBtn && applyBtn);
    searchBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(searchBtn->isEnabled() && applyBtn->isEnabled(), 5000);
    applyBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(doc->allBytes() == QByteArray("bar FOO bar\n") && !doc->isApplyingReplacement(), 5000);
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(1));
    QVERIFY(!view->send(SCI_SELECTIONISRECTANGLE));

    // 3. 同步「全部替换」（<= 64 KB）在多光标状态下必须收拢为单光标，后续输入只改动一处
    view->setInitialContent("apple banana apple cherry apple\n", true);
    view->setByteSelection(0, 5);
    view->send(SCI_TARGETWHOLEDOCUMENT);
    view->send(SCI_MULTIPLESELECTADDNEXT);
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(2));
    bar->openReplace("apple");
    bar->setSelectionOnly(false);
    bar->setReplaceText("orange");
    bar->replaceAllAction();
    QCOMPARE(doc->allBytes(), QByteArray("orange banana orange cherry orange\n"));
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(1));
    bar->hide();
    view->focusEditor();
    QTest::keyClicks(view, "X");
    QCOMPARE(doc->allBytes().count('X'), 1);

    // 4. 矩形选区在同步「全部替换」后也收拢为普通单光标
    view->setInitialContent("aa 1\naa 2\n", true);
    view->send(SCI_SETSELECTIONMODE, SC_SEL_RECTANGLE);
    view->send(SCI_SETRECTANGULARSELECTIONANCHOR, 0);
    view->send(SCI_SETRECTANGULARSELECTIONCARET, 6);
    QVERIFY(view->send(SCI_SELECTIONISRECTANGLE));
    bar->openReplace("aa");
    bar->setReplaceText("bb");
    bar->replaceAllAction();
    QCOMPARE(doc->allBytes(), QByteArray("bb 1\nbb 2\n"));
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(1));
    QVERIFY(!view->send(SCI_SELECTIONISRECTANGLE));

    // 5. 异步「全部替换」（> 64 KB）在多光标状态下必须收拢为单光标，不产生双写或联动改写
    const QByteArray big = QByteArray("apple banana ").repeated(10000);
    view->setInitialContent(big, true);
    view->setByteSelection(0, 5);
    view->send(SCI_ADDSELECTION, 18, 13);
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(2));
    bar->openReplace("apple");
    bar->setSelectionOnly(false);
    bar->setReplaceText("orange");
    bar->replaceAllAction();
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing(), 10000);
    QCOMPARE(view->send(SCI_GETSELECTIONS), sptr_t(1));
    bar->hide();
    view->focusEditor();
    QTest::keyClicks(view, "Y");
    QCOMPARE(doc->allBytes().count('Y'), 1);
}

} // namespace litetext
