#include "IntegrationTests.h"
#include "AiUnitTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "MockAiServer.h"
#include "ai/AiTemplates.h"
#include "ui/ai/AiSidebar.h"
#include "ui/ai/AiChatPane.h"
#include "ui/dialogs/AiSettingsDialog.h"
#include <QPlainTextEdit>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

// Regression: switching AI endpoint disables Retry button in sidebar so new API key cannot leak to old endpoint
void IntegrationTests::test_ai_endpoint_switch_disables_retry_button() {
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

// Regression: Stale / wrong-tab / truncated AI proposals MUST disable Insert-at-Caret,
// and insertUtf8AtCaret must not destroy an active selection!
void IntegrationTests::test_ai_stale_and_truncated_proposal_disables_insert_at_caret() {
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

// Regression P0-01: Switching AI services MUST isolate API keys, chat history, previous selection,
// revoke cursor-context authorization, and cancel in-flight requests to the old service!
void IntegrationTests::test_P0_01_cross_service_ai_isolation_full_matrix() {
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
    auto cleared = sA;
    cleared.enabled = false;
    cleared.endpointUrl.clear();
    win.setAiSettings(cleared);
    QVERIFY(sb->chatHistory().isEmpty());
    win.setAiSettings(sA);
    QCOMPARE(sb->chatHistory().size(), 2);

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
void IntegrationTests::test_http200_sse_error_disables_replace_and_protects_text() {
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

void IntegrationTests::test_redirect_never_forwards_selection_or_credentials() {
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

void IntegrationTests::test_ai_response_integrity_and_json_fallback() {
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

void AiUnitTests::test_unstarted_session_survives_other_completion() {
    MockAiServer server;
    QVERIFY(server.start());
    AiSettings settings;
    settings.enabled = true;
    settings.endpointUrl = server.endpointUrl();
    AiRequestSnapshot snap;
    snap.endpointUrl = settings.endpointUrl;
    AiService service;
    auto* pending = service.createSession(snap, settings, true);
    auto* other = service.createSession(snap, settings, true);
    delete other;
    service.registerProvider(std::make_unique<OpenAiCompatibleProvider>());
    QSignalSpy cancelled(pending, &AiRequestSession::cancelled);
    QVERIFY(pending->start());
    QVERIFY(service.hasActiveRequests());
    service.cancelAll();
    QCOMPARE(cancelled.size(), 1);
    QVERIFY(!service.hasActiveRequests());
    auto* temporary = new AiService;
    auto* detached = temporary->createSession(snap, settings, true, this);
    delete temporary;
    QSignalSpy failed(detached, &AiRequestSession::failed);
    QVERIFY(!detached->start());
    QCOMPARE(failed.size(), 1);
    delete detached;
}

void AiUnitTests::test_session_lifetime_and_stream_limits() {
    MockAiServer server;
    QVERIFY(server.start());
    AiSettings settings;
    settings.enabled = true;
    settings.endpointUrl = server.endpointUrl();
    AiRequestSnapshot snap;
    snap.endpointUrl = settings.endpointUrl;
    AiService service;
    const QByteArray head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
    const QByteArray frame = "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n";
    server.setRawResponse(head + QByteArray::fromHex("efbbbf") + frame + "data: [DONE]\n\ndata: junk\n");
    auto* first = service.createSession(snap, settings, true);
    QSignalSpy done(first, &AiRequestSession::finished);
    QVERIFY(first->start());
    QTRY_COMPARE(done.count(), 1);
    QCOMPARE(done.first()[1].toString(), "ok");
    QPointer<AiRequestSession> second = service.createSession(snap, settings, true);
    connect(second, &AiRequestSession::deltaReceived, this, [&] { delete second.data(); });
    QVERIFY(second->start());
    QTRY_VERIFY(!second);
    QVERIFY(!service.hasActiveRequests());

    server.setRawResponse(head + "data: " + QByteArray(8 * 1024 * 1024, 'x'));
    auto* oversized = service.createSession(snap, settings, true);
    QSignalSpy failed(oversized, &AiRequestSession::failed);
    QVERIFY(oversized->start());
    QTRY_COMPARE(failed.size(), 1);
    QVERIFY(failed.first()[2].toString().contains("过大"));

    server.setRawResponse(head + frame + "data: [DONE]\n\n", true);
    settings.timeoutMs = 180;
    auto* held = service.createSession(snap, settings, true);
    QSignalSpy completed(held, &AiRequestSession::completed);
    QSignalSpy received(held, &AiRequestSession::finished);
    QSignalSpy errors(held, &AiRequestSession::failed);
    QVERIFY(held->start());
    QTRY_COMPARE_WITH_TIMEOUT(received.size(), 1, 180);
    QCOMPARE(received.first()[1].toString(), "ok");
    QTest::qWait(200);
    QCOMPARE(completed.size(), 1);
    QVERIFY(errors.isEmpty());

    server.setRawResponse({});
    server.setReplyChunks({"a", "b", "c", "d", "e", "f", "g"});
    server.setChunkDelayMs(60);
    settings.timeoutMs = 180;
    auto* slow = service.createSession(snap, settings, true);
    QSignalSpy timeout(slow, &AiRequestSession::failed);
    QVERIFY(slow->start());
    QTRY_COMPARE(timeout.size(), 1);
    QCOMPARE(timeout.first()[1].value<AiErrorKind>(), AiErrorKind::Timeout);
}

} // namespace litetext
