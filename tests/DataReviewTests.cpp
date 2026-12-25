#include "PhaseThreeTests.h"
#include "ui/MainWindow.h"
#include "core/document/IEditorView.h"
#include "MockAiServer.h"
#include "core/data/Query.h"
#include "core/io/FileIO.h"
#include "ui/data/DataTools.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDockWidget>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext::data {

void PhaseThreeTests::reviewFixes() {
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
        Export spec;
        spec.transform = Transform::Combine;
        spec.argument = "|";
        QVERIFY(c.parse("k,v,w\n1,a,x\n1,,y,extra\n1,c,z\n", ',', stop));
        QVERIFY(output(c, spec).isEmpty());
        QVERIFY(c.parse("k,v,w\n1,a,x\n1,,y\n1,c,z\n", ',', stop));
        // 明确扩展表头后再编辑新列，仍覆盖合并时各行字段数不同的情形。
        QVERIFY(!c.edit(2, 3, "extra"));
        c.header.append("new");
        QVERIFY(c.edit(2, 3, "extra"));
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

} // namespace litetext::data
