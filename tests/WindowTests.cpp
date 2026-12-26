#include "IntegrationTests.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/storage/AppPaths.h"
#include <QScopeGuard>
#include "ui/commands/CommandRegistry.h"
#include "ui/theme/ThemeManager.h"
#include <QAction>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

void IntegrationTests::test_paged_save_preserves_leading_text_bom() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto previous = AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    auto restore = qScopeGuard([&] { AppPaths::setPortableBaseDir(previous); });
    const auto bom = QByteArray::fromHex("efbbbf");
    const auto body = QByteArray("abcdefg\n").repeated(100000);
    for (bool withBom : {false, true}) {
        const auto prefix = withBom ? bom : QByteArray{};
        QFile file(dir.filePath(withBom ? "with.txt" : "without.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(prefix + body), prefix.size() + body.size());
        file.close();
        MainWindow win(false);
        FileLimits limits;
        limits.forcePaged = true;
        QVERIFY(win.openFile(file.fileName(), false, limits));
        auto doc = win.currentScintillaView()->scintillaDocument();
        QVERIFY(doc->isPaged());
        doc->setByteSelection(0, 0);
        doc->insertUtf8AtCaret(bom);
        QVERIFY(saveAndWait(win, [&] { return win.saveCurrentDocument(false); }));
        const auto saved = doc->pagedSnapshot();
        QCOMPARE(saved->bom, withBom);
        QCOMPARE(saved->size, body.size() + bom.size());
        QCOMPARE(saved->read(0, saved->size), bom + body);
        doc->setByteSelection(4, 4);
        doc->insertUtf8AtCaret("X");
        QVERIFY(saveAndWait(win, [&] { return win.saveCurrentDocument(false); }));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), prefix + bom + QByteArray(body).insert(1, 'X'));
        file.close();

        // 另存为完成通知抵达前，目标已被其他程序改动，不应切换分页数据源。
        QFile target(file.fileName() + ".copy");
        QVERIFY(target.open(QIODevice::WriteOnly));
        QCOMPARE(target.write("old"), 3);
        QVERIFY(target.flush());
        const auto meta = FileIO::queryDiskMeta(target.fileName());
        QCOMPARE(target.write("external"), 8);
        target.close();
        QVERIFY(!doc->acceptSavedSnapshot(target.fileName(), meta, doc->contentVersion()));
        QCOMPARE(doc->filePath(), file.fileName());
        QCOMPARE(doc->pagedSnapshot()->path, file.fileName());
        QVERIFY(doc->diskMeta() == FileIO::queryDiskMeta(file.fileName()));
        QCOMPARE(doc->saveToFile(target.fileName(), true).error, SaveError::ExternallyModified);
        QVERIFY(target.open(QIODevice::ReadOnly));
        QCOMPARE(target.readAll(), QByteArray("oldexternal"));
    }
}

// E01: Chinese path, CJK/Ext-B/Emoji, BOM/no-BOM, LF/CRLF/Mixed/No-trailing-NL byte-exact preservation
void IntegrationTests::test_E01_utf8_bom_eol_and_chinese_path() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString cnDirPath = QDir(tempDir.path()).filePath(QStringLiteral("中文目录_测试"));
    QVERIFY(QDir().mkpath(cnDirPath));

    struct Case {
        QString name;
        QByteArray raw;
        bool expectBom;
        EolStyle expectEol;
    };

    const QByteArray sampleText = QStringLiteral("汉字𠀀表情😀👨‍👩‍👧‍👦").toUtf8();
    const QVector<Case> cases = {
        {QStringLiteral("无BOM_LF.txt"),
         sampleText + "\n第二行\n第三行\n", false, EolStyle::LF},
        {QStringLiteral("带BOM_CRLF.txt"),
         QByteArray("\xEF\xBB\xBF", 3) + sampleText + "\r\n第二行\r\n", true, EolStyle::CRLF},
        {QStringLiteral("混合换行_无尾换行.txt"),
         sampleText + "\r\n中间LF\n末尾无换行", false, EolStyle::Mixed},
        {QStringLiteral("单行无换行.txt"),
         sampleText, false, EolStyle::None}
    };

    MainWindow win(false);
    for (const auto& c : cases) {
        const QString srcPath = QDir(cnDirPath).filePath(c.name);
        const QString dstPath = QDir(cnDirPath).filePath(QStringLiteral("另存_") + c.name);
        {
            QFile f(srcPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(c.raw), c.raw.size());
        }

        IEditorView* ed = win.openFile(srcPath, false);
        QVERIFY(ed != nullptr);
        QCOMPARE(ed->document()->encoding().hasBom, c.expectBom);
        QCOMPARE(ed->document()->encoding().eol, c.expectEol);

        QVERIFY(saveAndWait(win, [&]() { return win.saveDocumentAs(ed, dstPath, false); }));
        QFile outF(dstPath);
        QVERIFY(outF.open(QIODevice::ReadOnly));
        QCOMPARE(outF.readAll(), c.raw);
    }

    const QString mixedPath = QDir(cnDirPath).filePath(QStringLiteral("混合换行_局部改.txt"));
    const QByteArray mixedOrig = QByteArray("首行A\r\n二行B\n末行C");
    {
        QFile f(mixedPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(mixedOrig);
    }
    IEditorView* ed = win.openFile(mixedPath, false);
    QVERIFY(ed != nullptr);
    QVERIFY(ed->document()->replaceRange(0, QByteArray("首行A").size(), QByteArray("首行Z"), ed->document()->contentVersion()));
    QVERIFY(saveAndWait(win, [&]() { return win.saveCurrentDocument(false); }));

    QFile checkF(mixedPath);
    QVERIFY(checkF.open(QIODevice::ReadOnly));
    QCOMPARE(checkF.readAll(), QByteArray("首行Z\r\n二行B\n末行C"));
}

// E02 UI integration: MainWindow refuses invalid UTF-8 / binary without opening tabs
void IntegrationTests::test_E02_window_blocks_invalid_files() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString badPath = QDir(tempDir.path()).filePath(QStringLiteral("bad.txt"));
    { QFile f(badPath); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("a\xFF\xFE", 3); }
    MainWindow win(false);
    QCOMPARE(win.openFile(badPath, false), nullptr);
}

// E03: Independent tabs, dedup open, read-only save failure & external modification detection
void IntegrationTests::test_E03_tabs_readonly_and_external_change() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString p1 = QDir(tempDir.path()).filePath(QStringLiteral("a.txt"));
    const QString p2 = QDir(tempDir.path()).filePath(QStringLiteral("b.txt"));
    const QString pSaveAs = QDir(tempDir.path()).filePath(QStringLiteral("a_copy.txt"));
    {
        QFile f1(p1); QVERIFY(f1.open(QIODevice::WriteOnly)); f1.write("original A");
        QFile f2(p2); QVERIFY(f2.open(QIODevice::WriteOnly)); f2.write("original B");
    }

    MainWindow win(false);
    IEditorView* ed1 = win.openFile(p1, false);
    IEditorView* ed2 = win.openFile(p2, false);
    QVERIFY(ed1 && ed2);
    QCOMPARE(win.tabCount(), 2);

    QCOMPARE(win.openFile(p1, false), ed1);
    QCOMPARE(win.tabCount(), 2);
    QCOMPARE(win.currentView(), ed1);

    QVERIFY(ed1->document()->replaceRange(0, 8, "edited A", ed1->document()->contentVersion()));
    QVERIFY(ed2->document()->replaceRange(0, 8, "edited B", ed2->document()->contentVersion()));
    QVERIFY(ed1->document()->isModified());
    QVERIFY(ed2->document()->isModified());

#ifdef _WIN32
    const std::wstring p1W = QDir::toNativeSeparators(p1).toStdWString();
    QVERIFY(SetFileAttributesW(p1W.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
    const SaveResult roRes = ed1->saveToFile(p1, false);
    QCOMPARE(roRes.error, SaveError::ReadOnlyTarget);
    QVERIFY(ed1->document()->isModified());
    QCOMPARE(ed1->document()->allBytes(), QByteArray("edited A A"));
    {
        QFile check(p1); QVERIFY(check.open(QIODevice::ReadOnly));
        QCOMPARE(check.readAll(), QByteArray("original A"));
    }
    QVERIFY(saveAndWait(win, [&]() { return win.saveDocumentAs(ed1, pSaveAs, false); }));
    {
        QFile check(pSaveAs); QVERIFY(check.open(QIODevice::ReadOnly));
        QCOMPARE(check.readAll(), QByteArray("edited A A"));
    }
    SetFileAttributesW(p1W.c_str(), FILE_ATTRIBUTE_NORMAL);
#endif

    QTest::qWait(20);
    {
        QFile ext(p2); QVERIFY(ext.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ext.write("EXTERNALLY MODIFIED CONTENT");
    }
    QVERIFY(ed2->hasExternalModification());
    const SaveResult extRes = ed2->saveToFile(p2, true);
    QCOMPARE(extRes.error, SaveError::ExternallyModified);
    {
        QFile check(p2); QVERIFY(check.open(QIODevice::ReadOnly));
        QCOMPARE(check.readAll(), QByteArray("EXTERNALLY MODIFIED CONTENT"));
    }
}

// E06 + Regression for Bug #1: openFile & restoreDraftSession preserve user tabWidth/useSpacesForTab!
void IntegrationTests::test_E06_preferences_default_save_dir_and_open_preserves_indent() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString cfgPath = QDir(tempDir.path()).filePath(QStringLiteral("app_settings.json"));
    const QString customSaveDir = QDir(tempDir.path()).filePath(QStringLiteral("我的默认保存目录"));
    const QString customDraftDir = QDir(tempDir.path()).filePath(QStringLiteral("自定义草稿目录"));

    AppSettings orig;
    orig.defaultSaveDir = customSaveDir;
    orig.defaultNewFileEol = EolStyle::LF;
    orig.draftAutoSaveEnabled = true;
    orig.customDraftDir = customDraftDir;
    orig.fontFamily = QStringLiteral("Consolas");
    orig.fontSizePt = 13;
    orig.tabWidth = 2;
    orig.useSpacesForTab = false;
    orig.defaultWordWrap = true;
    orig.showLineNumbers = false;
    orig.highlightCurrentLine = false;
    orig.showToolbarLabels = true;

    QVERIFY(AppSettingsStore::save(orig, cfgPath));
    const AppSettings loaded = AppSettingsStore::load(cfgPath);
    QCOMPARE(loaded.defaultSaveDir, customSaveDir);
    QCOMPARE(loaded.defaultNewFileEol, EolStyle::LF);
    QCOMPARE(loaded.draftAutoSaveEnabled, true);
    QCOMPARE(loaded.customDraftDir, customDraftDir);
    QCOMPARE(loaded.fontFamily, QStringLiteral("Consolas"));
    QCOMPARE(loaded.fontSizePt, 13);
    QCOMPARE(loaded.tabWidth, 2);
    QCOMPARE(loaded.useSpacesForTab, false);
    QCOMPARE(loaded.defaultWordWrap, true);
    QCOMPARE(loaded.showLineNumbers, false);
    QCOMPARE(loaded.highlightCurrentLine, false);
    QCOMPARE(loaded.showToolbarLabels, true);

    MainWindow win(false);
    win.setAppSettings(loaded, false);

    IEditorView* newTab = win.createNewTab(QStringLiteral("测试词条"));
    auto* sciNew = dynamic_cast<ScintillaEditorView*>(newTab);
    QVERIFY(sciNew != nullptr);
    QCOMPARE(newTab->document()->encoding().eol, EolStyle::LF);
    QVERIFY(newTab->wordWrap());
    QCOMPARE(static_cast<int>(sciNew->send(SCI_GETTABWIDTH)), 2);
    QCOMPARE(static_cast<int>(sciNew->send(SCI_GETUSETABS)), 1);
    QCOMPARE(static_cast<int>(sciNew->send(SCI_GETMARGINWIDTHN, 0)), 0);

    // Regression check for Bug #1: opening a disk file must keep tabWidth=2 & useTabs=1!
    const QString diskFile = QDir(tempDir.path()).filePath(QStringLiteral("sample.txt"));
    { QFile f(diskFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("hello\nworld\n"); }
    IEditorView* opened = win.openFile(diskFile, false);
    auto* sciOpened = dynamic_cast<ScintillaEditorView*>(opened);
    QVERIFY(sciOpened != nullptr);
    QCOMPARE(static_cast<int>(sciOpened->send(SCI_GETTABWIDTH)), 2);
    QCOMPARE(static_cast<int>(sciOpened->send(SCI_GETUSETABS)), 1);

    const QString resolvedSavePath = win.resolveInitialSavePath(newTab);
    QCOMPARE(QFileInfo(resolvedSavePath).absolutePath(), QDir::cleanPath(customSaveDir));
    QCOMPARE(QFileInfo(resolvedSavePath).fileName(), QStringLiteral("测试词条.txt"));
    QVERIFY(QDir(customSaveDir).exists());

    newTab->insertUtf8AtCaret(QStringLiteral("写入自定义草稿目录").toUtf8());
    QVERIFY(flushDrafts(win));
    QVERIFY(!newTab->draftId().isEmpty());
    QVERIFY(QFileInfo::exists(DraftStore(customDraftDir).draftFilePath(newTab->draftId())));
}

// Verify theme switching & CommandRegistry dynamic action enable/disable synchronization
void IntegrationTests::test_theme_switching_and_command_registry_sync() {
    MainWindow win(false);
    auto* cmd = win.commandRegistry();
    win.showAiSidebar();
    QVERIFY(cmd->action(CommandId::ViewAiSidebar)->isChecked());
    QVERIFY(cmd->action(CommandId::EditUndo) != nullptr);
    QVERIFY(!cmd->action(CommandId::EditUndo)->isEnabled());
    QVERIFY(!cmd->action(CommandId::EditCopy)->isEnabled());

    IEditorView* v = win.currentView();
    v->insertUtf8AtCaret("hello");
    QVERIFY(cmd->action(CommandId::EditUndo)->isEnabled());

    v->setByteSelection(0, 5);
    QVERIFY(cmd->action(CommandId::EditCopy)->isEnabled());

    // Theme switch roundtrip (Light -> Dark -> Light)
    AppSettings s = win.appSettings();
    s.themeId = QStringLiteral("dark");
    win.setAppSettings(s, false);
    QCOMPARE(ThemeManager::instance().currentThemeId(), QStringLiteral("dark"));

    s.themeId = QStringLiteral("light");
    win.setAppSettings(s, false);
    QCOMPARE(ThemeManager::instance().currentThemeId(), QStringLiteral("light"));
}

void IntegrationTests::test_background_open_cancel_deduplicate_and_keep_new_input() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath(QStringLiteral("词典.txt"));
    const QByteArray rows = QStringLiteral("汉字词义𠀀\r\n").toUtf8().repeated(220000);
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("\xef\xbb\xbf", 3), 3);
    QCOMPARE(file.write(rows), rows.size());
    file.close();
    MainWindow win(false);
    auto* original = win.currentView();
    win.requestOpenFile(path, false);
    QVERIFY(win.isOpeningFile());
    win.cancelFileOpen();
    QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 2000);
    QCOMPARE(win.currentView(), original);
    QCOMPARE(win.tabCount(), 1);
    win.requestOpenFile(path, false);
    win.requestOpenFile(path, false);
    original->insertUtf8AtCaret("keep typing");
    QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 5000);
    QCOMPARE(win.tabCount(), 2);
    QCOMPARE(original->document()->allBytes(), QByteArray("keep typing"));
    auto* loaded = win.currentView();
    QVERIFY(loaded != original);
    QVERIFY(loaded->document()->encoding().hasBom);
    QCOMPARE(loaded->document()->allBytes(), rows);
    QVERIFY(!loaded->document()->isModified());
    loaded->insertUtf8AtCaret("changed");
    QVERIFY(loaded->document()->canUndo());
    loaded->document()->undo();
    QCOMPARE(loaded->document()->allBytes(), rows);

    QFile invalid(dir.filePath("invalid.bin"));
    QVERIFY(invalid.open(QIODevice::WriteOnly));
    QCOMPARE(invalid.write("x\0y", 3), 3);
    invalid.close();
    auto* queue = win.findChild<FileOpenQueue*>();
    QVERIFY(queue);
    bool busyDuringCallback = false;
    QStringList order;
    connect(queue, &FileOpenQueue::finished, &win, [&](const QString& filePath, bool) {
        order.append(filePath);
        if (filePath == invalid.fileName()) {
            busyDuringCallback = queue->busy();
            win.requestOpenFile(path, false);
        }
    });
    win.requestOpenFile(invalid.fileName(), false);
    QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 2000);
    QCOMPARE(win.tabCount(), 2);
    QCOMPARE(win.currentView(), loaded);
    QVERIFY(busyDuringCallback);
    QCOMPARE(order, QStringList({invalid.fileName(), path}));

    win.requestModeChange(loaded->document()->docId(), loaded->document()->contentVersion(), true);
    loaded->insertUtf8AtCaret("edit");
    QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 5000);
    QVERIFY(!loaded->document()->isPaged());
    QVERIFY(loaded->document()->allBytes().contains("edit"));
}

} // namespace litetext
