#include "PhaseThreeTests.h"
#include "ui/MainWindow.h"
#include "core/document/IEditorView.h"
#include "MockAiServer.h"
#include "ai/provider/OpenAiCompatibleProvider.h"
#include "ui/data/DataTools.h"
#include <QCheckBox>
#include <QDialog>
#include <QDockWidget>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableView>
#include <QTreeWidget>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext::data {

void PhaseThreeTests::fileAndWebPermission() {
    AiRequestSnapshot request;
    request.messages.append(ChatMessage{"user", "question"});
    request.webSearch = true;
    request.attachmentName = "source.txt";
    request.attachmentUtf8 = "测试";
    auto body = OpenAiCompatibleProvider{}.serializeRequestBody(request, false);
    auto obj = QJsonDocument::fromJson(body).object();
    QVERIFY(obj.value("web_search_options").isObject());
    auto parts = obj.value("messages").toArray().first().toObject().value("content").toArray();
    QCOMPARE(parts.size(), 2);
    QCOMPARE(parts.first().toObject().value("text").toString(), "question");
    auto file = parts.last().toObject().value("file").toObject();
    QCOMPARE(file.value("filename").toString(), request.attachmentName);
    QCOMPARE(file.value("file_data").toString().toLatin1(),
             "data:text/plain;base64," + request.attachmentUtf8.toBase64());
}

void PhaseThreeTests::menusAndUndo() {
    MainWindow w(false);
    auto* menu = w.findChild<QMenu*>("dataMenu");
    QVERIFY(menu);
    auto* doc = w.currentView()->document();
    w.currentView()->setInitialContent("foo foo", true);
    for (auto* a : menu->actions())
        if (a->text().startsWith("正则"))
            a->trigger();
    auto* panel = w.findChild<QDockWidget*>("dataSearch");
    QVERIFY(panel);
    panel->findChild<QPlainTextEdit*>()->setPlainText("foo");
    for (auto* e : panel->findChildren<QLineEdit*>())
        if (e->placeholderText().startsWith("替换为"))
            e->setText("bar");
    auto click = [&](const QString& text) {
        for (auto* b : panel->findChildren<QPushButton*>())
            if (b->text() == text)
                b->click();
    };
    click("查找并预览");
    auto* tree = panel->findChild<QTreeWidget*>();
    QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->childCount() == 2, 3000);
    QCOMPARE(tree->topLevelItem(0)->childCount(), 2);
    click("应用勾选");
    QTRY_COMPARE(doc->allBytes(), QByteArray("bar bar"));
    QTRY_VERIFY(!doc->isApplyingReplacement());
    doc->undo();
    QCOMPARE(doc->allBytes(), QByteArray("foo foo"));

    panel->findChild<QPlainTextEdit*>()->setPlainText("(?=foo)");
    click("查找并预览");
    QTRY_VERIFY(tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->childCount() == 2);
    tree->topLevelItem(0)->child(0)->setCheckState(0, Qt::Unchecked);
    click("应用勾选");
    QTRY_COMPARE(doc->allBytes(), QByteArray("foo barfoo"));
    doc->undo();
    QCOMPARE(doc->allBytes(), QByteArray("foo foo"));
}

void PhaseThreeTests::gridWindow() {
    QTemporaryDir dir;
    auto path = dir.filePath("table.tsv");
    QVERIFY(writeFile(path, "a\tb\n001\tz\n"));
    MainWindow w(false);
    bool success = false;
    QTimer timer;
    QElapsedTimer elapsed;
    elapsed.start();
    connect(&timer, &QTimer::timeout, &w, [&] {
        auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!d)
            return;
        auto* grid = d->findChild<QTableView*>();
        if (grid && grid->model()->rowCount() == 1) {
            success = grid->model()->index(0, 0).data().toString() == "001";
            d->accept();
        } else if (elapsed.elapsed() > 3000)
            d->accept();
    });
    timer.start(20);
    showTable(&w, path);
    QVERIFY(success);
}

void PhaseThreeTests::controlledReplacement() {
    MockAiServer server;
    QVERIFY(server.start());
    server.setReplyChunks({"{\"tool\":\"replace\",\"text\":\"新内容\"}"});
    MainWindow w(false);
    AiSettings s;
    s.enabled = true;
    s.endpointUrl = server.endpointUrl();
    s.setApiKeyForEndpoint(s.endpointUrl, "test-only");
    w.setAiSettings(s);
    auto* view = w.currentView();
    view->setInitialContent("old!", true);
    view->setByteSelection(0, 3);
    bool reviewed = false, unchanged = false;
    int stage = 0;
    QTimer drive;
    QElapsedTimer elapsed;
    elapsed.start();
    connect(&drive, &QTimer::timeout, &w, [&] {
        auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!d)
            return;
        if (elapsed.elapsed() > 5000) {
            d->reject();
            return;
        }
        if (d->windowTitle() == "核对发送内容") {
            stage = 2;
            d->accept();
            return;
        }
        if (d->windowTitle() == "确认替换") {
            reviewed = true;
            unchanged = view->document()->allBytes() == "old!";
            d->accept();
            return;
        }
        if (stage == 0) {
            for (auto* check : d->findChildren<QCheckBox*>())
                if (check->text().contains("工具请求"))
                    check->setChecked(true);
            for (auto* input : d->findChildren<QPlainTextEdit*>())
                if (!input->isReadOnly())
                    input->setPlainText("改写");
            stage = 1;
            for (auto* b : d->findChildren<QPushButton*>())
                if (b->text() == "预览并发送")
                    QTimer::singleShot(0, b, &QPushButton::click);
        } else if (stage == 2) {
            for (auto* b : d->findChildren<QPushButton*>())
                if (b->isEnabled() && b->text() == "审阅工具请求") {
                    stage = 3;
                    QTimer::singleShot(0, b, &QPushButton::click);
                    break;
                }
        }
    });
    drive.start(15);
    showAssistant(&w);
    drive.stop();
    QVERIFY(reviewed && unchanged);
    QCOMPARE(server.capturedCount(), 1);
    QCOMPARE(view->document()->allBytes(), QByteArray("新内容!"));
    view->document()->undo();
    QCOMPARE(view->document()->allBytes(), QByteArray("old!"));
}

void PhaseThreeTests::dualService() {
    MockAiServer a, b;
    QVERIFY(a.start() && b.start());
    MainWindow w(false);
    AiSettings s;
    s.enabled = true;
    s.endpointUrl = a.endpointUrl();
    s.setApiKeyForEndpoint(s.endpointUrl, "test-a");
    w.setAiSettings(s);
    w.currentView()->setInitialContent("private text", true);
    w.currentView()->setByteSelection(0, 7);
    QTimer drive;
    int stage = 0;
    QElapsedTimer elapsed;
    elapsed.start();
    connect(&drive, &QTimer::timeout, &w, [&] {
        auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!d)
            return;
        if (elapsed.elapsed() > 5000) {
            d->reject();
            return;
        }
        if (d->windowTitle() == "核对发送内容") {
            stage = 2;
            d->accept();
            return;
        }
        if (stage == 0) {
            auto edits = d->findChildren<QLineEdit*>();
            int endpoints = 0;
            for (auto* edit : edits) {
                if (edit->text() == s.endpointUrl && ++endpoints == 2)
                    edit->setText(b.endpointUrl());
                if (edit->placeholderText() == "输入模型名" && edit->text().isEmpty())
                    edit->setText("second");
            }
            for (auto* c : d->findChildren<QCheckBox*>())
                if (c->text().contains("发送到 B"))
                    c->setChecked(true);
            for (auto* e : d->findChildren<QPlainTextEdit*>())
                if (!e->isReadOnly())
                    e->setPlainText("hello");
            stage = 1;
            QTimer::singleShot(0, d, [d] {
                for (auto* button : d->findChildren<QPushButton*>())
                    if (button->text() == "预览并发送")
                        button->click();
            });
        } else if (stage == 2 && a.capturedCount() && b.capturedCount())
            d->reject();
    });
    drive.start(20);
    showAssistant(&w);
    drive.stop();
    QCOMPARE(a.capturedCount(), 1);
    QCOMPARE(b.capturedCount(), 1);
    QVERIFY(a.capturedRequests()[0].headers.contains("authorization"));
    QVERIFY(!b.capturedRequests()[0].headers.contains("authorization"));
    for (auto req : {a.capturedRequests()[0], b.capturedRequests()[0]}) {
        QVERIFY(!req.body.contains("private"));
        QVERIFY(!req.body.contains("web_search_options"));
        QVERIFY(!req.body.contains("file_data"));
    }
}

} // namespace litetext::data
