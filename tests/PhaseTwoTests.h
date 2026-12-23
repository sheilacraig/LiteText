#pragma once
#include "app/DocumentManager.h"
#include "core/io/PagedFile.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include "core/platform/ProcessMetrics.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/MainWindow.h"
#include "ui/editor/EditorTools.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/widgets/FindReplaceBar.h"
#include "ui/ai/AiChatPane.h"
#include "ai/client/AiService.h"
#include "MockAiServer.h"
#include "core/storage/AppPaths.h"
#include "core/storage/DraftStore.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/theme/ThemeManager.h"
#include <QMenu>
#include <QToolBar>
#include <QToolButton>
#include <QScopeGuard>
#include <QFontDatabase>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScrollBar>
#include <QStyleOptionSlider>
#include <QWheelEvent>
#include <QLabel>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {
class PhaseTwoTests : public QObject {
    Q_OBJECT
    static QByteArray digest(const QString& path) {
        QFile f(path);
        QCryptographicHash h(QCryptographicHash::Sha256);
        if (!f.open(QIODevice::ReadOnly) || !h.addData(&f)) return {};
        return h.result();
    }
private slots:
    void textStylesToolBar() {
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

    void localStyles() {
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

    void styleEditing() {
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

    void styleRendering() {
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

    void pageBoundaries() {
        QTemporaryDir dir;
        const auto path = dir.filePath("mixed.txt");
        QByteArray source(PagedFile::windowSize-1, 'a');
        source += QStringLiteral("😀中\r\n另\r末\n").toUtf8();
        source += QByteArray(FileIO::kStreamChunkSize - source.size() - 3, 'z');
        source += "needle!";
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(source), source.size());
        f.close();
        const auto file = PagedFile::open(path);
        auto a = file.page(0);
        QCOMPARE(a.bytes.size(), PagedFile::windowSize-1);
        auto b = file.page(a.bytes.size());
        QVERIFY(b.bytes.isValidUtf8());
        QCOMPARE(a.bytes + b.bytes, source.left(a.bytes.size()+b.bytes.size()));
        std::atomic<bool> stop{false};
        QCOMPARE(file.find("needle", 0, true, stop), FileIO::kStreamChunkSize-3);
        QCOMPARE(file.find("needle", file.size, false, stop), FileIO::kStreamChunkSize-3);
        const auto hit=file.search("NEEDLE",0,true,false,false,stop);
        QCOMPARE(hit.start,FileIO::kStreamChunkSize-3);
        QCOMPARE(hit.end,hit.start+6);
        QCOMPARE(file.search("NEEDLE",hit.start+2,true,false,false,stop).start,hit.start);
        QCOMPARE(file.search("NEEDLE",0,false,false,false,stop).start,hit.start);
        QCOMPARE(file.search("NEEDLE",0,true,false,true,stop).count,1);
        const auto bounds=file.lineBounds(hit.start,stop);
        QCOMPARE(bounds.first,source.lastIndexOf('\n')+1);
        QCOMPARE(bounds.second,file.size);
        auto idx = file.index(stop);
        QCOMPARE(idx.lines, 4);
        for (qint64 line=1;line<=idx.lines;++line)
            QCOMPARE(file.lineOffsetAt(idx,file.positionOfLine(idx,line,stop),stop),line-1);
        QCOMPARE(file.positionOfLine(idx, 2, stop), source.indexOf('\n')+1);
        QCOMPARE(file.positionOfLine(idx, 4, stop), source.lastIndexOf('\n')+1);
        stop = true;
        QVERIFY(!file.index(stop).complete);
        stop=false;
        const auto large=(QByteArray(FileIO::kStreamChunkSize-1,'a')+"\r\nend");
        QFile mixed(dir.filePath("block.txt"));
        QVERIFY(mixed.open(QIODevice::WriteOnly));
        QCOMPARE(mixed.write(large),large.size());
        mixed.close();
        auto blockFile=PagedFile::open(mixed.fileName());
        auto blockIndex=blockFile.index(stop);
        QCOMPARE(blockIndex.lines,2);
        QCOMPARE(blockFile.positionOfLine(blockIndex,2,stop),FileIO::kStreamChunkSize+1);
        blockFile.replace(2,1,"中");
        QCOMPARE(blockFile.find("a中a",0,true,stop),1);
        QCOMPARE(blockFile.find("a中a",blockFile.size,false,stop),1);
        QVERIFY(mixed.open(QIODevice::Append));
        QCOMPARE(mixed.write("*"),1);
        mixed.close();
        QVERIFY(!blockFile.unchanged());
        QVERIFY(!blockFile.page(0).error.isEmpty());
    }

    void pagedLifecycle() {
        QTemporaryDir dir;
        const auto previous=AppPaths::portableBaseDir();
        AppPaths::setPortableBaseDir(dir.path());
        const auto cleanup=qScopeGuard([&]{ AppPaths::setPortableBaseDir(previous); });
        auto path = qEnvironmentVariable("LITETEXT_CJK_SAMPLE");
        if (path.isEmpty()) {
            path = dir.filePath("large.txt");
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const auto chunk = QByteArray("abcdefghi\n").repeated(100000);
            for (int i=0; i<101; ++i) QCOMPARE(f.write(chunk),chunk.size());
            f.close();
        }
        const auto before = digest(path);
        QVERIFY(!before.isEmpty());
        MainWindow win(false);
        win.disableDraftAutoSave();
        win.resize(1050, 720);
        win.show();
        QElapsedTimer clock;
        clock.start();
        win.requestOpenFile(path, false);
        QTRY_VERIFY_WITH_TIMEOUT(!win.isOpeningFile(), 10000);
        auto d = win.currentScintillaView()->scintillaDocument();
        QVERIFY(d->isPaged());
        QVERIFY(d->byteLength() <= PagedFile::windowSize);
        QCOMPARE(d->totalBytes(), QFileInfo(path).size());
        win.currentScintillaView()->viewport()->repaint();
        const auto first = clock.elapsed();
        QTRY_VERIFY_WITH_TIMEOUT(d->indexedLines() > 1, 15000);
        const auto lines = d->indexedLines();
        qInfo("first=%lldms index=%lldms lines=%lld WS=%lld",first,clock.elapsed(),lines,
              qint64(ProcessMetrics::captureCurrentProcess().workingSetBytes));
        QVERIFY(lines >= 10000000);
        auto* v=win.currentScintillaView();
        auto* bar=v->findChild<QScrollBar*>("fileScroll");
        auto* label=win.findChild<QLabel*>("documentPosition");
        QVERIFY(!win.findChild<QWidget*>("pagedControls"));
        const QLocale locale(QLocale::Chinese,QLocale::China);
        QVERIFY(bar && bar->isVisible() && !v->verticalScrollBar()->isVisible());
        QTRY_VERIFY(label && label->text().contains(locale.toString(qint64(lines))));
        QVERIFY(label->toolTip().contains(locale.toString(QFileInfo(path).size())));
        auto firstLine=[&] { return d->lineOffset()+v->send(SCI_GETFIRSTVISIBLELINE); };
        auto wheel=[&](int delta) {
            auto p=v->viewport()->rect().center();
            QWheelEvent event(p,v->viewport()->mapToGlobal(p),{},QPoint(0,delta),Qt::NoButton,
                Qt::NoModifier,Qt::NoScrollPhase,false);
            QApplication::sendEvent(v->viewport(),&event);
        };
        auto verifyText=[&] {
            const auto local=v->send(SCI_POSITIONFROMLINE,v->send(SCI_GETFIRSTVISIBLELINE));
            QFile original(path);
            QVERIFY(original.open(QIODevice::ReadOnly));
            const auto at=d->pageStart()+local;
            QVERIFY(original.seek(at));
            QCOMPARE(d->readRange(local,64),original.read(64));
            std::atomic<bool> stop{false};
            const auto file=PagedFile::open(path);
            QCOMPARE(file.lineOffsetAt(file.index(stop),at,stop),firstLine());
        };
        const auto rows=v->send(SCI_LINESONSCREEN);
        QCOMPARE(bar->maximum(),lines-rows);
        const auto edge=d->lineCount()-rows-1;
        bar->setValue(int(edge));
        QTRY_COMPARE(firstLine(),edge);
        wheel(-120);
        QTRY_VERIFY(d->pageStart()>0 && !d->pageMoving());
        QVERIFY(firstLine()>edge && firstLine()<=edge+20);
        QCOMPARE(firstLine(),bar->value());
        qInfo("wheel %lld -> %lld",qint64(edge+1),qint64(firstLine()+1));
        verifyText();
        for (int step=0;step<10;++step) wheel(-120);
        QTRY_COMPARE(firstLine(),bar->value());
        QVERIFY(firstLine()>edge+rows/2);
        verifyText();
        qInfo("wheel continued=%lld",qint64(firstLine()+1));
        for (int step=0;step<11;++step) wheel(120);
        QTRY_COMPARE(firstLine(),edge);
        bar->setValue(0);
        QTRY_VERIFY(!d->pageMoving() && firstLine()==0);
        QStyleOptionSlider option;
        option.initFrom(bar);
        option.orientation=Qt::Vertical;
        option.minimum=0;
        option.maximum=bar->maximum();
        option.pageStep=bar->pageStep();
        const auto handle=bar->style()->subControlRect(QStyle::CC_ScrollBar,&option,QStyle::SC_ScrollBarSlider,bar);
        const auto bottom=QPoint(handle.center().x(),bar->height()-1);
        QTest::mousePress(bar,Qt::LeftButton,Qt::NoModifier,handle.center());
        QVERIFY(bar->isSliderDown());
        QTest::mouseMove(bar,bar->rect().center(),20);
        QTRY_VERIFY(!d->pageMoving() && firstLine()>lines/3 && firstLine()<lines*2/3);
        verifyText();
        qInfo("drag middle=%lld",qint64(firstLine()+1));
        QTest::mouseMove(bar,bottom,20);
        QTest::mouseRelease(bar,Qt::LeftButton,Qt::NoModifier,bottom);
        QTRY_VERIFY(!d->pageMoving() && d->pageStart()+d->byteLength()==d->totalBytes());
        QTRY_COMPARE(bar->value(),bar->maximum());
        QTRY_COMPARE(firstLine(),lines-rows);
        verifyText();
        wheel(-120);
        QTest::qWait(80);
        QCOMPARE(firstLine(),lines-rows);
        qInfo("drag bottom=%lld last=%lld",qint64(firstLine()+1),qint64(lines));
        // 连续改变拖动方向，迟到的定位结果不能覆盖最后一次操作。
        bar->setValue(9100000);
        bar->setValue(800000);
        bar->setValue(5600000);
        QTRY_VERIFY(!d->pageMoving() && firstLine()==5600000);
        verifyText();
        if (!qEnvironmentVariable("LITETEXT_CJK_SAMPLE").isEmpty()) {
            bar->setValue(313675);
            QTRY_VERIFY(!d->pageMoving() && firstLine()==313675);
            verifyText();
            QTRY_VERIFY(v->findChild<QScrollBar*>("lineScroll"));
            auto* horizontal=v->findChild<QScrollBar*>("lineScroll");
            QTRY_VERIFY(horizontal->isVisible());
            std::atomic<bool> stop{false};
            const auto start=d->pageStart()+v->send(SCI_POSITIONFROMLINE,v->send(SCI_GETFIRSTVISIBLELINE));
            const auto bounds=PagedFile::open(path).lineBounds(start,stop);
            QCOMPARE(horizontal->maximum(),bounds.second-bounds.first);
            QStyleOptionSlider lineOption;
            lineOption.initFrom(horizontal);
            lineOption.orientation=Qt::Horizontal;
            lineOption.minimum=0;
            lineOption.maximum=horizontal->maximum();
            lineOption.pageStep=horizontal->pageStep();
            const auto thumb=horizontal->style()->subControlRect(QStyle::CC_ScrollBar,&lineOption,
                                                               QStyle::SC_ScrollBarSlider,horizontal);
            QTest::mousePress(horizontal,Qt::LeftButton,Qt::NoModifier,thumb.center());
            QVERIFY(horizontal->isSliderDown());
            QTest::mouseMove(horizontal,horizontal->rect().center(),20);
            QTRY_VERIFY(!d->pageMoving() && d->pageStart()>bounds.first && v->send(SCI_GETXOFFSET)>0);
            QCOMPARE(firstLine(),313675);
            verifyText();
            const auto farRight=QPoint(horizontal->width()-1,thumb.center().y());
            QTest::mouseMove(horizontal,farRight,20);
            QTest::mouseRelease(horizontal,Qt::LeftButton,Qt::NoModifier,farRight);
            QTRY_VERIFY(!d->pageMoving() && d->pageStart()+d->byteLength()>=bounds.second);
            const auto right=v->send(SCI_POINTXFROMPOSITION,0,bounds.second-d->pageStart());
            QVERIFY(right>=0 && right<=v->viewport()->width());
            QCOMPARE(firstLine(),313675);
            verifyText();
            horizontal->setValue(0);
            QTRY_VERIFY(!d->pageMoving() && d->pageStart()==bounds.first && v->send(SCI_GETXOFFSET)==0);
            QCOMPARE(firstLine(),313675);
            verifyText();
            qInfo("horizontal span=%lld",bounds.second-bounds.first);
            wheel(-120);
            QTRY_VERIFY(!d->pageMoving() && firstLine()>313675);
            verifyText();
        }
        QTest::keyClick(v,Qt::Key_Home,Qt::ControlModifier);
        QTRY_VERIFY(!d->pageMoving() && d->pageStart()==0 && bar->value()==0);
        QTest::keyClick(v,Qt::Key_End,Qt::ControlModifier);
        QTRY_VERIFY(!d->pageMoving() && d->pageStart()+d->selection().caretByte==d->totalBytes());
        QCOMPARE(d->lineOffset()+d->selection().line+1,lines);
        QTest::keyClick(v,Qt::Key_Home,Qt::ControlModifier);
        QTRY_VERIFY(!d->pageMoving() && d->pageStart()==0 && d->selection().caretByte==0);
        d->setByteSelection(0,v->send(SCI_POSITIONAFTER,0));
        d->applyMark(TextMarks::Bold);
        QVERIFY(!d->isModified());
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,13,0),1);
        d->navigate(ScintillaDocument::PageAction::Line, 9999999);
        QTRY_VERIFY(d->pageStart() > 0);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,13,0),0);
        d->navigate(ScintillaDocument::PageAction::Jump, 0);
        QTRY_COMPARE(d->pageStart(),0);
        QCOMPARE(v->send(SCI_INDICATORVALUEAT,13,0),1);
        d->insertUtf8AtCaret("prefix");
        QCOMPARE(d->marks().first().start,6);
        d->navigate(ScintillaDocument::PageAction::Previous, d->totalBytes());
        QTRY_VERIFY(d->pageStart() > 1000000);
        QVERIFY(d->isModified());
        d->undo();
        QVERIFY(!d->isModified());
        QCOMPARE(d->marks().first().start,0);
        d->redo();
        QVERIFY(d->isModified());
        QCOMPARE(d->marks().first().start,6);
        d->navigate(ScintillaDocument::PageAction::Previous,d->totalBytes());
        QTRY_VERIFY(d->pageStart() > 1000000);
        d->setByteSelection(d->byteLength(),d->byteLength());
        d->insertUtf8AtCaret("suffix");
        auto* find=win.findReplaceBar();
        QTest::keyClick(v,Qt::Key_F,Qt::ControlModifier);
        QTRY_VERIFY(find->isVisible());
        find->setQueryText("PREFIX");
        find->setMatchCase(false);
        find->findNextAction();
        QTRY_VERIFY_WITH_TIMEOUT(!d->pageMoving() && d->pageStart()+d->selection().startByte==0
                                 && d->selection().endByte==6,10000);
        QCOMPARE(d->readRange(0,6),QByteArray("prefix"));
        QTRY_VERIFY(v->send(SCI_INDICATORVALUEAT,ScintillaEditorView::kCurrentSearchMatchIndicator,0));
        find->setSelectionOnly(true);
        find->setQueryText("suffix");
        find->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(find->cachedMatchCount(),0,10000);
        find->setSelectionOnly(false);
        find->setMatchCase(true);
        find->setQueryText("suffix");
        find->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(find->cachedMatchCount(),1,10000);
        find->findPreviousAction();
        QTRY_VERIFY_WITH_TIMEOUT(!d->pageMoving() && d->pageStart()+d->selection().endByte==d->totalBytes()
                                 && d->selection().selectedBytes()==6,10000);
        QTRY_VERIFY(v->send(SCI_INDICATORVALUEAT,ScintillaEditorView::kCurrentSearchMatchIndicator,d->selection().startByte));
        QTest::keyClick(find,Qt::Key_Escape);
        QVERIFY(find->isHidden());
        auto diff = dir.filePath("test.ltdiff");
        QVERIFY(d->saveDiff(diff));
        auto restored = PagedFile::open(path);
        QVERIFY(restored.readDiff(diff));
        QCOMPARE(restored.read(0,6),QByteArray("prefix"));
        QCOMPARE(restored.read(restored.size-6,6),QByteArray("suffix"));
        QFile bad(diff);
        QVERIFY(bad.open(QIODevice::ReadWrite));
        QVERIFY(bad.resize(bad.size()-1));
        bad.close();
        QVERIFY(!restored.readDiff(diff));
        const auto copy = dir.filePath("copy.txt");
        QSignalSpy done(win.documentManager(), &DocumentManager::saveFinished);
        QVERIFY(win.saveDocumentAs(win.currentView(),copy,false));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);
        QVERIFY(done.first()[1].toBool());
        QVERIFY(!d->isModified());
        QFile saved(copy);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.read(6),QByteArray("prefix"));
        QCryptographicHash body(QCryptographicHash::Sha256);
        qint64 left = QFileInfo(path).size();
        while (left) {
            auto part = saved.read(std::min<qint64>(1048576,left));
            QVERIFY(!part.isEmpty());
            left -= part.size();
            body.addData(part);
        }
        QCOMPARE(body.result(),before);
        QCOMPARE(saved.readAll(),QByteArray("suffix"));
        QCOMPARE(digest(path),before);
        ScintillaEditorView restoredView;
        QCOMPARE(restoredView.loadFromFile(copy).error,OpenError::None);
        QCOMPARE(restoredView.send(SCI_INDICATORVALUEAT,13,6),1);
    }

    void transformations() {
        std::atomic<bool> stop{false};
        using A=TextAction;
        auto fn=[&](const QByteArray& b,A a) { return transformText(b,a,{},stop).bytes; };
        const auto sample=QStringLiteral("中文 <\"&'>😀𠀀\\u1234\r\n").toUtf8();
        for (auto [a,b]:{std::pair{A::Url,A::Unurl},std::pair{A::Escape,A::Unescape},
                 std::pair{A::Entities,A::Unentities},std::pair{A::Base64,A::Unbase64}})
            QCOMPARE(fn(fn(sample,a),b),sample);
        QCOMPARE(fn("a\r\nb\rc\n",A::Lf),QByteArray("a\nb\nc\n"));
        QCOMPARE(fn("b\na\nb\n",A::Dedupe),QByteArray("b\na\n"));
        QCOMPARE(fn("b\na\nb",A::Unique),QByteArray("a"));
        QCOMPARE(transformText("b\na\nb",A::Exclude,"b",stop).bytes,QByteArray("a"));
        QCOMPARE(fn(QStringLiteral("中\n　\n文").toUtf8(),A::Empty),QStringLiteral("中\n文").toUtf8());
        QCOMPARE(fn("b\na\nb",A::Duplicate),QByteArray("b\nb"));
        QCOMPARE(fn("b\na\nb",A::Asc),QByteArray("a\nb\nb"));
        QCOMPARE(fn("  x \n\t y",A::Trim),QByteArray("x\ny"));
        QCOMPARE(fn(fn("abc 123!",A::Wide),A::Narrow),QByteArray("abc 123!"));
        QCOMPARE(fn("e\xcc\x81",A::NFC),QByteArray("\xc3\xa9"));
        QVERIFY(!transformText(sample,A::Statistics,{},stop).report.isEmpty());
        QVERIFY(!transformText("!",A::Unbase64,{},stop).error.isEmpty());
        const QString dir="C:/Program Files/EmEditor";
        if (QFileInfo::exists(dir+"/libhunspell.dll")) {
            auto result=transformText("hello zzxxyyqq",A::Spell,dir,stop);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QVERIFY(result.report.contains("zzxxyyqq") && !result.report.contains("hello"));
        }
        stop=true;
        QVERIFY(fn(sample,A::Upper).isEmpty());
    }

    void editingCommands() {
        MainWindow w(false);
        w.disableDraftAutoSave();
        w.resize(1050,680);
        w.show();
        auto* v=w.currentScintillaView();
        auto d=v->scintillaDocument();
        auto* tools=w.editorTools();
        const QByteArray initial="one\ntwo\none\n";
        v->setInitialContent(initial,true);
        QCOMPARE(v->send(SCI_GETMULTIPLESELECTION),1);
        v->setByteSelection(0,3);
        tools->run(TextAction::Upper);
        QTRY_VERIFY(!tools->busy());
        QCOMPARE(d->allBytes(),QByteArray("ONE\ntwo\none\n"));
        d->undo();
        QCOMPARE(d->allBytes(),initial);
        v->setByteSelection(0,0);
        tools->run(TextAction::CrLf);
        QTRY_VERIFY(!tools->busy());
        QCOMPARE(d->allBytes(),QByteArray("one\r\ntwo\r\none\r\n"));
        QCOMPARE(d->encoding().eol,EolStyle::CRLF);
        d->undo();
        QCOMPARE(d->allBytes(),initial);
        tools->setMarkers({"one","two"});
        QVERIFY(v->send(SCI_INDICATORVALUEAT,22,0));
        QVERIFY(v->send(SCI_INDICATORVALUEAT,23,4));
        tools->setMarkers({});
        QVERIFY(!v->send(SCI_INDICATORVALUEAT,22,0));
        auto trigger=[&](const QString& name) {
            for (auto* a:w.findChildren<QAction*>()) if (a->text()==name) { a->trigger(); return true; }
            return false;
        };
        v->setByteSelection(4,7);
        QTimer::singleShot(20,&w,[&] {
            auto* dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dlg) return;
            auto* narrowed=dlg->findChild<ScintillaEditorView*>();
            if (narrowed && narrowed->document()->allBytes()=="two") {
                narrowed->setByteSelection(3,3);
                narrowed->scintillaDocument()->insertUtf8AtCaret("!");
            }
            dlg->accept();
        });
        QVERIFY(trigger("窄化编辑选区…"));
        QCOMPARE(d->allBytes(),QByteArray("one\ntwo!\none\n"));
        QTimer::singleShot(20,&w,[&] {
            auto* dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dlg) return;
            if (auto* history=dlg->findChild<QListWidget*>()) history->setCurrentRow(0);
            dlg->accept();
        });
        QVERIFY(trigger("撤销历史…"));
        QCOMPARE(d->allBytes(),initial);
        v->setByteSelection(4,4);
        QVERIFY(trigger("切换书签"));
        QVERIFY(trigger("删除书签行"));
        QCOMPARE(d->allBytes(),QByteArray("one\none\n"));
        d->undo();
        QCOMPARE(d->allBytes(),initial);
        v->setInitialContent(initial.repeated(300),true);
        tools->split(Qt::Horizontal,w.currentTabIndex());
        auto* second=w.findChild<ScintillaEditBase*>("comparisonView");
        QVERIFY(second);
        QCOMPARE(second->send(SCI_GETDOCPOINTER),v->send(SCI_GETDOCPOINTER));
        QTRY_VERIFY(second->verticalScrollBar()->maximum()>20);
        v->verticalScrollBar()->setValue(20);
        QTRY_COMPARE(second->verticalScrollBar()->value(),20);
        w.createNewTab();
        QVERIFY(!w.findChild<ScintillaEditBase*>("comparisonView"));
        tools->split(Qt::Vertical,0);
        QCOMPARE(w.findChild<ScintillaEditBase*>("comparisonView")->send(SCI_GETDOCPOINTER),v->send(SCI_GETDOCPOINTER));
        tools->unsplit();
    }

    void inlineConfidence() {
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

    void completionAndHistory() {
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
        QTimer::singleShot(30,&chat,[&] {
            auto* dlg=chat.findChild<QDialog*>();
            if (!dlg) return;
            dlg->findChild<QLineEdit*>("chatModel")->setText("special");
            dlg->findChild<QDoubleSpinBox*>("chatTemperature")->setValue(0.5);
            dlg->accept();
        });
        manage->click();
        chat.sendChatMessage("hello",false);
        QTRY_COMPARE(chat.chatHistory().size(),2);
        const auto payload=QJsonDocument::fromJson(server.capturedRequests().last().body).object();
        QCOMPARE(payload.value("model").toString(),QString("special"));
        QCOMPARE(payload.value("temperature").toDouble(),0.5);
        QVERIFY(QMetaObject::invokeMethod(&chat,"onNewChatClicked"));
        QVERIFY(chat.chatHistory().isEmpty());
        QTimer::singleShot(30,&chat,[&] {
            auto* dlg=chat.findChild<QDialog*>();
            if (!dlg) return;
            dlg->findChild<QListWidget*>()->setCurrentRow(1);
            dlg->accept();
        });
        manage->click();
        QCOMPARE(chat.chatHistory().size(),2);
        s.endpointUrl="http://127.0.0.1:1";
        chat.setSettings(s);
        QVERIFY(chat.chatHistory().isEmpty());
    }

    void applyChunksAndRollback() {
        MainWindow w(false);
        w.disableDraftAutoSave();
        auto* v=w.currentScintillaView();
        auto d=v->scintillaDocument();
        auto* tools=w.editorTools();
        const auto input=QStringLiteral("中😀文 abc\n").toUtf8().repeated(120000);
        v->setInitialContent(input,true);
        tools->run(TextAction::CrLf);
        QTRY_VERIFY(!tools->busy());
        QCOMPARE(d->allBytes(),QByteArray(input).replace("\n","\r\n"));
        d->undo();
        QCOMPARE(d->allBytes(),input);
        d->redo();
        QCOMPARE(d->allBytes(),QByteArray(input).replace("\n","\r\n"));
        d->undo();
        QCOMPARE(d->allBytes(),input);
        tools->run(TextAction::Filter,"__missing__");
        QTRY_VERIFY(!tools->busy());
        QCOMPARE(d->byteLength(),0);
        d->undo();
        QCOMPARE(d->allBytes(),input);
        tools->run(TextAction::Lower);
        d->insertUtf8AtCaret("new");
        QTRY_VERIFY(!tools->busy());
        QVERIFY(d->allBytes().contains("new"));
        const auto original=d->allBytes();
        bool rolledBack=false;
        QTimer trigger;
        connect(&trigger,&QTimer::timeout,&w,[&] {
            if (d->isApplyingReplacement()) {
                tools->cancelTextJob();
                rolledBack=true;
                trigger.stop();
            }
        });
        v->setInitialContent(original.repeated(6),true);
        trigger.start(0);
        tools->run(TextAction::Upper);
        QTRY_VERIFY(!tools->busy());
        trigger.stop();
        QVERIFY(rolledBack);
        QVERIFY(d->allBytes()==original.repeated(6));
        QVERIFY(!d->isModified());
        tools->run(TextAction::Upper);
        tools->cancelTextJob();
        QTRY_VERIFY(!tools->busy());
        QVERIFY(d->allBytes().contains("new"));
    }

    void largeDisk() {
        const auto gb=qEnvironmentVariableIntValue("LITETEXT_LARGE_GB");
        if (gb<=0 || gb>50) QSKIP("请设置 LITETEXT_LARGE_GB（1 至 50）单独运行磁盘测试");
        QTemporaryDir dir;
        const auto path=dir.filePath("large.log");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        const auto chunk=(QStringLiteral("中").toUtf8().repeated(31)+"012345\n").repeated(100000);
        QCOMPARE(chunk.size(),10000000);
        for (int i=0;i<100*gb;++i) QCOMPARE(f.write(chunk),chunk.size());
        QCOMPARE(f.write("tail-marker"),11);
        f.close();
        const qint64 end=qint64(gb)*1000000000;
        MainWindow w(false);
        w.disableDraftAutoSave();
        w.resize(1050,680);
        w.show();
        QElapsedTimer watch;
        qint64 loaded = -1, attached = -1;
        QObject probe;
        auto* queue = w.findChild<FileOpenQueue*>();
        QVERIFY(queue);
        connect(queue, &FileOpenQueue::progress, &probe, [&](const QString& label) {
            if (label.endsWith("100%")) loaded = watch.elapsed();
        });
        connect(w.documentManager(), &DocumentManager::documentOpened, &probe, [&] { attached = watch.elapsed(); });
        watch.start();
        w.requestOpenFile(path,false);
        QTRY_VERIFY_WITH_TIMEOUT(!w.isOpeningFile(),10000);
        auto* v=w.currentScintillaView();
        auto d=v->scintillaDocument();
        QVERIFY(d->isPaged());
        v->viewport()->repaint();
        qInfo("disk=%dGB first=%lldms loaderReady=%lldms attached=%lldms",gb,watch.elapsed(),loaded,attached);
        QTRY_COMPARE_WITH_TIMEOUT(d->indexedLines(),gb*10000000LL+1,150000);
        qInfo("index=%lldms",watch.restart());
        d->navigate(ScintillaDocument::PageAction::Line,gb*10000000LL+1);
        QTRY_COMPARE(d->pageStart(),end);
        QCOMPARE(d->allBytes(),QByteArray("tail-marker"));
        qInfo("jump=%lldms",watch.restart());
        d->navigate(ScintillaDocument::PageAction::NextMatch,0,"tail-marker");
        QTRY_VERIFY_WITH_TIMEOUT(!d->pageMoving() && d->pageStart()+d->selection().endByte==end+11,150000);
        qInfo("scan=%lldms",watch.restart());
        d->setByteSelection(0,0);
        d->insertUtf8AtCaret("edit");
        QVERIFY(d->saveDiff(dir.filePath("change.ltdiff")));
        qInfo("diff=%lldms peakWS=%lld",watch.elapsed(),qint64(ProcessMetrics::captureCurrentProcess().peakWorkingSetBytes));
        if (gb>10) return;
        const auto copy=dir.filePath("merged.log");
        watch.restart();
        QSignalSpy done(w.documentManager(),&DocumentManager::saveFinished);
        QVERIFY(w.saveDocumentAs(w.currentView(),copy,false));
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,150000);
        QVERIFY(done.first()[1].toBool());
        qInfo("merge=%lldms",watch.elapsed());
        QFile merged(copy);
        QVERIFY(merged.open(QIODevice::ReadOnly));
        for (int i=0;i<100*gb;++i) QVERIFY(merged.read(chunk.size())==chunk);
        QCOMPARE(merged.readAll(),QByteArray("edittail-marker"));
    }

    void cleaningSpeed() {
        if (!qEnvironmentVariableIsSet("LITETEXT_PHASE_BENCH")) QSKIP("请设置 LITETEXT_PHASE_BENCH=1 测试 100 MB 清洗");
        QByteArray sample;
        sample.reserve(100000000);
        const QByteArray suffix=QStringLiteral("中").toUtf8().repeated(31)+"\n";
        for (int i=999999;i>=0;--i)
            sample+=QByteArray::number(i%500000).rightJustified(6,'0')+suffix;
        QCOMPARE(sample.size(),100000000);
        std::atomic<bool> stop{false};
        for (auto action:{TextAction::Asc,TextAction::Dedupe,TextAction::Filter}) {
            QElapsedTimer clock;
            clock.start();
            const auto r=transformText(sample,action,"99999",stop);
            qInfo("clean action=%d elapsed=%lldms bytes=%lld",int(action),clock.elapsed(),qint64(r.bytes.size()));
            QVERIFY(r.error.isEmpty());
            if (action==TextAction::Dedupe) QCOMPARE(r.bytes,sample.first(50000000));
            if (action==TextAction::Filter) {
                QByteArray expected;
                for (int n=0;n<2;++n)
                    for (int i=4;i>=0;--i) expected+=QByteArray::number(i)+"99999"+suffix;
                QCOMPARE(r.bytes,expected);
            }
            if (action==TextAction::Asc) {
                QCOMPARE(r.bytes.size(),sample.size());
                for (int i=0;i<500000;++i) {
                    auto view=QByteArrayView(sample).sliced((499999-i)*100,100);
                    if (QByteArrayView(r.bytes).sliced(i*200,100)!=view || QByteArrayView(r.bytes).sliced(i*200+100,100)!=view)
                        QFAIL("排序结果不一致");
                }
            }
        }
    }

    void cleaningInterface() {
        if (!qEnvironmentVariableIsSet("LITETEXT_PHASE_BENCH")) QSKIP("请设置 LITETEXT_PHASE_BENCH=1 测试 100 MB 清洗");
        MainWindow w(false);
        w.disableDraftAutoSave();
        w.resize(1060,700);
        w.show();
        auto* v=w.currentScintillaView();
        const auto line=QStringLiteral("汉").toUtf8().repeated(31)+"12345\n";
        const auto input=("b"+line+"a"+line).repeated(500000);
        QCOMPARE(input.size(),100000000);
        v->setInitialContent(input,true);
        QApplication::processEvents();
        auto* tools=w.editorTools();
        QElapsedTimer watch;
        QTimer heartbeat;
        watch.start();
        qint64 last=0,gap=0;
        connect(&heartbeat,&QTimer::timeout,&w,[&] {
            auto now=watch.elapsed();
            if (now-last>16) qInfo("gap=%lldms at=%lldms applying=%d gapPosition=%lld",now-last,now,
                int(v->document()->isApplyingReplacement()),qint64(v->send(SCI_GETGAPPOSITION)));
            gap=std::max(gap,now-last);
            last=now;
        });
        heartbeat.start(1);
        tools->run(TextAction::Asc);
        QEventLoop loop;
        connect(&heartbeat,&QTimer::timeout,&loop,[&] { if (!tools->busy() || watch.elapsed()>30000) loop.quit(); });
        loop.exec();
        heartbeat.stop();
        QVERIFY(!tools->busy());
        qInfo("sortUI=%lldms maxGap=%lldms",watch.elapsed(),gap);
        auto d=v->scintillaDocument();
        for (int i=0;i<100;++i)
            QVERIFY(d->readRange(i*1000000,1000000)==((i<50?"a":"b")+line).repeated(10000));
        watch.restart();
        d->undo();
        qInfo("undoUI=%lldms",watch.elapsed());
        QVERIFY(d->allBytes()==input);
        d->redo();
        for (int i=0;i<100;++i)
            QVERIFY(d->readRange(i*1000000,1000000)==((i<50?"a":"b")+line).repeated(10000));
        d->undo();
        d->insertUtf8AtCaret("new");
        QVERIFY(!d->canRedo());
        d->undo();
        QVERIFY(d->allBytes()==input);
    }

    void plainTextActivatesStylesOnDemand() {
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

    void legacyEncoding() {
        QTemporaryDir dir;
        const auto text = QStringLiteral("中国文字典𠀀\r\n测试");
        for (const auto* codec : {"UTF-16LE","UTF-16BE","GB18030"}) {
            const auto path = dir.filePath(QString::fromLatin1(codec));
            bool ok = false;
            auto bytes = TextCodec::encode(text,codec,&ok);
            QVERIFY2(ok,codec);
            const bool bom = QByteArray(codec).startsWith("UTF");
            if (bom) bytes.prepend(QByteArray::fromHex(QByteArray(codec).endsWith("LE") ? "fffe" : "feff"));
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(bytes),bytes.size());
            f.close();
            ScintillaEditorView v;
            const auto pre = v.loadFromFile(path);
            QVERIFY2(pre.error==OpenError::None,qPrintable(pre.errorMessage));
            QCOMPARE(v.document()->allBytes(),text.toUtf8());
            QCOMPARE(v.document()->encoding().name,QString::fromLatin1(codec));
            const auto copy = path+".copy";
            QCOMPARE(v.saveToFile(copy,false).error,SaveError::None);
            QCOMPARE(digest(path),digest(copy));
            auto next = v.document()->encoding();
            next.name = "UTF-8";
            QVERIFY(v.scintillaDocument()->changeFormat(next));
            QVERIFY(v.document()->isModified());
            v.document()->undo();
            QCOMPARE(v.document()->encoding().name,QString::fromLatin1(codec));
            v.document()->redo();
            QCOMPARE(v.document()->encoding().name,QString("UTF-8"));
        }
    }

    void styleReviewFixes() {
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
            QTimer::singleShot(20,&w,[&] {
                auto* dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dlg) return;
                if (auto* history=dlg->findChild<QListWidget*>()) history->setCurrentRow(0);
                dlg->accept();
            });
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
};
} // namespace litetext
