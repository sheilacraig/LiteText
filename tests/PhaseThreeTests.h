#pragma once
#include "core/data/Query.h"
#include "core/data/Table.h"
#include "core/document/IEditorView.h"
#include "core/io/FileIO.h"
#include "ui/MainWindow.h"
#include "ui/data/DataTools.h"
#include "MockAiServer.h"
#include "ai/provider/OpenAiCompatibleProvider.h"
#include <QtTest/QtTest>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableView>
#include <QTreeWidget>
#include <QTimer>

namespace litetext::data {
class PhaseThreeTests : public QObject {
    Q_OBJECT
    Stop stop{false};
    static bool writeFile(QString path, QByteArray bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }
    QByteArray output(const Table& table, Export spec = {}, const Table* right = nullptr) {
        QByteArray bytes;
        if (!table.write(
                spec,
                [&](const char* p, int n) {
                    bytes.append(p, n);
                    return true;
                },
                stop, right))
            return {};
        return bytes;
    }
  private slots:
    void crossBlockRoundTrip() {
        const QByteArray input =
            QByteArray::fromHex("efbbbf") +
            QStringLiteral("编号,姓名,备注\r\n001,\"吴,𠀀\",\"前\"\"后\r\n第二行\"\r\n002,张,\r\n").toUtf8();
        for (int chunk = 1; chunk <= input.size(); ++chunk) {
            Table t;
            QVERIFY2(t.parse(input, ',', stop, chunk), qPrintable(t.error));
            QCOMPARE(t.rows(), 3);
            QCOMPARE(t.inconsistent, 0);
            QCOMPARE(t.cell(1, 0), "001");
            QCOMPARE(t.cell(1, 1), QStringLiteral("吴,𠀀"));
            QCOMPARE(t.row(1)[2], QStringLiteral("前\"后\r\n第二行"));
            QCOMPARE(output(t), input);
        }
    }
    void validation() {
        Table t;
        QVERIFY(!t.parse("a,b\n\"x,y", ',', stop));
        QVERIFY(!t.parse("a,b\nx,\"a\"b", ',', stop));
        QVERIFY(!t.parse(QByteArray("a\n\xef"), ',', stop));
        QVERIFY(t.parse("a,b\nx", ',', stop));
        QCOMPARE(t.inconsistent, 1);
        Stop cancel{true};
        QVERIFY(!t.parse("a,b", ',', cancel));
    }
    void pageIndexAndConflicts() {
        QTemporaryDir dir;
        auto path = dir.filePath("data.csv");
        QByteArray big = "a,b\r\n";
        big += QByteArray("001,\"hello,world\"\r\n").repeated(145000);
        QVERIFY(writeFile(path, big));
        Table t;
        int samples = 0;
        QVERIFY(t.open(path, ',', stop, [&](Table first) {
            ++samples;
            QCOMPARE(first.rows(), 129);
            QCOMPARE(first.cell(128, 0), "001");
        }));
        QCOMPARE(samples, 1);
        QCOMPARE(t.rows(), 145001);
        QCOMPARE(t.cell(145000, 1), "hello,world");
        QCOMPARE(t.cell(257, 0), "001");
        QVERIFY(writeFile(path, "other"));
        QVERIFY(output(t).isEmpty());
    }
    void editSortFilterFill() {
        Table t;
        QVERIFY(t.parse("a,b\n10,one\n2,two\n5,three", ',', stop));
        t.edit(2, 1, "two,2");
        QVERIFY(t.sort(0, Sort::Numeric, false, "", stop));
        QCOMPARE(t.order.first(), 2);
        QCOMPARE(t.row(2)[1], "two,2");
        QVERIFY(t.filter(0, QRegularExpression("10"), true, stop));
        QVERIFY(t.fill(1, 0, 2, "{n}-{1}", 9, -1, stop));
        Export spec;
        spec.separator = '\t';
        spec.columns = {1, 0};
        QCOMPARE(output(t, spec), QByteArray("b\ta\n9-2\t2\n8-5\t5"));
        QCOMPARE(Table::infer("one", "prefix-one"), "prefix-{value}");
        t.resetRows();
        QCOMPARE(t.cell(1, 1), "one");
    }
    void transformations() {
        Table t, right;
        QVERIFY(t.parse("id,k,v\n01,x,1\n01,y,2\n02,x,3", ',', stop));
        QVERIFY(right.parse("id,n\n01,A\n01,B", ',', stop));
        Export s;
        s.other = 0;
        s.transform = Transform::Join;
        QCOMPARE(output(t, s, &right),
                 QByteArray("id,k,v,id,n\n01,x,1,01,A\n01,x,1,01,B\n01,y,2,01,A\n01,y,2,01,B\n02,x,3,,"));
        s.other = 1;
        s.transform = Transform::Pivot;
        QCOMPARE(output(t, s), QByteArray("id,x,y\n01,1,2\n02,3,"));
        s.transform = Transform::Unpivot;
        QVERIFY(output(t, s).contains("01,k,x\n01,v,1"));
        s.transform = Transform::Combine;
        s.argument = "|";
        QVERIFY(output(t, s).contains("01,x|y,1|2"));
        s.transform = Transform::Transpose;
        QVERIFY(output(t, s).startsWith("id,01,01,02\n"));
        s.transform = Transform::Merge;
        QVERIFY(output(t, s).contains("01|x,1"));
        QVERIFY(t.parse("k,b\n01|x,2", ',', stop));
        s.transform = Transform::Split;
        QCOMPARE(output(t, s), QByteArray("k1,k2,b\n01,x,2"));
    }
    void queries() {
        Query q;
        q.pattern = R"((?<key>词)(\d+))";
        q.replacement = R"($2-${key})";
        auto r = analyze("𠀀词12\r\n词34", q, stop, 100, {1});
        RegexPreview plan;
        auto sparse = analyze("𠀀词12\r\n词34", q, stop, 100, {}, &plan);
        QVERIFY(sparse.changed);
        QCOMPARE(plan.edits.size(), 2);
        QCOMPARE(plan.edits.first().start, 4);
        QCOMPARE(plan.edits.last().start, 11);
        QCOMPARE(plan.edits.last().bytes, QByteArray("34-词"));
        QCOMPARE(r.count, 2);
        QCOMPARE(r.hits[1].line, 2);
        QCOMPARE(r.output, QStringLiteral("𠀀12-词\r\n词34"));
        q.pattern = "(?=a)";
        q.replacement = "_";
        QCOMPARE(analyze("aa", q, stop).output, "_a_a");
        q.pattern = "(";
        QVERIFY(!analyze("abc", q, stop).error.isEmpty());
        q.mode = Mode::Rules;
        q.pattern = "a=>b\nb=>c";
        QCOMPARE(analyze("a", q, stop).output, "c");
        q.mode = Mode::Filter;
        q.pattern = "a\nb\n\n1";
        q.any = true;
        QCOMPARE(analyze("a1\nb2\nb1", q, stop).output, "a1\nb1");
        q.exclude = true;
        QCOMPARE(analyze("a1\nb2\nb1", q, stop).output, "b2\n");
        q.exclude = false;
        q.mode = Mode::Fuzzy;
        q.pattern = "world";
        QCOMPARE(analyze("hello worle\nother\n", q, stop).output, "hello worle\n");
        q.mode = Mode::Frequency;
        q.pattern = "\\w+";
        QCOMPARE(analyze("x y x", q, stop).output, "2\tx\n1\ty\n");
        q.mode = Mode::Extract;
        QCOMPARE(analyze("x y x", q, stop).output, "x\ny\nx\n");
    }
    void batchFiles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString path = dir.filePath("x.txt");
        QVERIFY(writeFile(path, "id1\nid2"));
        QVERIFY(writeFile(dir.filePath("ignore.txt"), "id3"));
        Query q;
        q.pattern = "id(\\d)";
        q.replacement = "new$1";
        QVector<FilePreview> files;
        auto scan = [&] {
            files.clear();
            scanDirectory(dir.path(), {"*.txt"}, {"ignore*"}, q, stop, [&](FilePreview f) { files << f; });
        };
        scan();
        QCOMPARE(files.size(), 1);
        QCOMPARE(files.first().count, 2);
        QVERIFY(applyFile(files.first(), q, {0}, stop).isEmpty());
        QCOMPARE(loadText(path, stop).text, "id1\nnew2");
        scan();
        QVERIFY(writeFile(path, "external"));
        QVERIFY(!applyFile(files.first(), q, {}, stop).isEmpty());
        QCOMPARE(loadText(path, stop).text, "external");
        q.mode = Mode::Convert;
        q.encoding = "UTF-16BE";
        scan();
        QVERIFY(applyFile(files.first(), q, {}, stop).isEmpty());
        auto src = loadText(path, stop);
        QCOMPARE(src.encoding.name, "UTF-16BE");
        QCOMPARE(src.text, "external");
    }
    void structured() {
        QString error;
        auto pretty = formatText("{\"a\":900719925474099301,\"a\":\"x:\\\"\"}", false, error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(pretty.contains("900719925474099301"));
        QCOMPARE(pretty.count("\"a\""), 2);
        formatText("{", false, error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(formatText("<a><b>2</b></a>", true, error), "<a>\n  <b>2</b>\n</a>");
        formatText("<a></b>", true, error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(formatText("<a><b/>tail</a>", true, error), "<a><b/>tail</a>");
        QCOMPARE(Table::encode({""}, ','), QByteArray("\"\""));
    }
    void fileAndWebPermission() {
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
    void menusAndUndo() {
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
        QCOMPARE(doc->allBytes(), QByteArray("bar bar"));
        doc->undo();
        QCOMPARE(doc->allBytes(), QByteArray("foo foo"));
    }
    void gridWindow() {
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
    void controlledReplacement() {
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
    void dualService() {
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
    void reviewFixes() {
        // 1. 多行嵌套 XML 格式化保持闭合标签缩进、保留空元素内空白，并支持自定义 EOL 与取消。
        {
            QString error;
            QCOMPARE(formatText("<r>\n<a>\n<b>1</b>\n</a>\n</r>", true, error),
                     QString("<r>\n  <a>\n    <b>1</b>\n  </a>\n</r>"));
            QVERIFY(error.isEmpty());
            QCOMPARE(formatText("<r><a><b>1</b>   </a></r>", true, error),
                     QString("<r>\n  <a>\n    <b>1</b>\n  </a>\n</r>"));
            QCOMPARE(formatText("<a>   </a>", true, error), QString("<a>   </a>"));
            QCOMPARE(formatText("{\"a\":1}", false, error, nullptr, "\r\n"), QString("{\r\n  \"a\": 1\r\n}"));
            Stop cancelled{true};
            formatText("{\"a\":1}", false, error, &cancelled);
            QVERIFY(!error.isEmpty());
        }

        // 2. 正则替换模板拒绝 ${} 和溢出序号，不把非 ASCII 数字误解析为 $0；模糊匹配支持空行。
        {
            Query q;
            q.pattern = "(foo)";
            q.replacement = "${}";
            QVERIFY(!analyze("foo", q, stop).error.isEmpty());
            q.replacement = "$99999999999";
            QVERIFY(!analyze("foo", q, stop).error.isEmpty());
            q.replacement = QStringLiteral("$１");
            auto fullwidth = analyze("foo", q, stop);
            QVERIFY(fullwidth.error.isEmpty());
            QCOMPARE(fullwidth.output, QStringLiteral("$１"));

            q.mode = Mode::Fuzzy;
            q.pattern = "a";
            q.distance = 1;
            auto fuzzy = analyze("\n", q, stop);
            QCOMPARE(fuzzy.count, 1);
            QCOMPARE(fuzzy.output, QString("\n"));
            q.distance = 0;
            QCOMPARE(analyze("\n", q, stop).count, 0);
        }

        // 3. 日期排序将非法/空日期归到极小端，且 Combine 面对扩展列不越界。
        {
            Table t;
            QVERIFY(t.parse("d,v\n2020-01-01,a\ninvalid,b\n1960-01-01,c\n", ',', stop));
            QVERIFY(t.sort(0, Sort::Date, false, "yyyy-MM-dd", stop));
            QCOMPARE(t.lastSortInvalid, 1);
            QCOMPARE(t.cell(t.order[0], 0), QString("invalid"));
            QCOMPARE(t.cell(t.order[1], 0), QString("1960-01-01"));
            QCOMPARE(t.cell(t.order[2], 0), QString("2020-01-01"));
            // 全部无法解析的日期格式应显式报错返回 false。
            QVERIFY(!t.sort(0, Sort::Date, false, "HH:mm:ss", stop));
            QVERIFY(!t.error.isEmpty());

            Table c;
            QVERIFY(c.parse("k,v,w\n1,a,x\n1,,y\n1,c,z\n", ',', stop));
            c.edit(2, 3, "extra");
            Export spec;
            spec.transform = Transform::Combine;
            spec.argument = "|";
            const auto combined = output(c, spec);
            QVERIFY(!combined.isEmpty());
            // 原有列保留空值占位（a||c 对应 x|y|z），扩展列首值不带多余前导分隔符
            QVERIFY(combined.contains("1,a||c,x|y|z,extra"));
            QVERIFY(!combined.contains(",|extra"));
        }

        // 4. SearchPanel 提取后不锁死按钮、文件掩码自动 trim、目录频次跨文件聚合。
        {
            QTemporaryDir dir;
            QVERIFY(writeFile(dir.filePath("a.txt"), "foo bar foo"));
            QVERIFY(writeFile(dir.filePath("b.md"), "foo baz"));
            MainWindow w(false);
            w.disableDraftAutoSave();
            auto* menu = w.findChild<QMenu*>("dataMenu");
            for (auto* a : menu->actions())
                if (a->text().startsWith("正则"))
                    a->trigger();
            auto* panel = w.findChild<QDockWidget*>("dataSearch");
            QVERIFY(panel);
            w.currentView()->setInitialContent("foo foo", true);
            auto* edit = panel->findChild<QPlainTextEdit*>();
            QVERIFY(edit);
            edit->setPlainText("foo");
            for (auto* e : panel->findChildren<QLineEdit*>())
                if (e->placeholderText().startsWith("替换为"))
                    e->setText("bar");
            auto button = [&](const QString& text) -> QPushButton* {
                for (auto* b : panel->findChildren<QPushButton*>())
                    if (b->text() == text)
                        return b;
                return nullptr;
            };
            auto* searchBtn = button("查找并预览");
            auto* applyBtn = button("应用勾选");
            auto* extractBtn = button("提取到新标签");
            QVERIFY(searchBtn && applyBtn && extractBtn);
            searchBtn->click();
            QTRY_VERIFY_WITH_TIMEOUT(applyBtn->isEnabled() && extractBtn->isEnabled(), 3000);
            const int tabsBefore = w.tabCount();
            extractBtn->click();
            QTRY_VERIFY_WITH_TIMEOUT(w.tabCount() == tabsBefore + 1, 3000);
            QVERIFY(applyBtn->isEnabled());
            QVERIFY(extractBtn->isEnabled());

            // 切换到目录 + 高频串提取 + 带空格的文件掩码。
            QComboBox *scopeCombo = nullptr, *modeCombo = nullptr;
            for (auto* cb : panel->findChildren<QComboBox*>()) {
                if (cb->findText("目录及子目录") >= 0) scopeCombo = cb;
                if (cb->findText("高频串提取") >= 0) modeCombo = cb;
            }
            QVERIFY(scopeCombo && modeCombo);
            scopeCombo->setCurrentIndex(scopeCombo->findText("目录及子目录"));
            modeCombo->setCurrentIndex(modeCombo->findText("高频串提取"));
            auto* dirEdit = panel->findChild<QLineEdit*>("searchDirectory");
            QVERIFY(dirEdit);
            dirEdit->setText(dir.path());
            for (auto* e : panel->findChildren<QLineEdit*>())
                if (e->text().contains("*.txt"))
                    e->setText("*.txt; *.md");
            edit->setPlainText("\\w+");
            searchBtn->click();
            auto* tree = panel->findChild<QTreeWidget*>();
            QVERIFY(tree);
            QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 2, 3000);
            const int tabs2 = w.tabCount();
            extractBtn->click();
            QTRY_VERIFY_WITH_TIMEOUT(w.tabCount() == tabs2 + 1, 3000);
            const auto freqOut = w.currentView()->document()->allBytes();
            QVERIFY2(freqOut.contains("3\tfoo\n"), freqOut.constData());
        }

        // 5. Assistant 的 find 工具展示行号与所在行上下文。
        {
            MockAiServer server;
            QVERIFY(server.start());
            server.setReplyChunks({"{\"tool\":\"find\",\"query\":\"needle\"}"});
            MainWindow w(false);
            w.disableDraftAutoSave();
            AiSettings s;
            s.enabled = true;
            s.endpointUrl = server.endpointUrl();
            w.setAiSettings(s);
            auto* view = w.currentView();
            view->setInitialContent("line one\nhas needle here\nline three", true);
            view->setByteSelection(0, view->document()->byteLength());
            QString toolPreview;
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
                if (d->windowTitle() == "工具结果") {
                    if (auto* p = d->findChild<QPlainTextEdit*>())
                        toolPreview = p->toPlainText();
                    d->accept();
                    stage = 4;
                    return;
                }
                if (stage == 0) {
                    for (auto* check : d->findChildren<QCheckBox*>())
                        if (check->text().contains("工具请求"))
                            check->setChecked(true);
                    for (auto* input : d->findChildren<QPlainTextEdit*>())
                        if (!input->isReadOnly())
                            input->setPlainText("查找");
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
                } else if (stage == 4) {
                    d->reject();
                }
            });
            drive.start(15);
            showAssistant(&w);
            drive.stop();
            QVERIFY2(toolPreview.contains("第 2 行") && toolPreview.contains("has needle here"),
                     qPrintable(toolPreview));
        }
    }
};
} // namespace litetext::data
