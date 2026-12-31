#pragma once

#include "MockAiServer.h"
#include "ai/AiRequestBuilder.h"
#include "ai/AiSettings.h"
#include "ai/AiTemplates.h"
#include "ai/client/AiRequestSession.h"
#include "ai/client/AiService.h"
#include "ai/provider/OpenAiCompatibleProvider.h"
#include "core/document/IDocument.h"
#include "core/text/DiffEngine.h"
#include "ui/theme/DiffHtmlRenderer.h"

#include <QDir>
#include <algorithm>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

// Lightweight in-memory mock document for headless AI unit tests (zero QtWidgets/Scintilla needed!)
class FakeDocument : public IDocument {
public:
    explicit FakeDocument(QByteArray bytes, QString path = {})
        : m_bytes(std::move(bytes)), m_path(std::move(path)) {}

    uint64_t docId() const override { return 999; }
    uint64_t contentVersion() const override { return 1; }
    TextLanguage languageSelection() const override { return m_language; }
    TextLanguage effectiveLanguage() const override { return m_language == TextLanguage::Automatic ? TextLanguage::PlainText : m_language; }
    void setLanguage(TextLanguage language) override { m_language = language; }
    QString filePath() const override { return m_path; }
    QString displayName() const override { return QStringLiteral("fake.txt"); }
    EncodingInfo encoding() const override { return {}; }
    bool isModified() const override { return false; }
    bool isReadOnly() const override { return false; }
    int64_t byteLength() const override { return m_bytes.size(); }
    int64_t lineCount() const override { return 1; }
    QByteArray readRange(int64_t startByte, int64_t lengthBytes) const override {
        return m_bytes.mid(static_cast<int>(startByte), static_cast<int>(lengthBytes));
    }
    QByteArray lineBytes(int64_t) const override { return m_bytes; }
    SelectionRange selection() const override { return m_sel; }
    bool replaceRange(int64_t, int64_t, const QByteArray&, uint64_t) override { return false; }
    void beginUndoAction() override {}
    void endUndoAction() override {}
    bool canUndo() const override { return false; }
    bool canRedo() const override { return false; }
    void undo() override {}
    void redo() override {}

    SelectionRange m_sel;

private:
    QByteArray m_bytes;
    QString m_path;
    TextLanguage m_language = TextLanguage::Automatic;
};

class AiUnitTests : public QObject {
    Q_OBJECT
private slots:
    void test_diff_large_shared_middle_and_line_endings() {
        const auto middle = QStringLiteral("相同内容\r\n").repeated(4200);
        const auto diff = DiffEngine::compute("start\n" + middle + "end", "a\n" + middle + "b");
        QVERIFY(std::any_of(diff.cbegin(), diff.cend(), [&](const auto& part) {
            return part.kind == DiffSegment::Kind::Equal && part.text == middle;
        }));
        QString left, right;
        DiffHtmlRenderer::renderSideBySide("a b\r\nc", "a b\nc", {}, left, right);
        QCOMPARE(left.count("<br/>"), 1);
        QCOMPARE(right.count("<br/>"), 1);
        QVERIFY(left.contains("a b"));
        QVERIFY(!right.contains("&nbsp;"));
        // 枚举短字符串，逐个检查差异可还原两侧且编辑距离最小。
        for (int x = 1; x < 64; ++x) {
            for (int y = 1; y < 64; ++y) {
                const auto a = QString::number(x, 2).mid(1);
                const auto b = QString::number(y, 2).mid(1);
                int cost[6][6]{};
                for (int i = 0; i <= a.size(); ++i) {
                    for (int j = 0; j <= b.size(); ++j) {
                        if (!i || !j) cost[i][j] = i + j;
                        else if (a[i - 1] == b[j - 1]) cost[i][j] = cost[i - 1][j - 1];
                        else cost[i][j] = 1 + std::min(cost[i - 1][j], cost[i][j - 1]);
                    }
                }
                QString from, to;
                qsizetype edits = 0;
                for (const auto& part : DiffEngine::compute(a, b)) {
                    if (part.kind != DiffSegment::Kind::Insert) from += part.text;
                    if (part.kind != DiffSegment::Kind::Delete) to += part.text;
                    if (part.kind != DiffSegment::Kind::Equal) edits += part.text.size();
                }
                QCOMPARE(from, a);
                QCOMPARE(to, b);
                QCOMPARE(edits, cost[a.size()][b.size()]);
            }
        }
    }

    void test_model_grants_and_unavailable_ciphertext() {
        QTemporaryDir dir;
        const auto path = dir.filePath("settings.json");
        AiSettings s;
        s.enabled = true;
        s.grantInlineContextAuthorization();
        s.autoInline = true;
        s.automaticEndpoint = s.inlineAuthorizedEndpoint;
        s.automaticModel = s.inlineAuthorizedModel;
        s.automaticBefore = s.inlineContextBeforeChars;
        s.automaticAfter = s.inlineContextAfterChars;
        s.persistApiKeyEncrypted = true;
        s.unavailableProtectedKeys.insert(s.automaticEndpoint, "unavailable-data");
        QVERIFY(AiSettingsStore::save(s, path));
        auto loaded = AiSettingsStore::load(path);
        QVERIFY(loaded.automaticAllowed());
        loaded.model += "-other";
        QVERIFY(!loaded.isInlineContextAuthorizationValid());
        QVERIFY(!loaded.automaticAllowed());
        loaded.grantInlineContextAuthorization();
        QVERIFY(!loaded.automaticAllowed());
        loaded.inlineAuthorizedModel.clear();
        QVERIFY(AiSettingsStore::save(loaded, path));
        const auto saved = AiSettingsStore::load(path);
        QVERIFY(!saved.inlineContextAuthorized);
        QVERIFY(!saved.autoInline);
        QCOMPARE(saved.unavailableProtectedKeys, s.unavailableProtectedKeys);
        QVERIFY(saved.apiKey.isEmpty());
    }

    void test_limit_current_line_and_chat_history() {
        FakeDocument doc(QByteArray(AiRequestSnapshot::maxSelectionBytes + 1, 'a'));
        doc.m_sel = {0, 2, 2};
        AiTemplate tpl;
        tpl.userPromptTemplate = "{{selection}}|{{current_line}}";
        auto snap = AiRequestBuilder::buildSelectionSnapshot({}, tpl, doc, ExtraField::None);
        QVERIFY(snap.currentLineUnavailable);
        QVERIFY(snap.currentLinePreview.isEmpty());
        QVERIFY(snap.validationError.isEmpty());
        QCOMPARE(snap.messages.constLast().content, "aa|");
        AiRequestBuilder::setSelectionExtras(snap, tpl, ExtraField::CurrentLine);
        QVERIFY(!snap.validationError.isEmpty());
        QVERIFY(snap.messages.isEmpty());
        AiRequestBuilder::setSelectionExtras(snap, tpl, ExtraField::None);
        QVERIFY(snap.validationError.isEmpty());
        QCOMPARE(snap.messages.constLast().content, "aa|");
        const QVector<ChatMessage> history(AiRequestSnapshot::maxChatMessages);
        QVERIFY(!AiRequestBuilder::buildChatSnapshot({}, history, "?", nullptr, false).validationError.isEmpty());
    }

    void test_invalid_headers_and_response_integrity() {
        MockAiServer server;
        QVERIFY(server.start());
        AiService service;
        AiSettings settings;
        settings.enabled = true;
        settings.endpointUrl = server.endpointUrl();
        settings.apiKey = "invalid\r\nTest: header";
        AiRequestSnapshot snap;
        snap.endpointUrl = settings.endpointUrl;
        OpenAiCompatibleProvider provider;
        QVERIFY(!provider.buildNetworkRequest(snap, settings, true).hasRawHeader("Authorization"));
        auto* badKey = service.createSession(snap, settings, true);
        QSignalSpy failure(badKey, &AiRequestSession::failed);
        QVERIFY(!badKey->start());
        QCOMPARE(failure.count(), 1);
        QCOMPARE(server.capturedCount(), 0);
        settings.apiKey = "unit-test-value";
        server.setRawResponse("HTTP/1.1 500 Error\r\nConnection: close\r\n\r\nunit-test-value");
        auto* echoed = service.createSession(snap, settings, true);
        QSignalSpy httpError(echoed, &AiRequestSession::failed);
        QVERIFY(echoed->start());
        QTRY_COMPARE(httpError.size(), 1);
        QVERIFY(!httpError.at(0)[2].toString().contains(settings.apiKey));
        AiStreamChunk parsed;
        QString message;
        QVERIFY(!provider.parseSseDataPayload(R"({"choices":[{"delta":{"content":"a\u0000b"}}]})", parsed));
        QVERIFY(!provider.parseNonStreamBody(
            R"({"choices":[{"message":{"content":"abc\u0000"},"finish_reason":"stop"}]})", message));
        server.setRawResponse("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                              "data: {\"choices\":[\r\n: note\r\ndata: {\"delta\":{\"content\":\"ok\"}}]}\r\n\r\n"
                              "data: [DONE]\r\n\r\n");
        auto* multiline = service.createSession(snap, settings, true);
        QSignalSpy completed(multiline, &AiRequestSession::finished);
        QVERIFY(multiline->start());
        QTRY_COMPARE(completed.count(), 1);
        QCOMPARE(completed.at(0)[1].toString(), "ok");
    }

    // Regression for Bug #2: DPAPI-protected API key must persist across subsequent setting toggles!
    void test_ai_settings_dpapi_key_preserved_across_toggle() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("ai_settings.json"));

        AiSettings initial;
        initial.enabled = true;
        initial.apiKey = QStringLiteral("sk-test-secret-key-12345");
        initial.persistApiKeyEncrypted = true;
#ifndef _WIN32
        QVERIFY(!AiSettingsStore::save(initial, cfgPath));
        return;
#endif
        QVERIFY(AiSettingsStore::save(initial, cfgPath));

        AiSettings loaded1 = AiSettingsStore::load(cfgPath);
#ifdef _WIN32
        QCOMPARE(loaded1.apiKey, QStringLiteral("sk-test-secret-key-12345"));
        QVERIFY(loaded1.persistApiKeyEncrypted);
#endif
        // Simulate toggling enabled flag and saving again -> key MUST still be preserved!
        loaded1.enabled = false;
        QVERIFY(AiSettingsStore::save(loaded1, cfgPath));

        const AiSettings loaded2 = AiSettingsStore::load(cfgPath);
        QCOMPARE(loaded2.enabled, false);
#ifdef _WIN32
        QCOMPARE(loaded2.apiKey, QStringLiteral("sk-test-secret-key-12345"));
        QVERIFY(loaded2.persistApiKeyEncrypted);
#endif
    }

    // Regression for Bug #4: cursor context extraction never splits CJK Ext-B or Emoji surrogate pairs
    void test_cursor_context_surrogate_pair_safe() {
        const QString text = QStringLiteral("甲𠀀乙😀|丙👨‍👩‍👧‍👦丁");
        const QByteArray utf8 = text.toUtf8();
        const int64_t pipeOffset = utf8.indexOf('|');
        QVERIFY(pipeOffset > 0);

        FakeDocument doc(utf8);
        QString before, after;
        AiRequestBuilder::extractCursorContext(doc, pipeOffset, 2, 2, &before, &after);
        QCOMPARE(before, QStringLiteral("乙😀"));
        QCOMPARE(after, QStringLiteral("|丙"));
        QVERIFY(!before.front().isLowSurrogate());
        QVERIFY(!after.back().isHighSurrogate());
    }

    // A03: Cancel, Timeout, Disconnect, 401 Invalid Key, Truncated Stream -> never auto-writes partial
    void test_A03_error_branches_and_cancel() {
        MockAiServer server;
        QVERIFY(server.start());

        AiSettings s;
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-model");
        s.timeoutMs = 200;

        AiRequestSnapshot snap;
        snap.endpointUrl = s.endpointUrl;
        snap.model = s.model;
        snap.messages.push_back({QStringLiteral("user"), QStringLiteral("测试")});

        AiService service;

        // 1. Cancel mid-stream
        {
            server.setMode(MockAiServer::Mode::NormalStream);
            server.setInitialDelayMs(100);
            server.setReplyChunks({QStringLiteral("半段"), QStringLiteral("后半段")});
            auto* sess = service.createSession(snap, s, true);
            QSignalSpy cancelSpy(sess, &AiRequestSession::cancelled);
            QSignalSpy deltaSpy(sess, &AiRequestSession::deltaReceived);
            QVERIFY(sess->start());
            QTest::qWait(20);
            sess->cancel();
            QCOMPARE(cancelSpy.count(), 1);
            QTest::qWait(150);
            QCOMPARE(deltaSpy.count(), 0);
            delete sess;
        }

        // 2. Timeout
        {
            server.setMode(MockAiServer::Mode::HangTimeout);
            server.setInitialDelayMs(0);
            auto* sess = service.createSession(snap, s, true);
            QSignalSpy failSpy(sess, &AiRequestSession::failed);
            QVERIFY(sess->start());
            QTRY_COMPARE_WITH_TIMEOUT(failSpy.count(), 1, 2000);
            QCOMPARE(failSpy.last().at(1).value<AiErrorKind>(), AiErrorKind::Timeout);
            delete sess;
        }

        // 3. Network disconnect
        {
            server.setMode(MockAiServer::Mode::DropImmediately);
            auto* sess = service.createSession(snap, s, true);
            QSignalSpy failSpy(sess, &AiRequestSession::failed);
            QVERIFY(sess->start());
            QTRY_COMPARE_WITH_TIMEOUT(failSpy.count(), 1, 2000);
            QCOMPARE(failSpy.last().at(1).value<AiErrorKind>(), AiErrorKind::NetworkError);
            delete sess;
        }

        // 4. Invalid API Key (HTTP 401)
        {
            server.setMode(MockAiServer::Mode::Unauthorized401);
            auto* sess = service.createSession(snap, s, true);
            QSignalSpy failSpy(sess, &AiRequestSession::failed);
            QVERIFY(sess->start());
            QTRY_COMPARE_WITH_TIMEOUT(failSpy.count(), 1, 2000);
            QCOMPARE(failSpy.last().at(1).value<AiErrorKind>(), AiErrorKind::InvalidApiKey);
            delete sess;
        }

        // 5. Truncated SSE stream
        {
            server.setMode(MockAiServer::Mode::TruncatedStream);
            server.setReplyChunks({QStringLiteral("截断的一半")});
            auto* sess = service.createSession(snap, s, true);
            QSignalSpy failSpy(sess, &AiRequestSession::failed);
            QVERIFY(sess->start());
            QTRY_COMPARE_WITH_TIMEOUT(failSpy.count(), 1, 2000);
            QCOMPARE(failSpy.last().at(1).value<AiErrorKind>(), AiErrorKind::TruncatedResponse);
            QCOMPARE(failSpy.last().at(3).toString(), QStringLiteral("截断的一半"));
            delete sess;
        }
    }

    // Concurrent streaming verification (enables Sidebar Proposal + Chat + Phase 3 Dual-Model Comparison)
    void test_session_lifetime_and_stream_limits();
    void test_unstarted_session_survives_other_completion();

    void test_concurrent_ai_sessions_independent() {
        MockAiServer serverA;
        MockAiServer serverB;
        QVERIFY(serverA.start());
        QVERIFY(serverB.start());
        serverA.setInitialDelayMs(40);
        serverB.setInitialDelayMs(40);
        serverA.setReplyChunks({QStringLiteral("模型A回答")});
        serverB.setReplyChunks({QStringLiteral("模型B回答")});

        AiSettings sA;
        sA.enabled = true;
        sA.endpointUrl = serverA.endpointUrl();
        sA.model = QStringLiteral("dual-test-a");

        AiSettings sB;
        sB.enabled = true;
        sB.endpointUrl = serverB.endpointUrl();
        sB.model = QStringLiteral("dual-test-b");

        AiRequestSnapshot snapA;
        snapA.endpointUrl = sA.endpointUrl;
        snapA.model = sA.model;
        snapA.messages.push_back({QStringLiteral("user"), QStringLiteral("Q")});

        AiRequestSnapshot snapB;
        snapB.endpointUrl = sB.endpointUrl;
        snapB.model = sB.model;
        snapB.messages.push_back({QStringLiteral("user"), QStringLiteral("Q")});

        AiService service;
        auto* sessA = service.createSession(snapA, sA, true);
        auto* sessB = service.createSession(snapB, sB, true);

        QSignalSpy finA(sessA, &AiRequestSession::finished);
        QSignalSpy finB(sessB, &AiRequestSession::finished);

        QVERIFY(sessA->start());
        QVERIFY(sessB->start());
        QVERIFY(sessA->isActive() && sessB->isActive());

        QTRY_COMPARE_WITH_TIMEOUT(finA.count(), 1, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(finB.count(), 1, 2000);
        QCOMPARE(finA.first().at(1).toString(), QStringLiteral("模型A回答"));
        QCOMPARE(finB.first().at(1).toString(), QStringLiteral("模型B回答"));

        delete sessA;
        delete sessB;
    }

    // Regression: switching AI endpoint MUST NOT leak new service's API key to old snapshot's endpoint!
    void test_endpoint_mismatch_blocks_api_key_leak() {
        MockAiServer oldServer;
        MockAiServer newServer;
        QVERIFY(oldServer.start());
        QVERIFY(newServer.start());

        AiRequestSnapshot oldSnap;
        oldSnap.endpointUrl = oldServer.endpointUrl();
        oldSnap.model = QStringLiteral("old-model");
        oldSnap.messages.push_back({QStringLiteral("user"), QStringLiteral("retry me")});

        AiSettings newSettings;
        newSettings.enabled = true;
        newSettings.endpointUrl = newServer.endpointUrl();
        newSettings.apiKey = QStringLiteral("sk-SUPER-SECRET-NEW-PROVIDER-KEY");
        newSettings.model = QStringLiteral("new-model");

        // Layer 1 (Provider): buildNetworkRequest must NOT attach Authorization when endpoints differ
        OpenAiCompatibleProvider provider;
        const QNetworkRequest req = provider.buildNetworkRequest(oldSnap, newSettings, true);
        QVERIFY(!req.hasRawHeader("Authorization"));

        // Layer 2 (Transport session): AiRequestSession::start() blocks request with EndpointMismatch and sends 0 bytes
        AiService service;
        auto* sess = service.createSession(oldSnap, newSettings, true);
        QSignalSpy failSpy(sess, &AiRequestSession::failed);
        QVERIFY(!sess->start());
        QCOMPARE(failSpy.count(), 1);
        QCOMPARE(failSpy.first().at(1).value<AiErrorKind>(), AiErrorKind::EndpointMismatch);

        QTest::qWait(40);
        QCOMPARE(oldServer.capturedCount(), 0);
        QCOMPARE(newServer.capturedCount(), 0);
        delete sess;
    }

    // Regression: finish_reason=length MUST be treated as TruncatedResponse (failed), NOT completed!
    void test_finish_reason_length_treated_as_truncated() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setMode(MockAiServer::Mode::FinishReasonLength);
        server.setReplyChunks({QStringLiteral("这是被 max_tokens 截断的"), QStringLiteral("半截内容")});

        AiSettings s;
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-trunc");

        AiRequestSnapshot snap;
        snap.endpointUrl = s.endpointUrl;
        snap.model = s.model;
        snap.messages.push_back({QStringLiteral("user"), QStringLiteral("rewrite")});

        AiService service;
        auto* sess = service.createSession(snap, s, true);
        QSignalSpy finSpy(sess, &AiRequestSession::finished);
        QSignalSpy failSpy(sess, &AiRequestSession::failed);
        QVERIFY(sess->start());
        QTRY_COMPARE_WITH_TIMEOUT(failSpy.count(), 1, 2000);
        QCOMPARE(finSpy.count(), 0);
        QCOMPARE(failSpy.first().at(1).value<AiErrorKind>(), AiErrorKind::TruncatedResponse);
        QCOMPARE(failSpy.first().at(3).toString(), QStringLiteral("这是被 max_tokens 截断的半截内容"));
        delete sess;

        // Also verify non-stream JSON parser propagates finish_reason="length"
        OpenAiCompatibleProvider provider;
        QString parsedText;
        QString parsedReason;
        const QByteArray nonStreamJson =
            R"({"choices":[{"message":{"content":"partial text"},"finish_reason":"length"}]})";
        QVERIFY(provider.parseNonStreamBody(nonStreamJson, parsedText, &parsedReason));
        QCOMPARE(parsedText, QStringLiteral("partial text"));
        QCOMPARE(parsedReason, QStringLiteral("length"));
    }

    // Regression: HTTP 200 SSE returning data: {"error":{"message":"service failed"}} + [DONE] MUST fail, NOT succeed empty!
    void test_http200_sse_error_frame_fails_instead_of_empty_success() {
        MockAiServer server;
        QVERIFY(server.start());
        server.setMode(MockAiServer::Mode::Http200SseError);

        AiSettings s;
        s.enabled = true;
        s.endpointUrl = server.endpointUrl();
        s.model = QStringLiteral("mock-err");

        AiRequestSnapshot snap;
        snap.endpointUrl = s.endpointUrl;
        snap.model = s.model;
        snap.messages.push_back({QStringLiteral("user"), QStringLiteral("test")});

        AiService service;
        auto* sess = service.createSession(snap, s, true);
        QSignalSpy finSpy(sess, &AiRequestSession::finished);
        QSignalSpy failSpy(sess, &AiRequestSession::failed);
        QVERIFY(sess->start());
        QTRY_COMPARE_WITH_TIMEOUT(failSpy.count(), 1, 2000);
        QCOMPARE(finSpy.count(), 0);
        QVERIFY(failSpy.first().at(2).toString().contains(QStringLiteral("service failed")));
        delete sess;
    }

    // Regression: Per-endpoint DPAPI key persistence isolates credentials per service URL
    void test_per_endpoint_dpapi_keys_isolated_on_disk() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("ai_multi_key.json"));

        const QString epA = QStringLiteral("http://127.0.0.1:18081/v1/chat/completions");
        const QString epB = QStringLiteral("http://127.0.0.1:18082/v1/chat/completions");
        const QString epC = QStringLiteral("http://127.0.0.1:18083/v1/chat/completions");

        AiSettings s;
        s.enabled = true;
        s.endpointUrl = epA;
        s.setApiKeyForEndpoint(epA, QStringLiteral("sk-KEY-A-ONLY"));
        s.setApiKeyForEndpoint(epB, QStringLiteral("sk-KEY-B-ONLY"));
        s.persistApiKeyEncrypted = true;
#ifndef _WIN32
        QVERIFY(!AiSettingsStore::save(s, cfgPath));
        return;
#endif
        QVERIFY(AiSettingsStore::save(s, cfgPath));

        const AiSettings loaded = AiSettingsStore::load(cfgPath);
        QCOMPARE(loaded.apiKeyForEndpoint(epA), QStringLiteral("sk-KEY-A-ONLY"));
        QCOMPARE(loaded.apiKeyForEndpoint(epB), QStringLiteral("sk-KEY-B-ONLY"));
        QCOMPARE(loaded.apiKeyForEndpoint(epC), QString());
    }
};

} // namespace litetext
