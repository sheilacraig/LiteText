#include "PhaseFourTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/io/TextCodec.h"
#include "core/storage/AppPaths.h"
#include "core/text/DiffEngine.h"
#include "ui/data/DataTools.h"
#include "ui/widgets/FindReplaceBar.h"
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <atomic>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

namespace {

// 由菜单触发真实的模态对话框，在它的事件循环中查找并操作控件。
bool exerciseDialog(QMenu* menu, const QString& actionName, const QString& dialogName,
                    const QString& buttonName = {}) {
    auto* action = menu->findChild<QAction*>(actionName);
    if (!action || !action->isEnabled()) return false;

    bool matched = false;
    QTimer probe;
    probe.setSingleShot(true);
    QObject::connect(&probe, &QTimer::timeout, &probe, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        matched = dialog->objectName() == dialogName;
        if (matched && !buttonName.isEmpty()) {
            auto* button = dialog->findChild<QPushButton*>(buttonName);
            matched = button && button->isEnabled();
            if (matched) button->click();
        }
        if (dialog->isVisible()) dialog->reject();
    });
    probe.start(0);
    action->trigger();
    return matched;
}

} // namespace

// 9. UI 集成：状态栏快速浏览模式按钮、FindReplaceBar 大文件全文替换 + 一步撤销、SearchPanel 大文件正则替换
void PhaseFourTests::uiPagedReplaceUndoModeToggleAndSearchPanel() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString prevBase = AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    struct RestoreBase {
        QString prev;
        ~RestoreBase() { AppPaths::setPortableBaseDir(prev); }
    } guard{prevBase};

    QByteArray content;
    for (int i = 0; i < 200; ++i)
        content += QStringLiteral("item_%1 alpha_token value=%2\n").arg(i, 3, 10, QLatin1Char('0')).arg(i).toUtf8();
    const QString path = dir.filePath(QStringLiteral("ui_paged.txt"));
    QVERIFY(writeBytes(path, content));

    MainWindow win(false);
    // 回归守卫：绝不引入名为 pagedControls 的控件
    QVERIFY(!win.findChild<QWidget*>(QStringLiteral("pagedControls")));
    auto* largeMenu = win.menuBar()->findChild<QMenu*>(QStringLiteral("largeFileMenu"));
    QVERIFY(largeMenu != nullptr);

    FileLimits limits;
    limits.forcePaged = true;
    auto* view = win.openFile(path, false, limits);
    QVERIFY(view != nullptr);
    auto doc = win.currentScintillaView()->scintillaDocument();
    QVERIFY(doc->isPaged());

    // 状态栏应显示「快速浏览」模式切换按钮
    auto* modeBtn = win.findChild<QToolButton*>(QStringLiteral("documentModeButton"));
    QVERIFY(modeBtn != nullptr);
    QCOMPARE(modeBtn->text(), QStringLiteral("快速浏览"));

    QVERIFY(exerciseDialog(largeMenu, "largeFile.sortDedupe", "largeFileSortDedupeDialog"));
    QVERIFY(exerciseDialog(largeMenu, "largeFile.split", "largeFileSplitDialog"));
    QVERIFY(exerciseDialog(largeMenu, "largeFile.merge", "largeFileMergeDialog"));
    QVERIFY(exerciseDialog(largeMenu, "largeFile.controller", "largeFileControllerDialog", "switchBrowseModeButton"));
    QTRY_VERIFY(!doc->isPaged());
    QCOMPARE(doc->allBytes(), content);
    QVERIFY(exerciseDialog(largeMenu, "largeFile.controller", "largeFileControllerDialog", "switchBrowseModeButton"));
    QTRY_VERIFY(doc->isPaged());
    const int originalTab = win.currentTabIndex();
    QVERIFY(exerciseDialog(largeMenu, "largeFile.controller", "largeFileControllerDialog", "openSliceButton"));
    QTRY_VERIFY(win.currentTabIndex() != originalTab);
    QCOMPARE(win.currentView()->document()->allBytes(), content);
    QVERIFY(win.closeTab(win.currentTabIndex(), false));
    QCOMPARE(win.currentTabIndex(), originalTab);

    // FindReplaceBar 全文替换 + Ctrl+Z 一步撤销
    auto* bar = win.findReplaceBar();
    bar->openReplace();
    bar->setQueryText(QStringLiteral("alpha_token"));
    bar->setReplaceText(QStringLiteral("OMEGA_TOKEN"));
    bar->setMatchCase(true);
    bar->replaceAllAction();
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing() && bar->lastReplacementCount() == 200, 10000);

    const auto afterReplace = doc->pagedSnapshot();
    QVERIFY(afterReplace != nullptr);
    const QByteArray expectedReplaced = QByteArray(content).replace("alpha_token", "OMEGA_TOKEN");
    QCOMPARE(afterReplace->read(0, afterReplace->size), expectedReplaced);

    // 一步撤销恢复原文
    QVERIFY(doc->canUndo());
    doc->undo();
    const auto afterUndo = doc->pagedSnapshot();
    QCOMPARE(afterUndo->read(0, afterUndo->size), content);
    QVERIFY(!doc->isModified());

    // SearchPanel 支持大文件全文正则预览与全文替换
    for (auto* act : largeMenu->actions()) {
        if (act->objectName() == QStringLiteral("largeFile.search")) act->trigger();
    }
    auto* panel = win.findChild<QDockWidget*>(QStringLiteral("dataSearch"));
    QVERIFY(panel != nullptr);
    auto* patternEdit = panel->findChild<QPlainTextEdit*>();
    QVERIFY(patternEdit != nullptr);
    patternEdit->setPlainText(QStringLiteral(R"(value=(\d+))"));
    for (auto* e : panel->findChildren<QLineEdit*>()) {
        if (e->placeholderText().startsWith(QStringLiteral("替换为"))) e->setText(QStringLiteral("V[$1]"));
    }
    QPushButton *searchBtn = nullptr, *applyBtn = nullptr;
    for (auto* b : panel->findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("查找并预览")) searchBtn = b;
        if (b->text() == QStringLiteral("应用勾选")) applyBtn = b;
    }
    QVERIFY(searchBtn && applyBtn);
    searchBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(searchBtn->isEnabled() && applyBtn->isEnabled(), 10000);
    auto* tree = panel->findChild<QTreeWidget*>();
    QVERIFY(tree != nullptr);
    QCOMPARE(tree->topLevelItemCount(), 1);
    QCOMPARE(tree->topLevelItem(0)->text(1), QStringLiteral("200"));

    applyBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(searchBtn->isEnabled() && doc->isModified(), 10000);
    const auto afterRegex = doc->pagedSnapshot();
    QVERIFY(afterRegex->read(0, 128).contains("V[0]"));
    QVERIFY(!afterRegex->read(0, 128).contains("value=0"));

    // 同样支持一步撤销
    doc->undo();
    QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size), content);
}

// 10. 评审缺陷专项回归：#27/#44 分页单点替换、#36/#63/#73 取消不报成功且无残余文件、#37 数字+去重不丢行、
//     #38 递归哈希子桶、#39/#40 频次默认输出与非法模式拒绝、#52 替换撤销保留脏标记、#56 拒绝非 UTF-8、#1/#2 Diff 取消
void PhaseFourTests::reviewRegressionFixes() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString prevBase = AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    struct RestoreBase {
        QString prev;
        ~RestoreBase() { AppPaths::setPortableBaseDir(prev); }
    } guard{prevBase};

    // 1) #27 & #44 & #52: 分页单点替换只替换当前选中命中 + 只读守卫 + 替换前有未保存修改撤销后仍为 modified
    {
        const QByteArray orig = QByteArrayLiteral("alpha alpha alpha\n");
        const QString p = dir.filePath(QStringLiteral("replace_one.txt"));
        QVERIFY(writeBytes(p, orig));
        MainWindow win(false);
        FileLimits lim;
        lim.forcePaged = true;
        QVERIFY(win.openFile(p, false, lim) != nullptr);
        auto doc = win.currentScintillaView()->scintillaDocument();
        QVERIFY(doc->isPaged());
        auto* bar = win.findReplaceBar();
        bar->openReplace();
        bar->setQueryText(QStringLiteral("alpha"));
        bar->setReplaceText(QStringLiteral("BETA"));
        bar->setMatchCase(true);
        doc->setByteSelection(0, 5);
        bar->replaceOneAction();
        // 只能替换第 1 处，绝不能替换整篇文档！
        QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                 QByteArrayLiteral("BETA alpha alpha\n"));

        // 只读模式下单次替换无效
        doc->setReadOnlyMode(true);
        doc->setByteSelection(5, 10);
        bar->replaceOneAction();
        QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                 QByteArrayLiteral("BETA alpha alpha\n"));
        doc->setReadOnlyMode(false);

        // #52: 当前页有未保存改动（undo 栈此时为空），再执行全文件替换并 Ctrl+Z 撤销 -> 必须保持 isModified()==true！
        QVERIFY(doc->isModified());
        bar->replaceAllAction();
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing() && bar->lastReplacementCount() == 2, 10000);
        QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                 QByteArrayLiteral("BETA BETA BETA\n"));
        doc->undo();
        QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                 QByteArrayLiteral("BETA alpha alpha\n"));
        QVERIFY(doc->isModified());
        QVERIFY(doc->canUndo());
        doc->undo();
        QCOMPARE(doc->allBytes(), QByteArrayLiteral("alpha alpha alpha\n"));
        QVERIFY(!doc->isModified());
        doc->redo();
        QCOMPARE(doc->allBytes(), QByteArrayLiteral("BETA alpha alpha\n"));
        doc->redo();
        QCOMPARE(doc->allBytes(), QByteArrayLiteral("BETA BETA BETA\n"));
    }

    // 2) #36 & #63 & #73: 运行中途取消必须返回 ok=false，且不残留输出文件或已提交分片
    {
        QByteArray raw;
        for (int i = 0; i < 4000; ++i) raw += QStringLiteral("line_%1_payload_abcdef\n").arg(i).toUtf8();
        const QString src = dir.filePath(QStringLiteral("cancel_src.txt"));
        QVERIFY(writeBytes(src, raw));
        const auto pf = PagedFile::open(src);

        // 取消 sortExternal
        std::atomic<bool> stopSort{false};
        const QString sortOut = dir.filePath(QStringLiteral("cancel_sort.txt"));
        ExternalSortOptions sOpts;
        sOpts.runBudgetBytes = 32 * 1024;
        const auto sr = LargeFileOps::sortExternal(pf, sortOut, sOpts, stopSort,
            [&](qint64, qint64) { stopSort = true; });
        QVERIFY(!sr.ok);
        QVERIFY(!sr.error.isEmpty());
        QVERIFY(!QFileInfo::exists(sortOut));

        // 取消 dedupeExternal
        std::atomic<bool> stopDedupe{false};
        const QString dedupeOut = dir.filePath(QStringLiteral("cancel_dedupe.txt"));
        const auto dr = LargeFileOps::dedupeExternal(pf, dedupeOut, {}, stopDedupe,
            [&](qint64, qint64) { stopDedupe = true; });
        QVERIFY(!dr.ok);
        QVERIFY(!dr.error.isEmpty());
        QVERIFY(!QFileInfo::exists(dedupeOut));

        // 取消 filterToFile
        std::atomic<bool> stopFilt{false};
        const QString filtOut = dir.filePath(QStringLiteral("cancel_filter.txt"));
        data::Query fq;
        fq.mode = data::Mode::Filter;
        fq.pattern = QStringLiteral("line_");
        const auto fr = LargeFileOps::filterToFile(pf, fq, filtOut, stopFilt,
            [&](qint64, qint64) { stopFilt = true; });
        QVERIFY(!fr.ok);
        QVERIFY(!fr.error.isEmpty());
        QVERIFY(!QFileInfo::exists(filtOut));

        // 取消 splitFile（先产生至少 1 个已提交分片再取消，确认回滚清理全部残余分片）
        std::atomic<bool> stopSplit{false};
        const QString splitDir = dir.filePath(QStringLiteral("cancel_split"));
        SplitOptions spOpts;
        spOpts.mode = SplitMode::ByLines;
        spOpts.value = 10;
        spOpts.outputDir = splitDir;
        const auto spr = LargeFileOps::splitFile(pf, spOpts, stopSplit,
            [&](qint64, qint64) { stopSplit = true; });
        QVERIFY(!spr.ok);
        QVERIFY(spr.outputFiles.isEmpty());
        QVERIFY(QDir(splitDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
    }

    // 3) #37: 数值排序 + 去重绝不能把不同非数字行或 "1"/"1.0"/" 1 " 静默合并
    {
        const QString p = dir.filePath(QStringLiteral("num_unique.txt"));
        QVERIFY(writeBytes(p, QByteArrayLiteral("foo\nbar\nfoo\n1\n1.0\n 1 \n1\n2\n")));
        const auto pf = PagedFile::open(p);
        ExternalSortOptions opts;
        opts.numeric = true;
        opts.unique = true;
        std::atomic<bool> stop{false};
        const QString out = dir.filePath(QStringLiteral("num_unique_out.txt"));
        const auto r = LargeFileOps::sortExternal(pf, out, opts, stop);
        QVERIFY2(r.ok, qPrintable(r.error));
        const auto lines = QString::fromUtf8(readAll(out)).split('\n', Qt::SkipEmptyParts);
        // 仅去除完全重复的 "foo" 和 "1"，保留 "bar", "foo", " 1 ", "1", "1.0", "2" 共 6 行
        QCOMPARE(lines.size(), 6);
        QVERIFY(lines.contains(QStringLiteral("foo")));
        QVERIFY(lines.contains(QStringLiteral("bar")));
        QVERIFY(lines.contains(QStringLiteral("1")));
        QVERIFY(lines.contains(QStringLiteral("1.0")));
        QVERIFY(lines.contains(QStringLiteral(" 1 ")));
        QVERIFY(lines.contains(QStringLiteral("2")));
    }

    // 4) #38 & 7.B: 高基数 + 4 KiB 预算确保真实触发递归子桶拆分（严格断言 subBucketSplits > 0），保序无残留
    {
        QByteArray raw;
        QStringList expected;
        QSet<QString> seen;
        for (int i = 0; i < 10000; ++i) {
            const int id = (i * 997 + 3) % 9000;
            const QString line = QStringLiteral("uniq_key_%1_payload_0123456789abcdef_0123456789abcdef_extra")
                                     .arg(id, 5, 10, QLatin1Char('0'));
            raw += line.toUtf8() + '\n';
            if (!seen.contains(line)) {
                seen.insert(line);
                expected.append(line);
            }
        }
        const QString p = dir.filePath(QStringLiteral("subbucket_src.txt"));
        QVERIFY(writeBytes(p, raw));
        const QString tmpParent = dir.filePath(QStringLiteral("subbucket_tmp"));
        QVERIFY(QDir().mkpath(tmpParent));
        ExternalDedupeOptions opts;
        opts.memoryBudgetBytes = 4 * 1024; // 128 桶每桶 ~70 唯一键 × ~112 B ≈ 7.8 KiB > 4 KiB -> 必触发递归子桶
        opts.tempDir = tmpParent;
        std::atomic<bool> stop{false};
        const QString out = dir.filePath(QStringLiteral("subbucket_out.txt"));
        const auto r = LargeFileOps::dedupeExternal(PagedFile::open(p), out, opts, stop);
        QVERIFY2(r.ok, qPrintable(r.error));
        QVERIFY2(r.subBucketSplits > 0, "Expected recursive sub-bucket split to be triggered");
        QCOMPARE(r.outputLines, qint64(expected.size()));
        QCOMPARE(QString::fromUtf8(readAll(out)).split('\n', Qt::SkipEmptyParts), expected);
        QVERIFY(QDir(tmpParent).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
    }

    // 5) #39 & #40: queryPaged 频次统计默认 extractByteLimit==0 正常输出 + 拒绝不支持模式
    {
        const QString p = dir.filePath(QStringLiteral("freq_default.txt"));
        QVERIFY(writeBytes(p, QByteArrayLiteral("cat dog cat\n")));
        const auto pf = PagedFile::open(p);
        std::atomic<bool> stop{false};
        data::Query q;
        q.mode = data::Mode::Frequency;
        q.pattern = QStringLiteral("[a-z]+");
        const auto fr = LargeFileOps::queryPaged(pf, q, stop); // default extractByteLimit = 0
        QVERIFY(fr.error.isEmpty());
        QVERIFY(fr.extracted.contains("2\tcat\n"));
        QVERIFY(fr.extracted.contains("1\tdog\n"));

        q.mode = data::Mode::Rules;
        QVERIFY(!LargeFileOps::queryPaged(pf, q, stop).error.isEmpty());
        q.mode = data::Mode::Fuzzy;
        QVERIFY(!LargeFileOps::queryPaged(pf, q, stop).error.isEmpty());
    }

    // 6) #56 & 7.A: 非 UTF-8（首段即非法，或前 300 KiB 合法 ASCII 后部混入 GBK 坏字节）均须严格拒绝，绝不静默损字
    {
        const QString u16 = dir.filePath(QStringLiteral("utf16.txt"));
        QVERIFY(writeBytes(u16, QByteArray::fromHex("fffe41004200")));
        const QString gb = dir.filePath(QStringLiteral("gb18030.txt"));
        QVERIFY(writeBytes(gb, QByteArray::fromHex("d6d0cec40a"))); // "中文\n" in GBK
        FileLimits lim;
        lim.forcePaged = true;
        QVERIFY(TextCodec::inspect(u16, lim, nullptr).error != OpenError::None);
        QVERIFY(TextCodec::inspect(gb, lim, nullptr).error != OpenError::None);

        // 首 300 KiB 合法 ASCII，尾部混入 GBK 字节 -> streamLines 流式处理全程拦截并禁止写出残缺输出
        QByteArray lateBad = QByteArray("valid_ascii_line_0123456789\n").repeated(12000);
        lateBad += QByteArray::fromHex("d6d0cec40a");
        const QString latePath = dir.filePath(QStringLiteral("late_gbk.txt"));
        QVERIFY(writeBytes(latePath, lateBad));
        std::atomic<bool> stop{false};
        const QString badSortOut = dir.filePath(QStringLiteral("late_gbk_sorted.txt"));
        const auto badSort = LargeFileOps::sortExternal(PagedFile::open(latePath), badSortOut, {}, stop);
        QVERIFY(!badSort.ok);
        QVERIFY(badSort.error.contains(QStringLiteral("UTF-8")));
        QVERIFY(!QFileInfo::exists(badSortOut));
        const QString badDedupeOut = dir.filePath(QStringLiteral("late_gbk_deduped.txt"));
        const auto badDedupe = LargeFileOps::dedupeExternal(PagedFile::open(latePath), badDedupeOut, {}, stop);
        QVERIFY(!badDedupe.ok);
        QVERIFY(badDedupe.error.contains(QStringLiteral("UTF-8")));
        QVERIFY(!QFileInfo::exists(badDedupeOut));
    }

    // 7) #1/#2: DiffEngine 取消契约
    {
        std::atomic<bool> stop{true};
        QVERIFY(DiffEngine::compute(QStringLiteral("abc"), QStringLiteral("xyz"), &stop).isEmpty());
    }
}

} // namespace litetext
