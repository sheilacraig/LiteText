#include "PhaseTwoTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "core/storage/AppPaths.h"
#include "core/io/FileIO.h"
#include "core/text/ReplaceOrchestrator.h"
#include <QInputMethodEvent>
#include "ui/editor/EditorTools.h"
#include "ui/theme/ThemeManager.h"
#include "ui/commands/CommandRegistry.h"
#include <QAction>
#include <QMenu>
#include <QToolBar>
#include <QToolButton>
#include <QScopeGuard>
#include <QFontDatabase>
#include <QDialog>
#include <QListWidget>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void PhaseTwoTests::textStylesToolBar() {
    MainWindow win(false);
    win.disableDraftAutoSave();
    win.createNewTab({}, "abc def");
    win.show();
    auto* bar = win.findChild<QToolBar*>("textStylesToolBar");
    auto* menu = win.findChild<QMenu*>("textStylesMenu");
    QVERIFY(bar && menu && win.toolBarBreak(bar));
    auto doc = win.currentScintillaView()->scintillaDocument();
    QList<QToolButton*> buttons;
    for (auto* action : bar->actions()) {
        if (action->isSeparator()) continue;
        auto* button = qobject_cast<QToolButton*>(bar->widgetForAction(action));
        QVERIFY(button && !button->icon().isNull());
        QVERIFY(!button->isEnabled());
        buttons.append(button);
    }
    QCOMPARE(buttons.size(),7);
    doc->setByteSelection(0,3);
    const TextMarks::Attribute attrs[] = {TextMarks::Bold,TextMarks::Italic,TextMarks::Underline,TextMarks::Strike};
    for (int i=0; i<4; ++i) {
        QVERIFY(menu->actions().contains(buttons[i]->defaultAction()));
        QTest::mouseClick(buttons[i],Qt::LeftButton);
        QVERIFY(doc->hasMark(attrs[i]));
        QVERIFY(buttons[i]->isChecked());
    }
    auto* fore = buttons[4];
    auto* back = buttons[5];
    for (auto* button : {fore,back}) {
        QCOMPARE(button->popupMode(),QToolButton::MenuButtonPopup);
        QVERIFY(button->menu() && menu->actions().contains(button->menu()->menuAction()));
        QTest::mouseClick(button,Qt::LeftButton);
    }
    QCOMPARE(doc->marks().first().style.fore,0x4444ed);
    QCOMPARE(doc->marks().first().style.back,0x47daff);
    // 点击右侧箭头应展开同一个颜色菜单，不能直接套用颜色。
    QSignalSpy popup(fore->menu(),&QMenu::aboutToShow);
    QTimer::singleShot(0,fore->menu(),&QMenu::close);
    QTest::mouseClick(fore,Qt::LeftButton,Qt::NoModifier,QPoint(fore->width()-5,fore->height()/2));
    QCOMPARE(popup.size(),1);
    fore->menu()->actions().at(4)->trigger();
    QCOMPARE(doc->marks().first().style.fore,0xfd8b38);
    doc->setByteSelection(4,7);
    QVERIFY(!buttons.first()->isChecked());
    QTest::mouseClick(fore,Qt::LeftButton);
    QCOMPARE(doc->marks().last().style.fore,0xfd8b38);
    fore->menu()->actions().last()->trigger();
    QCOMPARE(doc->marks().size(),1);
    doc->setByteSelection(0,3);
    win.setCurrentTabIndex(0);
    QVERIFY(!buttons.first()->isEnabled());
    win.setCurrentTabIndex(1);
    QVERIFY(buttons.first()->isChecked());
    QTest::mouseClick(buttons.last(),Qt::LeftButton);
    QVERIFY(doc->marks().isEmpty());
    QVERIFY(!buttons.first()->isChecked());
    doc->undo();
    QVERIFY(buttons.first()->isChecked());
    QCOMPARE(doc->allBytes(),QByteArray("abc def"));
    QVERIFY(!doc->isModified());
    auto settings = win.appSettings();
    settings.showToolbarLabels = true;
    win.setAppSettings(settings);
    QCOMPARE(bar->toolButtonStyle(),Qt::ToolButtonTextUnderIcon);
    QCOMPARE(fore->toolButtonStyle(),Qt::ToolButtonTextUnderIcon);
}

void PhaseTwoTests::localStyles() {
    QTemporaryDir dir;
    const auto previous=AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    const auto cleanup=qScopeGuard([&]{ AppPaths::setPortableBaseDir(previous); });
    const auto path=dir.filePath("中文.cpp");
    const auto copy=dir.filePath("副本.cpp");
    const QByteArray source="int value = 123; // 中文😀\r\n";
    const auto start=source.indexOf("中"),end=source.size()-2;
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(source),source.size());
    file.close();
    const auto meta=FileIO::queryDiskMeta(path);
    const auto key="file:"+FileIO::canonicalPathKey(path);
    {
        MainWindow win(false);
        win.disableDraftAutoSave();
        win.show();
        win.requestOpenFile(path,false);
        QTRY_VERIFY(!win.isOpeningFile());
        auto* v=win.currentScintillaView();
        auto d=v->scintillaDocument();
        QVERIFY(win.findChild<QMenu*>("textStylesMenu"));
        const auto version=d->contentVersion();
        v->setFocus();
        d->setByteSelection(start,end);
        QTest::keyClick(v,Qt::Key_B,Qt::ControlModifier);
        QTRY_VERIFY(d->hasMark(TextMarks::Bold));
        auto* bar = win.findChild<QToolBar*>("textStylesToolBar");
        QVERIFY(bar && bar->actions().first()->isChecked());
        QTest::keyClick(v,Qt::Key_Z,Qt::ControlModifier);
        QTRY_VERIFY(d->marks().isEmpty());
        QVERIFY(!bar->actions().first()->isChecked());
        QTest::keyClick(v,Qt::Key_Y,Qt::ControlModifier);
        QTRY_VERIFY(d->hasMark(TextMarks::Bold));
        d->applyMark(TextMarks::Italic);
        d->applyMark(TextMarks::Underline);
        d->applyMark(TextMarks::Strike);
        d->applyMark(TextMarks::Foreground,0x0000ff);
        d->applyMark(TextMarks::Background,0x00ffff);
        QCOMPARE(d->marks().size(),1);
        QCOMPARE(d->marks().first().style.flags,30);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,10,start),SC_INDICVALUEBIT|0xff);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,11,start),SC_INDICVALUEBIT|0xffff);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,12,start),1);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,13,start),7);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,13,end),0);
        auto& theme=ThemeManager::instance();
        const auto mode=theme.selectedThemeId();
        theme.setThemeById(theme.currentThemeId()=="dark"?"light":"dark");
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,13,start),7);
        theme.setThemeById(mode);
        QCOMPARE(d->contentVersion(),version);
        QVERIFY(!d->isModified());
        d->setByteSelection(start,start+3);
        d->applyMark(TextMarks::Clear);
        QCOMPARE(d->marks().first().start,start+3);
        d->undo();
        QCOMPARE(d->marks().first().start,start);
        d->redo();
        QCOMPARE(d->marks().first().start,start+3);
        d->undo();
        QCOMPARE(d->allBytes(),source);
        QVERIFY(!d->isModified());
        QFile sidecar(TextMarks::storagePath(key));
        QVERIFY(sidecar.open(QIODevice::ReadOnly));
        QVERIFY(!sidecar.readAll().contains("中文"));
    }
    QVERIFY(FileIO::queryDiskMeta(path)==meta);
    {
        ScintillaEditorView v;
        QCOMPARE(v.loadFromFile(path).error,OpenError::None);
        auto d=v.scintillaDocument();
        QCOMPARE(d->marks().size(),1);
        QCOMPARE(d->marks().first().style.flags,30);
        QCOMPARE(v.send(SCI_INDICATORVALUEAT,13,start),7);
        d->setLanguage(TextLanguage::PlainText);
        d->setLanguage(TextLanguage::Cpp);
        v.send(SCI_COLOURISE,0,-1);
        const auto syntax=v.send(SCI_GETSTYLEAT,0);
        QVERIFY(syntax!=0);
        d->setByteSelection(0,3);
        d->applyMark(TextMarks::Bold);
        v.send(SCI_COLOURISE,0,-1);
        QCOMPARE(v.send(SCI_GETSTYLEAT,0),syntax);
        QCOMPARE(v.send(SCI_INDICATORVALUEAT,13,0),1);
        d->undo();
        d->setByteSelection(0,0);
        d->insertUtf8AtCaret("abc");
        QCOMPARE(d->marks().first().start,start+3);
        QVERIFY(d->replaceRange(start+3,end+3,"",d->contentVersion()));
        QVERIFY(d->marks().isEmpty());
        d->undo();
        QCOMPARE(d->marks().size(),1);
        QCOMPARE(d->marks().first().start,start+3);
        QCOMPARE(d->marks().first().end,end+3);
        QCOMPARE(d->saveToFile(copy,false).error,SaveError::None);
    }
    {
        ScintillaEditorView v;
        QCOMPARE(v.loadFromFile(copy).error,OpenError::None);
        auto d=v.scintillaDocument();
        QCOMPARE(d->marks().size(),1);
        QCOMPARE(d->marks().first().start,start+3);
        QCOMPARE(d->allBytes(),"abc"+source);
        d->setByteSelection(0,d->byteLength());
        d->applyMark(TextMarks::Clear);
        QCOMPARE(v.loadFromFile(copy).error,OpenError::None);
        QVERIFY(d->marks().isEmpty());
        QCOMPARE(v.loadFromFile(path).error,OpenError::None);
        QCOMPARE(d->marks().size(),1);
        QCOMPARE(d->marks().first().start,start);
        QVERIFY(file.open(QIODevice::Append));
        file.write("changed");
        file.close();
        QCOMPARE(v.loadFromFile(path).error,OpenError::None);
        QVERIFY(d->marks().isEmpty());
    }
}

void PhaseTwoTests::styleEditing() {
    ScintillaEditorView v;
    auto d=v.scintillaDocument();
    d->setInitialContent("abc---xyz",true);
    d->setByteSelection(0,3);
    v.send(SCI_SETMULTIPLESELECTION,1);
    v.send(SCI_ADDSELECTION,9,6);
    d->applyMark(TextMarks::Bold);
    QCOMPARE(d->marks().size(),2);
    const auto original=d->marks();
    QVERIFY(d->replaceRange(3,6,{},d->contentVersion()));
    QCOMPARE(d->marks().size(),1);
    d->undo();
    QVERIFY(d->marks()==original);
    d->redo();
    QCOMPARE(d->marks().size(),1);
    d->undo();
    QVERIFY(d->beginReplacement(d->contentVersion()));
    QVERIFY(d->applyReplacementBlock(0,4,"changed"));
    d->finishReplacement(false,{});
    QCOMPARE(d->allBytes(),QByteArray("abc---xyz"));
    QVERIFY(d->marks()==original);
    d->setByteSelection(4,4);
    d->insertUtf8AtCaret("中");
    QCOMPARE(d->marks().last().start,9);
    d->undo();
    QVERIFY(d->marks()==original);
    d->undo();
    QVERIFY(d->marks().isEmpty());
    d->redo();
    QVERIFY(d->marks()==original);
    d->redo();
    QCOMPARE(d->marks().last().start,9);
}

void PhaseTwoTests::preserveBatchMarks() {
    QTemporaryDir dir;
    const auto previous=AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    const auto cleanup=qScopeGuard([&]{ AppPaths::setPortableBaseDir(previous); });
    const auto path=dir.filePath("marked.txt");
    QFile file(path);
    const auto text=QByteArray("xa").repeated(100);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(text),text.size());
    file.close();
    ScintillaEditorView v;
    auto d=v.scintillaDocument();
    QCOMPARE(d->loadFromFile(path).error,OpenError::None);
    d->setByteSelection(0,text.size());
    d->applyMark(TextMarks::Bold);
    const auto original=d->marks();
    const auto sidecar=TextMarks::storagePath("file:"+FileIO::canonicalPathKey(path));
    const auto hash=digest(sidecar);
    QVERIFY(!hash.isEmpty());
    for (const bool commit : {false,true}) {
        d->captureSaveMetadata();
        const auto savedVersion=d->contentVersion();
        QVERIFY(d->beginReplacement(d->contentVersion()));
        for (int i=0;i<100;++i) QVERIFY(d->applyReplacementBlock(2*i,2*i+1,"y"));
        if (!commit) {
            QVERIFY(d->acceptSavedSnapshot(path,d->diskMeta(),savedVersion));
            QCOMPARE(digest(sidecar),hash);
            int remaining=100;
            while (!d->rollbackReplacementSlice()) QVERIFY(--remaining>0);
        }
        d->finishReplacement(commit,{});
        if (commit) {
            const auto changed=d->marks();
            QVERIFY(changed!=original);
            d->undo();
            QVERIFY(d->marks()==original);
            d->redo();
            QVERIFY(d->marks()==changed);
            d->undo();
        }
        QCoreApplication::processEvents();
        QCOMPARE(d->allBytes(),text);
        QVERIFY(d->marks()==original);
        QVERIFY(!d->isModified());
        QCOMPARE(digest(sidecar),hash);
    }
    QCOMPARE(d->replaceAll("x","yy",{}).replacedCount,100);
    d->undo();
    QVERIFY(d->marks()==original);
    d->undo();
    QVERIFY(d->marks().isEmpty());
    d->redo();
    QVERIFY(d->marks()==original);
    ReplaceOrchestrator worker;
    MatchCountRequest request;
    request.docId=d->docId();
    request.docVersion=d->contentVersion();
    request.replacement="abc";
    MatchCountResult plan;
    plan.cancelled=true;
    QSignalSpy finished(&worker,&ReplaceOrchestrator::replacementFinished);
    worker.start(d.get(),d.get(),request,d->byteLength(),false,&plan);
    QCOMPARE(worker.phase(),ReplaceOrchestrator::Phase::Idle);
    QCOMPARE(finished.size(),1);
    QVERIFY(!finished.first().first().toBool());
    TextMarks::Spans many;
    for (int i=0;i<5000;++i) many.append({i,i+1,{i%2,-1,0}});
    TextMarks marks;
    marks.reset(many);
    marks.splice(0,many.size(),false,0,false,false);
    marks.splice(0,many.size(),true,0,true,false);
    QVERIFY(marks.spans()==many);
    marks.splice(0,1,false,0,false,false);
    marks.splice(0,1,true,0,true,false);
    QVERIFY(marks.spans()==many);
}

void PhaseTwoTests::splitImeAndMarkers() {
    MainWindow w(false);
    w.disableDraftAutoSave();
    w.resize(900,500);
    w.show();
    auto* left=w.currentScintillaView();
    left->setInitialContent("one two\n",true);
    auto d=left->scintillaDocument();
    auto* tools=w.editorTools();
    tools->setMarkers({"one","two"});
    tools->split(Qt::Horizontal,w.currentTabIndex());
    auto* right=tools->secondView();
    QVERIFY(right);
    QCOMPARE(right->send(SCI_INDICGETSTYLE,22),INDIC_ROUNDBOX);
    QCOMPARE(left->send(SCI_INDICGETFORE,23),right->send(SCI_INDICGETFORE,23));
    tools->activateSplit(true);
    d->setByteSelection(0,0);
    QSignalSpy updates(d.get(),&ScintillaDocument::stateChanged);
    QInputMethodEvent preedit("pinyin",{});
    QApplication::sendEvent(right,&preedit);
    QCOMPARE(updates.size(),1);
    QVERIFY(left->isImeComposing() && right->isImeComposing());
    QInputMethodEvent commit("yin",{});
    commit.setCommitString(QStringLiteral("拼音"));
    QApplication::sendEvent(right,&commit);
    QCOMPARE(updates.size(),2);
    QVERIFY(!left->isImeComposing() && !right->isImeComposing());
    QCOMPARE(d->allBytes(),QByteArray("拼音one two\n"));
    d->setReadOnlyMode(true);
    QApplication::sendEvent(right,&preedit);
    QVERIFY(!left->isImeComposing() && !right->isImeComposing());
}

void PhaseTwoTests::styleRendering() {
    // 仅为无界面像素对比加载真实字体，避免改变其它基准测试的字体环境。
    QVector<int> fonts;
    if (QGuiApplication::platformName()=="offscreen") {
        const auto dir=qEnvironmentVariable("WINDIR")+"/Fonts/";
        for (const auto* file:{"consola.ttf","consolab.ttf","consolai.ttf","consolaz.ttf"}) {
            const int id=QFontDatabase::addApplicationFont(dir+file);
            if (id>=0) fonts.append(id);
        }
    }
    const auto release=qScopeGuard([&] {
        for (auto id:std::as_const(fonts)) QFontDatabase::removeApplicationFont(id);
    });
    ScintillaEditorView v;
    AppSettings settings;
    settings.fontFamily="Consolas";
    v.applyEditorPreferences(settings);
    v.resize(700,220);
    v.show();
    auto d=v.scintillaDocument();
    d->setInitialContent("Hello World 123456 abcdefghi",true);
    v.send(SCI_SETCARETSTYLE,CARETSTYLE_INVISIBLE);
    auto pixels=[&] {
        d->setByteSelection(0,0);
        v.viewport()->repaint();
        return v.viewport()->grab().toImage();
    };
    const auto plain=pixels();
    for (const auto flag:{TextMarks::Bold,TextMarks::Italic,TextMarks::Underline,
                          TextMarks::Strike,TextMarks::Foreground,TextMarks::Background}) {
        d->setByteSelection(0,11);
        d->applyMark(flag,0x0000ff);
        QVERIFY2(pixels()!=plain,qPrintable(QString::number(flag)));
        d->undo();
        QVERIFY(pixels()==plain);
    }
    d->setByteSelection(0,5);
    d->applyMark(TextMarks::Bold);
    d->setByteSelection(2,9);
    d->applyMark(TextMarks::Italic);
    QCOMPARE(d->marks().size(),3);
    QCOMPARE(d->marks().at(1).style.flags,6);
    d->setDraftId("local-test");
    QTemporaryDir dir;
    const auto previous=AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    const auto cleanup=qScopeGuard([&]{ AppPaths::setPortableBaseDir(previous); });
    d->markDraftPersisted(d->contentVersion());
    DraftEntry entry;
    entry.draftId=d->draftId();
    ScintillaEditorView restored;
    restored.loadDraftContent(d->allBytes(),entry);
    QVERIFY(restored.scintillaDocument()->marks()==d->marks());
    restored.loadDraftContent("other",entry);
    QVERIFY(restored.scintillaDocument()->marks().isEmpty());
}

void PhaseTwoTests::plainTextActivatesStylesOnDemand() {
    QTemporaryDir dir;
    QFile plain(dir.filePath("plain.txt"));
    QVERIFY(plain.open(QIODevice::WriteOnly));
    const QByteArray data("public class Example {}\n");
    QCOMPARE(plain.write(data),data.size());
    plain.close();
    ScintillaEditorView view;
    QCOMPARE(view.loadFromFile(plain.fileName()).error, OpenError::None);
    QVERIFY(view.send(SCI_GETDOCUMENTOPTIONS)&SC_DOCUMENTOPTION_STYLES_NONE);
    auto d=view.scintillaDocument();
    d->setByteSelection(data.size(),data.size());
    d->insertUtf8AtCaret("// comment");
    const auto version=d->contentVersion();
    d->setLanguage(TextLanguage::Java);
    QVERIFY(!(view.send(SCI_GETDOCUMENTOPTIONS)&SC_DOCUMENTOPTION_STYLES_NONE));
    view.send(SCI_COLOURISE,0,-1);
    QVERIFY(view.send(SCI_GETSTYLEAT,1)!=0);
    QCOMPARE(d->contentVersion(),version);
    d->undo();
    QCOMPARE(d->allBytes(),data);
    d->redo();
    QCOMPARE(d->allBytes(),data+"// comment");
}

void PhaseTwoTests::styleReviewFixes() {
    QTemporaryDir dir;
    const auto previous=AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    const auto cleanup=qScopeGuard([&]{ AppPaths::setPortableBaseDir(previous); });

    // 1. 异步保存期间清空样式后，二次保存必须删除旧 sidecar 文件。
    {
        const auto path=dir.filePath("async_clear.txt");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write("hello world"),11);
        f.close();
        ScintillaEditorView v;
        QCOMPARE(v.loadFromFile(path).error,OpenError::None);
        auto d=v.scintillaDocument();
        d->setByteSelection(0,5);
        d->applyMark(TextMarks::Bold);
        const auto key="file:"+FileIO::canonicalPathKey(path);
        QVERIFY(QFile::exists(TextMarks::storagePath(key)));
        // 模拟后台保存快照捕获了带粗体的 v1，写盘期间正文编辑且清除了样式。
        const auto v1=d->contentVersion();
        const auto meta1=FileIO::queryDiskMeta(path);
        d->captureSaveMetadata();
        d->setByteSelection(0,5);
        d->applyMark(TextMarks::Clear);
        d->setByteSelection(11,11);
        d->insertUtf8AtCaret("!");
        QVERIFY(d->contentVersion()!=v1);
        d->acceptSavedSnapshot(path,meta1,v1);
        QVERIFY(QFile::exists(TextMarks::storagePath(key)));
        QCOMPARE(d->saveToFile(path,false).error,SaveError::None);
        QVERIFY(!QFile::exists(TextMarks::storagePath(key)));
        ScintillaEditorView reopened;
        QCOMPARE(reopened.loadFromFile(path).error,OpenError::None);
        QVERIFY(reopened.scintillaDocument()->marks().isEmpty());
    }

    // 2. 只读模式下允许标注且 UI 撤销/重做可用；撤销历史面板遇样式不会中断；分屏同步字形样式。
    {
        MainWindow w(false);
        w.disableDraftAutoSave();
        w.resize(1050,680);
        w.show();
        auto* v=w.currentScintillaView();
        auto d=v->scintillaDocument();
        v->setInitialContent("abcdef",true);
        d->setReadOnlyMode(true);
        auto* undoAct=w.commandRegistry()->action(CommandId::EditUndo);
        auto* redoAct=w.commandRegistry()->action(CommandId::EditRedo);
        QVERIFY(!undoAct->isEnabled());
        d->setByteSelection(0,3);
        d->applyMark(TextMarks::Bold);
        QVERIFY(d->canUndo());
        QVERIFY(undoAct->isEnabled());
        undoAct->trigger();
        QVERIFY(d->marks().isEmpty());
        QVERIFY(!undoAct->isEnabled());
        QVERIFY(redoAct->isEnabled());
        redoAct->trigger();
        QVERIFY(d->hasMark(TextMarks::Bold));
        d->setReadOnlyMode(false);

        // 分屏后切换字形样式，副视图应更新字形样式表。
        d->undo();
        w.editorTools()->split(Qt::Horizontal,w.currentTabIndex());
        auto* second=w.findChild<ScintillaEditBase*>("comparisonView");
        QVERIFY(second);
        d->setByteSelection(0,3);
        d->applyMark(TextMarks::Bold);
        QCOMPARE(second->send(SCI_INDICATORVALUEAT,13,0),1);
        QCOMPARE(second->send(SCI_STYLEGETBOLD,160),1);
        w.editorTools()->unsplit();

        // 撤销历史面板跨越样式步仍能回到目标状态。
        d->setByteSelection(6,6);
        d->insertUtf8AtCaret("1");
        d->setByteSelection(0,2);
        d->applyMark(TextMarks::Italic);
        d->setByteSelection(7,7);
        d->insertUtf8AtCaret("2");
        d->setByteSelection(0,2);
        d->applyMark(TextMarks::Underline);
        QTimer historyDialog;
        connect(&historyDialog, &QTimer::timeout, &w, [&] {
            auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dlg) return;
            historyDialog.stop();
            if (auto* history=dlg->findChild<QListWidget*>()) history->setCurrentRow(0);
            dlg->accept();
        });
        historyDialog.start(10);
        bool triggered=false;
        for (auto* a:w.findChildren<QAction*>()) {
            if (a->text()==QStringLiteral("撤销历史…")) { a->trigger(); triggered=true; break; }
        }
        QVERIFY(triggered);
        QCOMPARE(d->allBytes(),QByteArray("abcdef"));
    }

    // 3. 草稿删除时同步清理对应样式 sidecar 文件。
    {
        DraftStore store(dir.filePath("drafts"));
        const auto id=DraftStore::generateDraftId();
        QVERIFY(store.saveDraftContent(id,"draft body"));
        ScintillaEditorView v;
        auto d=v.scintillaDocument();
        d->setInitialContent("draft body",true);
        d->setDraftId(id);
        d->setByteSelection(0,5);
        d->applyMark(TextMarks::Bold);
        d->markDraftPersisted(d->contentVersion());
        const auto sidecar=TextMarks::storagePath("draft:"+id);
        QVERIFY(QFile::exists(sidecar));
        store.removeDraftFile(id);
        QVERIFY(!QFile::exists(sidecar));
    }

    // 4. 分页模式在页面内撤销回保存点后新加的标注，跨页撤销时不得丢失。
    {
        const auto big=dir.filePath("paged_marks.txt");
        QFile f(big);
        QVERIFY(f.open(QIODevice::WriteOnly));
        const auto chunk=QByteArray("0123456789\n").repeated(100000);
        for (int i=0;i<2;++i) QCOMPARE(f.write(chunk),chunk.size());
        f.close();
        ScintillaEditorView v;
        FileLimits pagedLimits;
        pagedLimits.forcePaged=true;
        QCOMPARE(v.loadFromFile(big,pagedLimits).error,OpenError::None);
        auto d=v.scintillaDocument();
        QVERIFY(d->isPaged());
        d->setByteSelection(0,4);
        d->applyMark(TextMarks::Bold);
        d->setByteSelection(0,0);
        d->insertUtf8AtCaret("tmp");
        d->undo();
        QVERIFY(!d->isModified());
        d->setByteSelection(0,4);
        d->applyMark(TextMarks::Italic);
        d->setByteSelection(0,0);
        d->insertUtf8AtCaret("X");
        d->navigate(ScintillaDocument::PageAction::Previous,d->totalBytes());
        QTRY_VERIFY(d->pageStart()>1000000);
        d->undo();
        QCOMPARE(d->marks().size(),1);
        QCOMPARE(d->marks().first().style.flags,TextMarks::Bold|TextMarks::Italic);
    }
}

} // namespace litetext
