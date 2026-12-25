#pragma once

#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/theme/ThemeManager.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QElapsedTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QtTest/QtTest>

namespace litetext {

class FindBarTests : public QObject {
    Q_OBJECT
private:
    static bool highlighted(ScintillaEditorView* view, int64_t position, bool current = false) {
        return view->send(SCI_INDICATORVALUEAT,
            current ? ScintillaEditorView::kCurrentSearchMatchIndicator : ScintillaEditorView::kSearchMatchIndicator,
            position) != 0;
    }
    static QPushButton* countButton(FindReplaceBar* bar) {
        return bar->findChild<QPushButton*>(QStringLiteral("findCountButton"));
    }

private slots:
    void test_highlights_remain_visible_with_find_focus_and_both_themes() {
        auto& theme = ThemeManager::instance();
        const auto originalTheme = theme.selectedThemeId();
        const auto restoreTheme = qScopeGuard([&]() { theme.setThemeById(originalTheme); });
        MainWindow window(false);
        window.resize(1100, 650);
        window.show();
        auto* view = window.currentScintillaView();
        const auto text = QStringLiteral("Alpha alpha ALPHA\n中文查找：中文匹配，中文高亮。\n").toUtf8();
        view->setInitialContent(text, true);
        auto* bar = window.findReplaceBar();
        QVERIFY(bar->matchCase());
        bar->setMatchCase(false);
        bar->openFind(QStringLiteral("alpha"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 0) && highlighted(view, 6) && highlighted(view, 12), 2000);
        QCOMPARE(view->document()->selection().selectedBytes(), 0);
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        bar->findNextAction();
        QVERIFY(highlighted(view, 0, true));
        QVERIFY(!view->hasFocus());
        bar->findNextAction();
        QVERIFY(!highlighted(view, 0, true));
        QVERIFY(highlighted(view, 6, true));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        for (const auto& name : {QStringLiteral("light"), QStringLiteral("dark")}) {
            theme.setThemeById(name);
            bar->setQueryText(QStringLiteral("中文"));
            const auto first = text.indexOf(QStringLiteral("中文").toUtf8());
            QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, first), 2000);
            bar->findNextAction();
            bar->countMatchesAction();
            QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
            QTest::qWait(30);
            QVERIFY(window.grab().save(QCoreApplication::applicationDirPath() +
                QStringLiteral("/find-highlight-%1.png").arg(name)));
        }
        QCOMPARE(view->document()->allBytes(), text);
        QVERIFY(!view->document()->isModified());
    }

    void test_count_is_explicit_and_editing_invalidates_without_recount() {
        MainWindow window(false);
        window.show();
        auto* view = window.currentScintillaView();
        view->setInitialContent("foo foo FOO", true);
        auto* bar = window.findReplaceBar();
        QVERIFY(bar->matchCase());
        bar->setMatchCase(false);
        bar->openReplace(QStringLiteral("foo"));
        auto* button = countButton(bar);
        QVERIFY(button);
        QTest::qWait(80);
        QCOMPARE(button->text(), QStringLiteral("计数"));
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        QTest::mouseClick(button, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        QCOMPARE(button->text(), QStringLiteral("计数：3"));
        bar->findNextAction();
        bar->findPreviousAction();
        bar->setReplaceText(QStringLiteral("新文本"));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(1));
        QCOMPARE(bar->cachedMatchCount(), 3LL);
        view->setByteSelection(0, 0);
        view->insertUtf8AtCaret("foo ");
        QTest::qWait(80);
        QCOMPARE(button->text(), QStringLiteral("计数"));
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(1));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 4LL, 2000);
        bar->setMatchCase(true);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        bar->setQueryText(QStringLiteral("not found"));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 0LL, 2000);
        QCOMPARE(button->text(), QStringLiteral("计数：0"));
        QVERIFY(!bar->matchStatusText().contains(QStringLiteral("第")));

        view->setInitialContent(QByteArray("x\n").repeated(200000), true);
        bar->setQueryText(QStringLiteral("x"));
        button->click();
        QVERIFY(bar->isCountingInBackground());
        QCOMPARE(button->text(), QStringLiteral("取消计数"));
        button->click();
        QVERIFY(!bar->isCountingInBackground());
        QTest::qWait(80);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QCOMPARE(button->text(), QStringLiteral("计数"));
    }

    void test_unicode_folding_and_locked_selection_highlights_agree_with_count() {
        MainWindow window(false);
        window.show();
        auto* view = window.currentScintillaView();
        const auto text = QStringLiteral("k 外 K K k 外 k\nß ss\nﬃ ffi\n").toUtf8();
        view->setInitialContent(text, true);
        const auto first = text.indexOf(QStringLiteral("K").toUtf8());
        const auto last = text.indexOf(" k", first) + 2;
        view->setByteSelection(first, last);
        auto* bar = window.findReplaceBar();
        bar->setMatchCase(false);
        bar->openFind(QStringLiteral("k"));
        bar->setSelectionOnly(true);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, first), 2000);
        QVERIFY(!highlighted(view, 0));
        QVERIFY(!highlighted(view, text.lastIndexOf('k')));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        view->setByteSelection(0, 0);
        view->insertUtf8AtCaret("prefix ");
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, first + 7), 2000);
        QVERIFY(!highlighted(view, 7));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 3LL, 2000);
        bar->setSelectionOnly(false);
        for (const auto& query : {QStringLiteral("ss"), QStringLiteral("ffi")}) {
            bar->setQueryText(query);
            const auto folded = view->document()->allBytes().indexOf(
                (query == QStringLiteral("ss") ? QStringLiteral("ß") : QStringLiteral("ﬃ")).toUtf8());
            QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, folded), 2000);
            bar->countMatchesAction();
            QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 2000);
        }
    }

    void test_stale_counts_tab_switch_hide_and_close_clear_highlights() {
        MainWindow window(false);
        window.show();
        auto* first = window.currentScintillaView();
        first->setInitialContent("foo bar foo", true);
        auto* bar = window.findReplaceBar();
        bar->openFind(QStringLiteral("foo"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 0), 2000);
        bar->countMatchesAction();
        bar->setQueryText(QStringLiteral("bar"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 4), 2000);
        QTest::qWait(50);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QVERIFY(!highlighted(first, 0));
        auto* second = dynamic_cast<ScintillaEditorView*>(window.createNewTab({}, "bar bar", true));
        QVERIFY(second);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(second, 0), 2000);
        QVERIFY(!highlighted(first, 4));
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 2000);
        window.setCurrentTabIndex(0);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 4), 2000);
        QCOMPARE(bar->cachedMatchCount(), -1LL);
        QVERIFY(!highlighted(second, 0));
        bar->hide();
        QVERIFY(!highlighted(first, 4));
        bar->openFind();
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(first, 4), 2000);
        bar->countMatchesAction();
        QVERIFY(window.closeTab(0, false));
        QTest::qWait(100);
        QCOMPARE(window.currentView(), second);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(second, 0), 2000);
    }

    void test_scroll_rebuilds_only_visible_highlights() {
        MainWindow window(false);
        window.resize(1000, 600);
        window.show();
        auto* view = window.currentScintillaView();
        const QByteArray line("needle text\n");
        view->setInitialContent(line.repeated(10000), true);
        auto* bar = window.findReplaceBar();
        bar->openFind(QStringLiteral("needle"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 0), 2000);
        QVERIFY(!highlighted(view, line.size() * 9000));
        view->send(SCI_SETFIRSTVISIBLELINE, 9000);
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, line.size() * 9000), 2000);
        QVERIFY(!highlighted(view, 0));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        QVERIFY(view->lastHighlightScanBytes() < 65536);
    }

    void test_100mb_single_line_highlighting_reads_only_horizontal_viewport() {
        MainWindow window(false);
        window.resize(1000, 600);
        window.show();
        auto* view = window.currentScintillaView();
        QByteArray text(100'000'000, 'x');
        text.replace(40, 6, "needle");
        text.replace(95'000'000, 6, "needle");
        view->setInitialContent(text, true);
        auto* bar = window.findReplaceBar();
        bar->setMatchCase(true);
        QElapsedTimer timer;
        timer.start();
        bar->openFind(QStringLiteral("needle"));
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 40), 3000);
        const auto initialMs = timer.nsecsElapsed() / 1e6;
        QVERIFY(!highlighted(view, 95'000'000));
        QVERIFY(view->lastHighlightScanBytes() < 65536);
        bar->findNextAction();
        bar->findNextAction();
        QTRY_VERIFY_WITH_TIMEOUT(highlighted(view, 95'000'000), 3000);
        QVERIFY(highlighted(view, 95'000'000, true));
        QVERIFY(!highlighted(view, 40));
        QCOMPARE(bar->matchScanDispatchCount(), uint64_t(0));
        const auto scanBytes = view->lastHighlightScanBytes();
        QVERIFY(scanBytes < 65536);
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 5000);
        qInfo("FindHighlight100MB initial=%.2fms viewportBytes=%lld fullCounts=%llu", initialMs,
            static_cast<long long>(scanBytes), static_cast<unsigned long long>(bar->matchScanDispatchCount()));
        QCOMPARE(view->document()->allBytes(), text);
        QVERIFY(!view->document()->isModified());
    }
};

} // namespace litetext
