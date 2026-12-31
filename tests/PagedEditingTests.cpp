#include "PhaseTwoTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/storage/AppPaths.h"
#include "core/platform/ProcessMetrics.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/widgets/FindReplaceBar.h"
#include <QElapsedTimer>
#include <QLabel>
#include <QScrollBar>
#include <QStyleOptionSlider>
#include <QScopeGuard>
#include <QWheelEvent>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void PhaseTwoTests::pageBoundaries() {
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

void PhaseTwoTests::pagedNoOpAndSharedScroll() {
    QTemporaryDir dir;
    const auto previous=AppPaths::portableBaseDir();
    AppPaths::setPortableBaseDir(dir.path());
    const auto cleanup=qScopeGuard([&]{ AppPaths::setPortableBaseDir(previous); });
    QFile file(dir.filePath("split.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto source=QByteArray("line\n").repeated(120000);
    QCOMPARE(file.write(source),source.size());
    file.close();
    FileLimits limits;
    limits.forcePaged=true;
    ScintillaEditorView left;
    auto d=left.scintillaDocument();
    bool ready=false;
    connect(d.get(),&ScintillaDocument::backingDocumentReset,&left,[&] {
        ready=d->isPaged() && d->filePath()==file.fileName() && d->totalBytes()==source.size();
    });
    QCOMPARE(left.loadFromFile(file.fileName(),limits).error,OpenError::None);
    QVERIFY(ready);
    d->setByteSelection(0,4);
    d->applyMark(TextMarks::Bold);
    const auto original=d->marks();
    const auto diff=dir.filePath("empty.ltdiff");
    QVERIFY(d->saveDiff(diff));
    QVERIFY(d->loadDiff(diff));
    QVERIFY(d->marks()==original);
    d->setByteSelection(0,0);
    d->insertUtf8AtCaret("x");
    QVERIFY(d->replaceRange(0,1,"",d->contentVersion()));
    ScintillaEditorView right(d);
    left.show();
    right.show();
    QTRY_COMPARE(d->indexedLines(),120001);
    auto* bar=right.findChild<QScrollBar*>("fileScroll");
    QVERIFY(bar);
    QTRY_VERIFY(bar->maximum()>=70000);
    bar->setValue(70000);
    QTRY_VERIFY(!d->pageMoving() && d->pageStart()>0);
    QCOMPARE(right.send(SCI_GETFIRSTVISIBLELINE)+d->lineOffset(),70000);
    QCOMPARE(left.send(SCI_GETFIRSTVISIBLELINE),right.send(SCI_GETFIRSTVISIBLELINE));
    QCOMPARE(left.send(SCI_GETENDATLASTLINE),right.send(SCI_GETENDATLASTLINE));
    QVERIFY(!d->isModified());
    QVERIFY(d->marks()==original);
    QVERIFY(!d->canUndo());
}

void PhaseTwoTests::horizontalScrollToWholeLine() {
    QTemporaryDir dir;
    QFile file(dir.filePath("horizontal.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto source=QByteArray(200000,'x')+'\n'+QByteArray(100000,'y')+'\n';
    QCOMPARE(file.write(source),source.size());
    file.close();
    FileLimits limits;
    limits.forcePaged=true;
    ScintillaEditorView view;
    view.resize(900,500);
    view.show();
    QCOMPARE(view.loadFromFile(file.fileName(),limits).error,OpenError::None);
    auto d=view.scintillaDocument();
    QTRY_VERIFY(view.findChild<QScrollBar*>("lineScroll"));
    auto* bar=view.findChild<QScrollBar*>("lineScroll");
    QTRY_VERIFY(bar->maximum()>90000);
    bar->setValue(80000);
    QTRY_VERIFY(!d->pageMoving() && d->pageStart()==200001 && bar->isHidden());
    QVERIFY(view.send(SCI_GETXOFFSET)>0);
    QVERIFY(view.send(SCI_GETSCROLLWIDTH)>view.width());
}

void PhaseTwoTests::pagedLifecycle() {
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
        QCOMPARE(horizontal->maximum()+horizontal->pageStep(),bounds.second-bounds.first);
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
        const auto beforeLeft=v->send(SCI_GETXOFFSET);
        horizontal->triggerAction(QAbstractSlider::SliderSingleStepSub);
        QTRY_VERIFY(!d->pageMoving() && v->send(SCI_GETXOFFSET)<beforeLeft);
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

void PhaseTwoTests::largeDisk() {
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

} // namespace litetext
