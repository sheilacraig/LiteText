#include "IntegrationTests.h"
#include "MockAiServer.h"
#include "ai/AiRequestBuilder.h"
#include "app/AiController.h"
#include "ui/MainWindow.h"
#include "ui/ai/AiChatPane.h"
#include "ui/dialogs/AiSettingsDialog.h"
#include "ui/dialogs/RequestPreviewDialog.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/QtUserInteraction.h"
#include <QCheckBox>
#include <QLabel>
#include "ai/AiSettings.h"
#include <QDoubleSpinBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QtTest/QtTest>

namespace litetext {
namespace {
class DialogInteraction final : public IUserInteraction, public IAiUserInteraction {
public:
    std::function<void()> duringPrompt;
    int prompts = 0;
    int warnings = 0;
    AiRequestSnapshot preview;
    bool askConfirm(const QString&, const QString&, bool) override {
        ++prompts;
        duringPrompt();
        return true;
    }
    std::optional<AiRequestSnapshot> askSelectionRequestPreview(
        const AiSettings& settings, const AiTemplate& tpl, const IDocument& doc) override {
        ++prompts;
        RequestPreviewDialog dialog(settings, tpl, doc);
        QTimer::singleShot(0, &dialog, [&] {
            duringPrompt();
            for (auto* check : dialog.findChildren<QCheckBox*>()) check->setChecked(true);
            dialog.accept();
        });
        dialog.exec();
        preview = dialog.confirmedSnapshot();
        return preview;
    }
    void showWarning(const QString&, const QString&) override { ++warnings; }
    void showInfo(const QString&, const QString&) override {}
    bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
    SavePromptChoice askSaveBeforeClose(const QString&, bool) override { return SavePromptChoice::Discard; }
    ExternalConflictChoice askExternalConflict(const QString&, bool) override { return ExternalConflictChoice::Cancel; }
    QString askSaveFilePath(const QString&) override { return {}; }
    bool askEnableAiSettings(const QString&, const QString&) override { return false; }
    void openAiSettings() override {}
};
}

void IntegrationTests::test_ai_preview_survives_document_close() {
    MockAiServer server;
    QVERIFY(server.start());
    DialogInteraction ui;
    MainWindow win(false);
    QtUserInteraction messages(&win);
    bool plain = false;
    QTimer::singleShot(0, &win, [&] {
        if (auto* box = win.findChild<QMessageBox*>()) {
            plain = box->textFormat() == Qt::PlainText && box->text().contains("<b>");
            box->accept();
        }
    });
    messages.showInfo("模板", "<b>模板名</b>");
    QVERIFY(plain);
    win.setUserInteraction(&ui);
    auto* ai = win.aiController();
    auto settings = ai->settings();
    auto invalid = settings;
    invalid.enabled = true;
    invalid.endpointUrl.clear();
    ai->setSettings(invalid, true);
    QCOMPARE(ui.warnings, 1);
    settings.enabled = true;
    settings.endpointUrl = server.endpointUrl();
    ai->setSettings(settings);
    auto* view = win.currentScintillaView();
    const QByteArray selection("A{{filename}}Z");
    view->setInitialContent(selection + QStringLiteral("中").toUtf8(), true);
    const auto denied = AiRequestBuilder::buildInlineCompletionSnapshot(settings, *view->document());
    QVERIFY(!denied.validationError.isEmpty());
    QVERIFY(denied.messages.isEmpty() && denied.cursorContextPreview.isEmpty());
    view->setByteSelection(0, selection.size());
    AiTemplate tpl;
    tpl.id = "sample";
    tpl.name = "测试";
    tpl.userPromptTemplate = "{{selection}}|{{filename}}|{{cursor_context}}";
    ai->setTemplates({tpl});
    QSignalSpy ready(ai, &AiController::selectionProposalReady);
    ui.duringPrompt = [&] {
        ai->setTemplates({});
        QVERIFY(win.closeTab(win.indexOfView(view), false));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    QVERIFY(!ai->invokeTemplateById("missing"));
    QVERIFY(!ai->invokeTemplateById(tpl.id));
    QCOMPARE(ui.prompts, 1);
    QCOMPARE(ready.count(), 0);
    QCOMPARE(server.capturedCount(), 0);
    QVERIFY(ui.preview.messages.last().content.startsWith("A{{filename}}Z|"));
    QVERIFY(ui.preview.messages.last().content.endsWith(QStringLiteral("<CURSOR>中")));
}

void IntegrationTests::test_ai_confirm_rejects_changed_scope() {
    MockAiServer first, second;
    QVERIFY(first.start() && second.start());
    DialogInteraction ui;
    MainWindow win(false);
    win.setUserInteraction(&ui);
    auto* ai = win.aiController();
    auto settings = ai->settings();
    settings.enabled = true;
    settings.endpointUrl = first.endpointUrl();
    ai->setSettings(settings);
    win.currentView()->insertUtf8AtCaret("abc");
    for (int i = 0; i < 4; ++i) {
        ui.duringPrompt = [&] {
            auto changed = ai->settings();
            if (i == 0) changed.endpointUrl = second.endpointUrl();
            if (i == 1) ++changed.inlineContextBeforeChars;
            if (i == 2) changed.model = "other";
            if (i == 3) win.createNewTab("other", "xyz", false);
            else ai->setSettings(changed);
        };
        QVERIFY(!ai->triggerManualInlineCompletion(true));
        QVERIFY(!ai->settings().inlineContextAuthorized);
    }
    QCOMPARE(ui.prompts, 4);
    QVERIFY(!ai->ensureAiService()->hasActiveRequests());
    QCOMPARE(first.capturedCount() + second.capturedCount(), 0);
}

void IntegrationTests::test_ai_settings_clear_keys_and_revoke_grant() {
    MainWindow win(false);
    auto settings = win.aiSettings();
    settings.enabled = true;
    settings.grantInlineContextAuthorization();
    const QString other = "https://other.invalid/api";
    settings.setApiKeyForEndpoint(other, QString(4, 'x'));
    win.setAiSettings(settings);
    AiSettingsDialog dialog(win.aiSettings());
    auto* warning = dialog.findChild<QLabel*>("remoteHttpWarning");
    QVERIFY(warning && warning->isHidden());
    dialog.setEndpointUrl("http://example.invalid/api");
    QVERIFY(!warning->isHidden());
    dialog.setEndpointUrl("http://[::1]:8080");
    QVERIFY(warning->isHidden());
    QCOMPARE(inlineExtensions(" *.TxT, .cpp, *.d.ts, txt, *.*, .* "), QStringList({"txt", "cpp", "d.ts"}));
    dialog.setEndpointUrl(other);
    QVERIFY(warning->isHidden());
    QVERIFY(!dialog.isInlineAuthChecked());
    dialog.setApiKey({});
    dialog.setInlineAuthChecked(true);
    dialog.setEndpointUrl(settings.endpointUrl);
    QVERIFY(!dialog.isInlineAuthChecked());
    dialog.setInlineAuthChecked(true);
    for (auto* spin : dialog.findChildren<QSpinBox*>()) {
        if (spin->maximum() == 4000) spin->stepUp();
    }
    QVERIFY(!dialog.isInlineAuthChecked());
    win.setAiSettings(dialog.resultSettings());
    QVERIFY(win.aiSettings().apiKeyForEndpoint(other).isEmpty());
    dialog.setEndpointUrl("invalid");
    QTimer::singleShot(0, &dialog, [&] {
        if (auto* warning = dialog.findChild<QMessageBox*>()) warning->accept();
    });
    dialog.accept();
    QCOMPARE(dialog.result(), int(QDialog::Rejected));

    settings.enabled = false;
    settings.revokeInlineContextAuthorization();
    const auto endpoint = settings.endpointUrl;
    settings.setApiKeyForEndpoint(endpoint, QString(4, 'y'));
    win.setAiSettings(settings);
    AiSettingsDialog clear(win.aiSettings());
    clear.setApiKey({});
    clear.setEndpointUrl({});
    clear.accept();
    QCOMPARE(clear.result(), int(QDialog::Accepted));
    win.setAiSettings(clear.resultSettings());
    QVERIFY(win.aiSettings().apiKeyForEndpoint(endpoint).isEmpty());
    QVERIFY(win.aiSettings().apiKey.isEmpty());
    QCOMPARE(win.aiSettings().apiKeyForEndpoint(other), QString(4, 'x'));
    AiSettingsDialog reopened(win.aiSettings());
    reopened.setEndpointUrl(endpoint);
    QVERIFY(reopened.apiKeyText().isEmpty());
    reopened.setEndpointUrl("invalid");
    reopened.setApiKey("local-value");
    reopened.setEndpointUrl(endpoint);
    QCOMPARE(reopened.resultSettings().apiKeyForEndpoint(endpoint), QString("local-value"));
    win.setAiSettings(reopened.resultSettings());
    auto switched = win.aiSettings();
    switched.endpointUrl = other;
    switched.apiKey.clear();
    win.setAiSettings(switched);
    QCOMPARE(win.aiSettings().apiKey, QString(4, 'x'));
}

void IntegrationTests::test_ai_history_dialog_respects_service_switch() {
    MockAiServer server;
    QVERIFY(server.start());
    server.setReplyChunks({"answer"});
    AiSettings settings;
    settings.enabled = true;
    settings.endpointUrl = server.endpointUrl();
    AiService service;
    AiChatPane chat(&service);
    ScintillaEditorView view;
    chat.setActiveDocument(view.document());
    chat.setSettings(settings);
    chat.sendChatMessage("only for A", false);
    auto* input = chat.findChild<QPlainTextEdit*>();
    QVERIFY(input);
    input->setPlainText("next question");
    QTRY_COMPARE(chat.chatHistory().size(), 2);
    QVERIFY(!chat.isRetryEnabled());
    QCOMPARE(input->toPlainText(), QString("next question"));
    auto* insert = chat.findChild<QPushButton*>("chatInsertReply");
    QVERIFY(insert && insert->isEnabled());
    QSignalSpy inserted(&chat, &AiChatPane::insertAtCaretRequested);
    server.setMode(MockAiServer::Mode::TruncatedStream);
    server.setReplyChunks({"partial"});
    chat.sendChatMessage("next question", false);
    QVERIFY(!insert->isEnabled());
    QTRY_VERIFY(!chat.isBusy());
    QVERIFY(!insert->isEnabled());
    insert->click();
    QVERIFY(inserted.isEmpty());
    QCOMPARE(chat.chatHistory().size(), 2);
    QVERIFY(chat.isRetryEnabled());
    QCOMPARE(input->toPlainText(), QString("next question"));
    auto* manage = chat.findChild<QPushButton*>("manageChats");
    QVERIFY(manage);
    bool switched = false;
    QTimer::singleShot(0, &chat, [&] {
        auto* dialog = chat.findChild<QDialog*>();
        if (!dialog) return;
        auto* temperature = dialog->findChild<QDoubleSpinBox*>("chatTemperature");
        temperature->stepUp();
        auto other = settings;
        other.endpointUrl = "https://other.invalid/api";
        chat.setSettings(other);
        switched = temperature->value() == 0;
        dialog->accept();
    });
    manage->click();
    QVERIFY(switched);
    QVERIFY(chat.chatHistory().isEmpty());
    chat.setSettings(settings);
    QCOMPARE(chat.chatHistory().size(), 2);
}
} // namespace litetext
