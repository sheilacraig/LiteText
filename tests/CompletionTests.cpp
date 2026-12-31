#include "PhaseTwoTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "MockAiServer.h"
#include "ai/client/AiService.h"
#include "ui/ai/AiChatPane.h"
#include <QDialog>
#include <QDoubleSpinBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

namespace litetext {

void PhaseTwoTests::inlineConfidence() {
    MockAiServer server;
    QVERIFY(server.start());
    MainWindow w(false);
    w.disableDraftAutoSave();
    auto s=w.aiSettings();
    s.enabled=true;
    s.endpointUrl=server.endpointUrl();
    s.model="mock";
    s.inlineConfidence=0.8;
    s.grantInlineContextAuthorization();
    w.setAiSettings(s);
    auto* v=w.currentScintillaView();
    auto send=[&](const QByteArray& confidence) {
        const auto body=QByteArray("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hello\"},\"finish_reason\":\"stop\"")+
            confidence+"}]}";
        server.setRawResponse("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "+
            QByteArray::number(body.size())+"\r\n\r\n"+body);
        return w.triggerManualInlineCompletion(false);
    };
    QVERIFY(send({}));
    QTRY_COMPARE(server.capturedCount(),1);
    QTRY_VERIFY(!w.ensureAiService()->hasActiveRequests());
    QVERIFY(!v->hasGhostSuggestion());
    QVERIFY(send(",\"logprobs\":{\"content\":[{\"logprob\":-0.05}]}"));
    QTRY_VERIFY(v->hasGhostSuggestion());
    QVERIFY(QJsonDocument::fromJson(server.capturedRequests().last().body).object().value("logprobs").toBool());
    QCOMPARE(v->ghostSuggestion(),QString("hello"));
}

void PhaseTwoTests::completionAndHistory() {
    MockAiServer server;
    QVERIFY(server.start());
    server.setReplyChunks({QStringLiteral("😀你好")});
    MainWindow w(false);
    w.disableDraftAutoSave();
    auto s=w.aiSettings();
    s.enabled=true;
    s.endpointUrl=server.endpointUrl();
    s.model="mock";
    s.inlineConfidence=0;
    s.grantInlineContextAuthorization();
    w.setAiSettings(s);
    auto* v=w.currentScintillaView();
    QVERIFY(w.triggerManualInlineCompletion(false));
    QTRY_VERIFY(v->hasGhostSuggestion());
    QTest::keyClick(v,Qt::Key_Right,Qt::ControlModifier);
    QCOMPARE(v->document()->allBytes(),QStringLiteral("😀").toUtf8());
    QCOMPARE(v->ghostSuggestion(),QStringLiteral("你好"));
    v->clearGhostSuggestion();
    s.autoInline=true;
    s.automaticEndpoint=s.inlineAuthorizedEndpoint;
    s.automaticModel=s.inlineAuthorizedModel;
    s.automaticBefore=s.inlineContextBeforeChars;
    s.automaticAfter=s.inlineContextAfterChars;
    s.inlineSuffixes="*";
    s.inlineSkip="x";
    s.inlineDelayMs=100;
    w.setAiSettings(s);
    QVERIFY(w.aiSettings().automaticAllowed());
    w.show();
    w.activateWindow();
    v->setFocus();
    QTRY_VERIFY(v->hasFocus());
    QTest::keyClick(v,Qt::Key_X);
    QTest::qWait(200);
    QCOMPARE(server.capturedCount(),1);
    QTest::keyClick(v,Qt::Key_A);
    QTRY_VERIFY(v->hasGhostSuggestion());
    QCOMPARE(server.capturedCount(),2);
    ++s.inlineContextBeforeChars;
    w.setAiSettings(s);
    QVERIFY(!w.aiSettings().automaticAllowed());
    AiService service;
    AiChatPane chat(&service);
    chat.setSettings(s);
    auto* manage=chat.findChild<QPushButton*>("manageChats");
    QVERIFY(manage);
    auto editChat = [&](auto edit) {
        QTimer poll;
        bool handled = false;
        connect(&poll, &QTimer::timeout, &chat, [&] {
            auto* dlg = chat.findChild<QDialog*>();
            if (!dlg || !dlg->isVisible()) return;
            poll.stop();
            edit(dlg);
            handled = true;
            dlg->accept();
        });
        poll.start(10);
        manage->click();
        return handled;
    };
    QVERIFY(editChat([](QDialog* dlg) {
        dlg->findChild<QLineEdit*>("chatModel")->setText("special");
        dlg->findChild<QDoubleSpinBox*>("chatTemperature")->setValue(0.5);
    }));
    chat.sendChatMessage("hello",false);
    QTRY_COMPARE(chat.chatHistory().size(),2);
    const auto payload=QJsonDocument::fromJson(server.capturedRequests().last().body).object();
    QCOMPARE(payload.value("model").toString(),QString("special"));
    QCOMPARE(payload.value("temperature").toDouble(),0.5);
    QVERIFY(QMetaObject::invokeMethod(&chat,"onNewChatClicked"));
    QVERIFY(chat.chatHistory().isEmpty());
    QVERIFY(editChat([](QDialog* dlg) {
        auto* list = dlg->findChild<QListWidget*>();
        list->setCurrentRow(1);
        dlg->findChild<QLineEdit*>("chatModel")->setText("changed");
        list->setCurrentRow(0);
        list->setCurrentRow(1);
    }));
    QCOMPARE(chat.activeModel(), QString("changed"));
    QCOMPARE(chat.chatHistory().size(),2);
    s.endpointUrl="http://127.0.0.1:1";
    chat.setSettings(s);
    QVERIFY(chat.chatHistory().isEmpty());
}

} // namespace litetext
