#pragma once

#include "app/DocumentManager.h"
#include "core/text/LanguageDetector.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/theme/ThemeManager.h"
#include "SciLexer.h"

#include <QAction>
#include <QFile>
#include <QEventLoop>
#include <QMenu>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTimer>
#include <QtTest/QtTest>

namespace litetext {

class LanguageTests : public QObject {
    Q_OBJECT
private:
    static bool flushDrafts(MainWindow& window) {
        QSignalSpy finished(window.draftController(), &DraftSessionController::flushFinished);
        window.flushAllDrafts();
        return (!finished.isEmpty() || finished.wait(5000)) && finished.last()[1].toBool();
    }
    static int styleAt(ScintillaEditorView& view, const QByteArray& text, const QByteArray& token) {
        return static_cast<int>(view.send(SCI_GETSTYLEAT, static_cast<uptr_t>(text.indexOf(token))));
    }

private slots:
    void test_first_content_detection_cost_is_bounded() {
        const auto sample = QStringLiteral("词条释义：今日天气晴朗，微风和煦，适合校对字词典与语料清洗。\r\n").toUtf8().repeated(800).first(LanguageDetector::kSampleBytes);
        QElapsedTimer timer;
        timer.start();
        const auto result = LanguageDetector::detect(QStringLiteral("large.txt"), sample, false);
        const double elapsed = timer.nsecsElapsed() / 1e6;
        qInfo("LanguageDetection64KiB=%.2f ms", elapsed);
        QCOMPARE(result.language, TextLanguage::PlainText);
        // 冷启动耗时仍单独记录，回归阈值采用多次测量的中位数，避免调度抖动误报。
        QVector<double> samples{elapsed};
        for (int i = 0; i < 4; ++i) {
            timer.restart();
            const auto again = LanguageDetector::detect(QStringLiteral("large.txt"), sample, false);
            samples.append(timer.nsecsElapsed() / 1e6);
            QCOMPARE(again.language, result.language);
        }
        std::sort(samples.begin(), samples.end());
        qInfo("LanguageDetectionMedian=%.2f ms", samples.at(2));
        QVERIFY(samples.at(2) <= 16.0);
    }

    void test_content_detection_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<TextLanguage>("expected");
        QTest::newRow("json-object") << QByteArray(R"({"name":"中文","n":42})") << TextLanguage::Json;
        QTest::newRow("json-array") << QByteArray("[true, null, 42]") << TextLanguage::Json;
        QTest::newRow("json-incomplete") << QByteArray("{\"name\": ") << TextLanguage::Json;
        QTest::newRow("yaml") << QByteArray("server:\n  host: localhost\n  port: 8080\n") << TextLanguage::Yaml;
        QTest::newRow("yaml-chinese-keys") << QStringLiteral("服务:\n  地址: localhost\n  端口: 8080\n").toUtf8() << TextLanguage::Yaml;
        QTest::newRow("xml-declaration") << QByteArray("<?xml version=\"1.0\"?><root/>") << TextLanguage::Xml;
        QTest::newRow("xml-root") << QByteArray("<root><item>value</item></root>") << TextLanguage::Xml;
        QTest::newRow("html") << QByteArray("<!DOCTYPE html><html><body>text</body></html>") << TextLanguage::Html;
        QTest::newRow("html-fragment") << QByteArray("<div class=\"x\">text</div>") << TextLanguage::Html;
        QTest::newRow("java") << QByteArray("public class Demo { public static void main(String[] args) {} }") << TextLanguage::Java;
        QTest::newRow("cpp") << QByteArray("#include <iostream>\nint main() { return 0; }") << TextLanguage::Cpp;
        QTest::newRow("javascript") << QByteArray("const value = 42;\nconsole.log(value);") << TextLanguage::JavaScript;
        QTest::newRow("typescript") << QByteArray("interface User { name: string; }") << TextLanguage::TypeScript;
        QTest::newRow("python") << QByteArray("def hello(name):\n    return name\n") << TextLanguage::Python;
        QTest::newRow("python-shebang") << QByteArray("#!/usr/bin/env python3\nprint('hello')") << TextLanguage::Python;
        QTest::newRow("sql") << QByteArray("select name from users where id = 42;") << TextLanguage::Sql;
        QTest::newRow("css") << QByteArray(".card { color: red; padding: 8px; }") << TextLanguage::Css;
        QTest::newRow("markdown") << QByteArray("# Title\n\n- first\n- second\n") << TextLanguage::Markdown;
        QTest::newRow("prose") << QStringLiteral("这是普通中文笔记。\n明天继续整理资料。\n").toUtf8() << TextLanguage::PlainText;
        QTest::newRow("url") << QByteArray("https://example.com/path\nhttp://localhost:8080/") << TextLanguage::PlainText;
        QTest::newRow("ambiguous-colons") << QByteArray("Time: noon\nPlace: home\n") << TextLanguage::PlainText;
        QTest::newRow("empty") << QByteArray() << TextLanguage::PlainText;
    }

    void test_content_detection() {
        QFETCH(QByteArray, text);
        QFETCH(TextLanguage, expected);
        QCOMPARE(LanguageDetector::detect(QStringLiteral("note.txt"), text).language, expected);
    }

    void test_extensions_and_sample_budget() {
        const QStringList extensions{"txt", "JSON", "yml", "xml", "java", "cpp", "js", "ts", "py", "sql", "html", "css", "md"};
        for (size_t i = 0; i < kTextLanguages.size(); ++i) {
            QCOMPARE(LanguageDetector::detect(QStringLiteral("file.") + extensions[static_cast<qsizetype>(i)], {}).language, kTextLanguages[i]);
            QCOMPARE(languageFromKey(languageKey(kTextLanguages[i])), kTextLanguages[i]);
        }
        QByteArray text(LanguageDetector::kSampleBytes, ' ');
        text.append("public class OutsideSample {}");
        QCOMPARE(LanguageDetector::detect({}, text).language, TextLanguage::PlainText);
        QCOMPARE(languageFromKey(QStringLiteral("unsupported-language")), TextLanguage::Automatic);
    }

    void test_lexers_produce_token_styles_data() {
        QTest::addColumn<TextLanguage>("language");
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QByteArray>("token");
        QTest::addColumn<int>("style");
        QTest::newRow("json-key") << TextLanguage::Json << QByteArray(R"({"name":"中文","count":42,"ok":true})") << QByteArray("name") << SCE_JSON_PROPERTYNAME;
        QTest::newRow("json-number") << TextLanguage::Json << QByteArray(R"({"count":42})") << QByteArray("42") << SCE_JSON_NUMBER;
        QTest::newRow("json-keyword") << TextLanguage::Json << QByteArray(R"({"ok":true})") << QByteArray("true") << SCE_JSON_KEYWORD;
        QTest::newRow("yaml-key") << TextLanguage::Yaml << QByteArray("name: lite\nenabled: true\n") << QByteArray("name") << SCE_YAML_IDENTIFIER;
        QTest::newRow("yaml-keyword") << TextLanguage::Yaml << QByteArray("enabled: true\n") << QByteArray("true") << SCE_YAML_KEYWORD;
        QTest::newRow("xml-string") << TextLanguage::Xml << QByteArray("<root id=\"hello\"/>") << QByteArray("hello") << SCE_H_DOUBLESTRING;
        QTest::newRow("java-keyword") << TextLanguage::Java << QByteArray("public class Demo { String value = \"text\"; }") << QByteArray("public") << SCE_C_WORD;
        QTest::newRow("java-type") << TextLanguage::Java << QByteArray("String value = \"text\";") << QByteArray("String") << SCE_C_WORD2;
        QTest::newRow("java-comment") << TextLanguage::Java << QByteArray("// a comment\nclass A {}") << QByteArray("comment") << SCE_C_COMMENTLINE;
        QTest::newRow("java-text-block") << TextLanguage::Java << QByteArray("String value = \"\"\"\nhello\nworld\n\"\"\";\n") << QByteArray("world") << SCE_C_TRIPLEVERBATIM;
        QTest::newRow("cpp-keyword") << TextLanguage::Cpp << QByteArray("constexpr int value = 42;") << QByteArray("constexpr") << SCE_C_WORD;
        QTest::newRow("javascript-keyword") << TextLanguage::JavaScript << QByteArray("const value = 42;") << QByteArray("const") << SCE_C_WORD;
        QTest::newRow("javascript-template-expression") << TextLanguage::JavaScript << QByteArray("const value = `hello ${true}`;\n") << QByteArray("true") << SCE_C_WORD;
        QTest::newRow("typescript-keyword") << TextLanguage::TypeScript << QByteArray("interface User { name: string; }") << QByteArray("interface") << SCE_C_WORD;
        QTest::newRow("python-keyword") << TextLanguage::Python << QByteArray("def greet():\n    return 'hi'\n") << QByteArray("def") << SCE_P_WORD;
        QTest::newRow("python-string") << TextLanguage::Python << QByteArray("name = 'hello'\n") << QByteArray("hello") << SCE_P_CHARACTER;
        QTest::newRow("sql-keyword") << TextLanguage::Sql << QByteArray("SELECT name FROM users;") << QByteArray("SELECT") << SCE_SQL_WORD;
        QTest::newRow("html-attribute") << TextLanguage::Html << QByteArray("<div class=\"hello\">text</div>") << QByteArray("hello") << SCE_H_DOUBLESTRING;
        QTest::newRow("css-comment") << TextLanguage::Css << QByteArray("/* note */\nbody { color: red; }") << QByteArray("note") << SCE_CSS_COMMENT;
        QTest::newRow("markdown-header") << TextLanguage::Markdown << QByteArray("# Heading\n\ntext\n") << QByteArray("Heading") << SCE_MARKDOWN_HEADER1;
    }

    void test_lexers_produce_token_styles() {
        QFETCH(TextLanguage, language);
        QFETCH(QByteArray, text);
        QFETCH(QByteArray, token);
        QFETCH(int, style);
        ScintillaEditorView view;
        view.setInitialContent(text, true);
        const auto version = view.document()->contentVersion();
        view.document()->setLanguage(language);
        view.send(SCI_COLOURISE, 0, -1);
        QCOMPARE(styleAt(view, text, token), style);
        QCOMPARE(view.document()->allBytes(), text);
        QCOMPARE(view.document()->contentVersion(), version);
        QVERIFY(!view.document()->isModified());
    }

    void test_manual_override_auto_detection_and_tabs_are_independent() {
        MainWindow window(false);
        auto* first = window.currentView();
        first->setInitialContent("{\"value\":42}", true);
        QTRY_COMPARE_WITH_TIMEOUT(first->document()->effectiveLanguage(), TextLanguage::Json, 2000);
        auto* button = window.findChild<QToolButton*>(QStringLiteral("textLanguageButton"));
        QVERIFY(button);
        auto* java = button->menu()->findChild<QAction*>(QStringLiteral("language.java"));
        QVERIFY(java);
        const auto version = first->document()->contentVersion();
        java->trigger();
        QCOMPARE(first->document()->languageSelection(), TextLanguage::Java);
        QCOMPARE(button->text(), QStringLiteral("Java"));
        QCOMPARE(first->document()->contentVersion(), version);
        const QByteArray yaml("server:\n  host: localhost\n  port: 8080\n");
        first->setInitialContent(yaml, true);
        QTest::qWait(350);
        QCOMPARE(first->document()->effectiveLanguage(), TextLanguage::Java);
        auto* second = window.createNewTab({}, "<root><item>text</item></root>", true);
        QTRY_COMPARE_WITH_TIMEOUT(second->document()->effectiveLanguage(), TextLanguage::Xml, 2000);
        window.setCurrentTabIndex(window.indexOfView(first));
        QCOMPARE(button->text(), QStringLiteral("Java"));
        auto* automatic = button->menu()->findChild<QAction*>(QStringLiteral("language.auto"));
        QVERIFY(automatic);
        automatic->trigger();
        QCOMPARE(first->document()->effectiveLanguage(), TextLanguage::Yaml);
        QVERIFY(button->text().contains(QStringLiteral("自动")));
        QCOMPARE(second->document()->effectiveLanguage(), TextLanguage::Xml);
        QCOMPARE(first->document()->allBytes(), yaml);
    }

    void test_language_changes_preserve_buffer_undo_and_plain_text_override() {
        ScintillaEditorView view;
        const QByteArray initial("const value = 42;\n");
        view.setInitialContent(initial, true);
        view.setByteSelection(0, 0);
        view.insertUtf8AtCaret("// note\n");
        const auto bytes = view.document()->allBytes();
        const auto pointer = view.send(SCI_GETDOCPOINTER);
        const auto version = view.document()->contentVersion();
        const auto selection = view.document()->selection();
        for (const auto language : kTextLanguages) {
            view.document()->setLanguage(language);
            view.send(SCI_COLOURISE, 0, -1);
            QCOMPARE(view.send(SCI_GETDOCPOINTER), pointer);
            QCOMPARE(view.document()->allBytes(), bytes);
            QCOMPARE(view.document()->contentVersion(), version);
            QCOMPARE(view.document()->selection().caretByte, selection.caretByte);
            QVERIFY(view.document()->isModified());
        }
        view.document()->setLanguage(TextLanguage::PlainText);
        QTest::qWait(350);
        QCOMPARE(view.document()->effectiveLanguage(), TextLanguage::PlainText);
        view.send(SCI_COLOURISE, 0, -1);
        QCOMPARE(view.send(SCI_GETSTYLEAT, 3), 0);
        view.document()->undo();
        QCOMPARE(view.document()->allBytes(), initial);
        QVERIFY(!view.document()->isModified());
        view.document()->redo();
        QCOMPARE(view.document()->allBytes(), bytes);
    }

    void test_theme_and_font_changes_keep_syntax_colors() {
        ScintillaEditorView view;
        view.setInitialContent("public class Demo {}", true);
        view.document()->setLanguage(TextLanguage::Java);
        const auto previous = ThemeManager::instance().palette().id;
        auto restore = qScopeGuard([previous]() { ThemeManager::instance().setThemeById(previous); });
        for (const auto& id : {QStringLiteral("light"), QStringLiteral("dark")}) {
            ThemeManager::instance().setThemeById(id);
            AppSettings settings;
            settings.fontSizePt = 14;
            view.applyEditorPreferences(settings);
            const auto color = ThemeManager::instance().palette().syntaxKeyword;
            QCOMPARE(view.send(SCI_STYLEGETFORE, SCE_C_WORD), color.red() | (color.green() << 8) | (color.blue() << 16));
            view.send(SCI_COLOURISE, 0, -1);
            QCOMPARE(view.send(SCI_GETSTYLEAT, 1), SCE_C_WORD);
        }
    }

    void test_incremental_large_highlighting_keeps_events_alive() {
        ScintillaEditorView view;
        view.resize(800, 500);
        view.show();
        const QByteArray line("const value = 42; // highlighted incrementally\n");
        const auto text = line.repeated(230000);
        view.setInitialContent(text, true);
        QTest::qWait(30);
        QElapsedTimer elapsed;
        elapsed.start();
        qint64 previous = 0;
        qint64 maxGap = 0;
        QVector<qint64> gaps;
        int ticks = 0;
        bool finished = false;
        QEventLoop loop;
        QTimer heartbeat;
        heartbeat.setTimerType(Qt::PreciseTimer);
        connect(&heartbeat, &QTimer::timeout, &view, [&]() {
            const auto now = elapsed.nsecsElapsed();
            maxGap = qMax(maxGap, now - previous);
            gaps.append(now - previous);
            previous = now;
            ++ticks;
            if (view.send(SCI_GETENDSTYLED) >= text.size()) {
                finished = true;
                loop.quit();
            }
        });
        heartbeat.start(1);
        view.document()->setLanguage(TextLanguage::JavaScript);
        QVERIFY(view.send(SCI_GETENDSTYLED) < text.size());
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        // 使用实际事件循环，避免 QtTest 的轮询休眠被计入界面阻塞。
        loop.exec();
        heartbeat.stop();
        const double maxGapMs = maxGap / 1e6;
        qInfo("IncrementalHighlight=%.1f MB, elapsed=%lld ms, EventLoopMaxGap=%.2f ms", text.size() / 1e6, elapsed.elapsed(), maxGapMs);
        QVERIFY(ticks > 0);
        QVERIFY(finished);
        std::sort(gaps.begin(), gaps.end());
        const auto p99 = gaps.at((gaps.size() * 99 - 1) / 100);
        qInfo("EventLoopP99=%.2f ms", p99 / 1e6);
        QVERIFY(p99 <= 16'000'000);
        QVERIFY(maxGapMs <= 100.0);
        QCOMPARE(view.send(SCI_GETSTYLEAT, text.size() - line.size()), SCE_C_WORD);
        QCOMPARE(view.document()->allBytes(), text);
        QVERIFY(!view.document()->isModified());
    }

    void test_saved_extension_detection_and_reload_keep_manual_selection() {
        QTemporaryDir directory;
        const auto path = directory.filePath(QStringLiteral("sample.json"));
        MainWindow window(false);
        auto* view = window.currentView();
        const auto bytes = QStringLiteral("{\"中文\":true}\r\n").toUtf8();
        view->setInitialContent(bytes, false);
        view->document()->setLanguage(TextLanguage::Java);
        QSignalSpy saved(window.documentManager(), &DocumentManager::saveFinished);
        QVERIFY(window.saveDocumentAs(view, path, false));
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 3000);
        QVERIFY(saved[0][1].toBool());
        QCOMPARE(view->document()->languageSelection(), TextLanguage::Java);
        QCOMPARE(view->loadFromFile(path).error, OpenError::None);
        QCOMPARE(view->document()->languageSelection(), TextLanguage::Java);
        view->document()->setLanguage(TextLanguage::Automatic);
        QCOMPARE(view->document()->effectiveLanguage(), TextLanguage::Json);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), bytes);
    }

    void test_live_detection_and_multiline_comment_recolor_without_forced_full_scan() {
        ScintillaEditorView view;
        view.resize(800, 500);
        view.show();
        const QByteArray json("{\"name\":\"text\"}\n");
        view.setInitialContent(json, true);
        QTRY_COMPARE_WITH_TIMEOUT(view.document()->effectiveLanguage(), TextLanguage::Json, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(styleAt(view, json, "name"), SCE_JSON_PROPERTYNAME, 2000);
        const QByteArray xml("<root id=\"hello\"/>\n");
        view.setInitialContent(xml, true);
        QTRY_COMPARE_WITH_TIMEOUT(view.document()->effectiveLanguage(), TextLanguage::Xml, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(styleAt(view, xml, "hello"), SCE_H_DOUBLESTRING, 2000);
        const QByteArray java("public class Demo {}\n");
        view.setInitialContent(java, true);
        QTRY_COMPARE_WITH_TIMEOUT(view.document()->effectiveLanguage(), TextLanguage::Java, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(view.send(SCI_GETSTYLEAT, 0), SCE_C_WORD, 2000);
        QVERIFY(view.document()->replaceRange(0, 0, "/*", view.document()->contentVersion()));
        QTRY_COMPARE_WITH_TIMEOUT(view.send(SCI_GETSTYLEAT, 2), SCE_C_COMMENT, 2000);
        QVERIFY(view.document()->replaceRange(0, 2, {}, view.document()->contentVersion()));
        QTRY_COMPARE_WITH_TIMEOUT(view.send(SCI_GETSTYLEAT, 0), SCE_C_WORD, 2000);
        QCOMPARE(view.document()->allBytes(), java);
    }

    void test_draft_restores_manual_format_without_text_changes() {
        QTemporaryDir directory;
        const QByteArray text("const original = 42;\n");
        {
            MainWindow first(false);
            first.enableDraftAutoSave(directory.path());
            first.currentView()->insertUtf8AtCaret(text);
            QVERIFY(flushDrafts(first));
            const auto version = first.currentView()->document()->contentVersion();
            first.currentView()->document()->setLanguage(TextLanguage::Xml);
            QCOMPARE(first.currentView()->document()->contentVersion(), version);
            QVERIFY(flushDrafts(first));
        }
        MainWindow restored(false);
        restored.enableDraftAutoSave(directory.path());
        QCOMPARE(restored.restoreDraftSession(), 1);
        QCOMPARE(restored.currentView()->document()->languageSelection(), TextLanguage::Xml);
        QCOMPARE(restored.currentView()->document()->allBytes(), text);
    }
};

} // namespace litetext
