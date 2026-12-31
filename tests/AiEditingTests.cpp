#include "IntegrationTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "MockAiServer.h"
#include "ai/AiRequestBuilder.h"
#include "ai/AiTemplates.h"
#include "ui/ai/AiSidebar.h"
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

// A01: AI OFF sends zero requests; AI ON default proofread sends ONLY prompt + selection
void IntegrationTests::test_A01_default_off_and_minimal_selection_scope() {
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
void IntegrationTests::test_A02_staleness_guard_on_edit_switch_close() {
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
void IntegrationTests::test_A04_accept_undo_and_open_new_tab() {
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
void IntegrationTests::test_A05_ime_tab_esc_and_inline_ghost_cancellation() {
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
void IntegrationTests::test_A07_per_field_authorization_and_preview_match() {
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
void IntegrationTests::test_A08_snapshot_invalidation_and_no_cloud_fallback() {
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
    win.setAiSettings(s);
    QVERIFY(!win.triggerManualInlineCompletion(false));
    auto changed = s;
    changed.model = "different";
    win.setAiSettings(changed);
    QVERIFY(!win.aiSettings().isInlineContextAuthorizationValid());
    QCOMPARE(localServer.capturedCount(), 0);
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

} // namespace litetext
