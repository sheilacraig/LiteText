#include "PhaseTwoTests.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/editor/EditorTools.h"
#include "ui/commands/CommandRegistry.h"
#include "core/io/TextCodec.h"
#include "core/text/TextActions.h"
#include <QAction>
#include <QDialog>
#include <QListWidget>
#include <QMenu>
#include <QScrollBar>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void PhaseTwoTests::transformations() {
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
    QCOMPARE(fn("c\r\nb\ra\n", A::Asc), QByteArray("a\r\nb\rc\n"));
    const QByteArray emptyLines(1'000'000, '\n');
    QCOMPARE(fn(emptyLines, A::Empty), QByteArray());
    QCOMPARE(fn(emptyLines, A::Dedupe), QByteArray("\n"));
    QCOMPARE(fn(emptyLines, A::CrLf), QByteArray("\r\n").repeated(emptyLines.size()));
    const auto oversized = transformText(emptyLines.repeated(5), A::Asc, {}, stop);
    QVERIFY(!oversized.error.isEmpty() && oversized.bytes.isEmpty());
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
    for (auto action : {A::Upper, A::Dedupe, A::Asc, A::Escape}) {
        const auto cancelled = transformText(sample, action, {}, stop);
        QCOMPARE(cancelled.error, QStringLiteral("已取消"));
        QVERIFY(cancelled.bytes.isEmpty());
    }
}

void PhaseTwoTests::editingCommands() {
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
    QTimer focusDialog;
    connect(&focusDialog, &QTimer::timeout, &w, [&] {
        auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dlg) return;
        focusDialog.stop();
        auto* narrowed=dlg->findChild<ScintillaEditorView*>();
        if (narrowed && narrowed->document()->allBytes()=="two") {
            narrowed->setByteSelection(3,3);
            narrowed->scintillaDocument()->insertUtf8AtCaret("!");
        }
        dlg->accept();
    });
    focusDialog.start(10);
    QVERIFY(trigger("窄化编辑选区…"));
    QCOMPARE(d->allBytes(),QByteArray("one\ntwo!\none\n"));
    QTimer historyDialog;
    connect(&historyDialog, &QTimer::timeout, &w, [&] {
        auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dlg) return;
        historyDialog.stop();
        if (auto* history=dlg->findChild<QListWidget*>()) history->setCurrentRow(0);
        dlg->accept();
    });
    historyDialog.start(10);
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
    w.activateWindow();
    QTRY_VERIFY(w.isActiveWindow());
    v->setByteSelection(0, 3);
    second->setFocus();
    QTRY_VERIFY(second->hasFocus());
    second->send(SCI_SETSEL, 4, 7);
    QCOMPARE(d->selection().startByte, 4);
    v->setFocus();
    QTRY_VERIFY(v->hasFocus());
    QCOMPARE(d->selection().startByte, 0);
    w.createNewTab();
    QVERIFY(!w.findChild<ScintillaEditBase*>("comparisonView"));
    tools->split(Qt::Vertical,0);
    auto* right = w.findChild<ScintillaEditorView*>("comparisonView");
    QVERIFY(right);
    QCOMPARE(right->send(SCI_GETDOCPOINTER),v->send(SCI_GETDOCPOINTER));
    QCOMPARE(right->send(SCI_GETMULTIPLESELECTION), 1);
    QCOMPARE(right->send(SCI_GETMARGINSENSITIVEN, 1), 1);
    auto* left = w.currentScintillaView();
    left->setInitialContent("left", true);
    left->setByteSelection(0, 4);
    w.activateWindow();
    QTRY_VERIFY(right->isVisible() && w.isActiveWindow());
    right->setFocus();
    QTRY_VERIFY(right->hasFocus());
    QTRY_COMPARE(w.currentScintillaView(), right);
    QCOMPARE(w.currentTabIndex(), 0);
    QCOMPARE(w.indexOfView(right), 0);
    right->setByteSelection(4, 7);
    QCOMPARE(right->send(SCI_GETSELECTIONSTART), 4);
    QVERIFY(trigger("加粗"));
    QVERIFY(d->hasMark(TextMarks::Bold));
    QVERIFY(left->scintillaDocument()->marks().isEmpty());
    tools->run(TextAction::Upper);
    QTRY_VERIFY(!tools->busy());
    QCOMPARE(d->readRange(0, 8), QByteArray("one\nTWO\n"));
    w.commandRegistry()->action(CommandId::EditUndo)->trigger();
    QCOMPARE(d->readRange(0, 8), QByteArray("one\ntwo\n"));
    right->setByteSelection(4, 4);
    QVERIFY(trigger("清除全部"));
    QVERIFY(trigger("切换书签"));
    QVERIFY(trigger("删除书签行"));
    QCOMPARE(d->readRange(0, 8), QByteArray("one\none\n"));
    QCOMPARE(left->document()->allBytes(), QByteArray("left"));
    left->setFocus();
    QTRY_COMPARE(w.currentScintillaView(), left);
    right->setFocus();
    QTRY_COMPARE(w.currentScintillaView(), right);
    tools->unsplit();
    QCOMPARE(w.currentScintillaView(), left);
    v->setByteSelection(0, 3);
    QCOMPARE(v->send(SCI_GETSELECTIONEND), 3);
}

void PhaseTwoTests::applyChunksAndRollback() {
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

void PhaseTwoTests::cleaningSpeed() {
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

void PhaseTwoTests::cleaningInterface() {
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

void PhaseTwoTests::gb18030ConversionChecksUtf8Tail() {
    MainWindow window(false);
    window.disableDraftAutoSave();
    QAction* convert = nullptr;
    for (auto* menu : window.findChildren<QMenu*>()) {
        if (menu->title() != QStringLiteral("转换保存编码")) continue;
        for (auto* action : menu->actions())
            if (action->text() == QStringLiteral("GB18030")) convert = action;
    }
    QVERIFY(convert);
    auto* view = window.currentScintillaView();
    auto* doc = view->document();
    const QByteArray prefix(256 * 1024 - 1, 'a');
    for (const auto& tail : {"e4", "e4b8", "f09f98", "ff"}) {
        const auto bytes = prefix + QByteArray::fromHex(tail);
        view->setInitialContent(bytes, true);
        const auto version = doc->viewVersion();
        convert->trigger();
        QCOMPARE(doc->encoding().name, QStringLiteral("UTF-8"));
        QCOMPARE(doc->viewVersion(), version);
        QCOMPARE(doc->allBytes(), bytes);
    }
    // 分片边界恰好落在三字节字符中间，下一片补全后允许转换。
    const auto valid = prefix + QByteArray::fromHex("e4b8ad");
    view->setInitialContent(valid, true);
    convert->trigger();
    QCOMPARE(doc->encoding().name, QStringLiteral("GB18030"));
    QCOMPARE(doc->allBytes(), valid);
}

void PhaseTwoTests::legacyEncoding() {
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

} // namespace litetext
