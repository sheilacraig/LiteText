#include "EditorTools.h"
#include "ScintillaEditorView.h"
#include "ui/MainWindow.h"
#include "ui/data/TaskProgress.h"
#include "ui/theme/ThemeManager.h"
#include <QElapsedTimer>
#include <ranges>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>

namespace litetext {
namespace {
void toggleBookmark(ScintillaEditorView* view, qint64 line) {
    view->send(view->send(SCI_MARKERGET, line) & 2 ? SCI_MARKERDELETE : SCI_MARKERADD, line, 1);
}

void invertBookmarks(QPointer<ScintillaEditorView> view) {
    const auto lines = view->send(SCI_GETLINECOUNT);
    constexpr int batchSize = 1024;
    if (lines <= batchSize) {
        for (qint64 i = 0; i < lines; ++i) toggleBookmark(view, i);
        return;
    }

    const auto doc = view->scintillaDocument();
    const auto version = doc->viewVersion();
    qint64 done = 0;
    std::atomic<bool> stop{false};
    data::TaskProgress progress(QObject::tr("正在反选书签行…"), 0, view->window(), stop);
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &progress, [&] {
        if (!view || view->scintillaDocument() != doc || doc->viewVersion() != version) {
            progress.complete();
            return;
        }
        // 书签只能在界面线程修改。取消时按相反顺序翻转已处理的行。
        QElapsedTimer slice;
        slice.start();
        for (int i = 0; i < batchSize; ++i) {
            if (stop ? done == 0 : done == lines) {
                progress.complete();
                return;
            }
            toggleBookmark(view, stop ? --done : done++);
            if (slice.elapsed() >= 4) break;
        }
        timer.start(0);
    });
    timer.start(0);
    progress.waitForTask();
}

QDialogButtonBox* buttons(QDialog& dlg, QVBoxLayout& layout) {
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    QObject::connect(box,&QDialogButtonBox::accepted,&dlg,&QDialog::accept);
    QObject::connect(box,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
    layout.addWidget(box);
    return box;
}
}

void EditorTools::installPanels(QMenu* edit, QMenu* view) {
    edit->addAction(tr("字符码位与插入…"), this, &EditorTools::insertCharacter);
    edit->addAction(tr("撤销历史…"), this, &EditorTools::undoPanel);
    edit->addAction(tr("剪贴板历史…"), QKeySequence("Ctrl+Shift+V"), this, &EditorTools::clipboardPanel);
    auto* panes = view->addMenu(tr("分屏对照"));
    panes->addAction(tr("左右分屏"),this,[this]{ split(Qt::Horizontal,m_window->currentTabIndex()); });
    panes->addAction(tr("上下分屏"),this,[this]{ split(Qt::Vertical,m_window->currentTabIndex()); });
    panes->addAction(tr("与其他标签对照…"),this,[this] {
        QStringList tabs;
        for (int i=0;i<m_window->tabCount();++i)
            tabs << tr("%1  %2").arg(i+1).arg(m_window->viewAt(i)->document()->displayName());
        auto item=QInputDialog::getItem(m_window,tr("分屏"),tr("右侧文档"),tabs,0,false);
        if (!item.isEmpty()) split(Qt::Horizontal,tabs.indexOf(item));
    });
    auto* scroll=panes->addAction(tr("同步滚动"));
    scroll->setCheckable(true);
    scroll->setChecked(m_syncScroll);
    connect(scroll,&QAction::toggled,this,[this](bool value){ m_syncScroll=value; });
    panes->addAction(tr("关闭分屏"),this,&EditorTools::unsplit);
    connect(QApplication::clipboard(),&QClipboard::dataChanged,this,[this] {
        if (QApplication::activeWindow()!=m_window || !current() || !current()->hasFocus()) return;
        const auto* mime=QApplication::clipboard()->mimeData();
        if (!mime || !mime->hasText()) return;
        ClipboardEntry entry{mime->text(),mime->html()};
        if (entry.text.isEmpty() || entry.text.size()+entry.html.size()>524288) return;
        if (!m_history.isEmpty() && m_history.head().text==entry.text && m_history.head().html==entry.html) return;
        m_history.prepend(entry);
        if (m_history.size()>20) m_history.removeLast();
    });
}

void EditorTools::split(Qt::Orientation orientation,int tab) {
    unsplit();
    auto* v=m_window->scintillaViewAt(tab);
    if (!v || !current()) return;
    m_splitSource=v;
    m_splitLeft=current();
    m_split->setOrientation(orientation);
    m_second=new ScintillaEditBase(m_split);
    m_second->setObjectName("comparisonView");
    m_second->send(SCI_SETDOCPOINTER,0,v->scintillaDocument()->nativeDocPointer());
    m_second->send(SCI_SETCODEPAGE,SC_CP_UTF8);
    m_second->send(SCI_SETWRAPMODE,v->send(SCI_GETWRAPMODE));
    QPointer<ScintillaEditorView> src(v);
    auto syncStyles = [this, src] {
        if (!m_second || !src) return;
        for (int style=0;style<=255;++style) {
            m_second->send(SCI_STYLESETFORE,style,src->send(SCI_STYLEGETFORE,style));
            m_second->send(SCI_STYLESETBACK,style,src->send(SCI_STYLEGETBACK,style));
            m_second->send(SCI_STYLESETSIZEFRACTIONAL,style,src->send(SCI_STYLEGETSIZEFRACTIONAL,style));
            char font[256]{};
            src->send(SCI_STYLEGETFONT,style,reinterpret_cast<sptr_t>(font));
            m_second->send(SCI_STYLESETFONT,style,reinterpret_cast<sptr_t>(font));
        }
        for (int id = 0; id <= INDIC_MAX; ++id) {
            m_second->send(SCI_INDICSETSTYLE, id, src->send(SCI_INDICGETSTYLE, id));
            m_second->send(SCI_INDICSETFORE, id, src->send(SCI_INDICGETFORE, id));
            m_second->send(SCI_INDICSETALPHA, id, src->send(SCI_INDICGETALPHA, id));
            m_second->send(SCI_INDICSETOUTLINEALPHA, id, src->send(SCI_INDICGETOUTLINEALPHA, id));
            m_second->send(SCI_INDICSETUNDER, id, src->send(SCI_INDICGETUNDER, id));
        }
        src->configureMarks(*m_second);
        m_second->send(SCI_SETCARETFORE,src->send(SCI_GETCARETFORE));
        m_second->send(SCI_SETMARGINWIDTHN,0,src->send(SCI_GETMARGINWIDTHN,0));
    };
    syncStyles();
    connect(v, &ScintillaEditorView::languageChanged, m_second, syncStyles);
    connect(v->scintillaDocument().get(), &ScintillaDocument::markLayoutChanged, m_second, [this, src] {
        if (m_second && src) src->configureMarks(*m_second);
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, m_second, [this, syncStyles](const ThemePalette&) {
        if (m_second) QTimer::singleShot(0, m_second, syncStyles);
    });
    m_split->setSizes({500,500});
    auto link=[this](QScrollBar* from,QScrollBar* to) {
        connect(from,&QScrollBar::valueChanged,m_second,[this,to](int n) {
            if (!m_syncScroll || m_scrolling) return;
            QScopedValueRollback<bool> guard(m_scrolling,true);
            to->setValue(n);
        });
    };
    auto pair=[&](QScrollBar* a,QScrollBar* b){ link(a,b); link(b,a); };
    pair(m_splitLeft->verticalScrollBar(),m_second->verticalScrollBar());
    pair(m_splitLeft->horizontalScrollBar(),m_second->horizontalScrollBar());
    m_second->send(SCI_SETFIRSTVISIBLELINE,m_splitLeft->send(SCI_GETFIRSTVISIBLELINE));
}

void EditorTools::unsplit() {
    delete m_second;
    m_second=nullptr;
    m_splitSource.clear();
    m_splitLeft.clear();
}

void EditorTools::focusSelection() {
    if (!current()) return;
    auto d=current()->scintillaDocument();
    auto s=d->selection();
    if (s.endByte<=s.startByte || current()->send(SCI_GETSELECTIONS)!=1 || current()->send(SCI_SELECTIONISRECTANGLE))
        return message(tr("请先选中一段连续文本"));
    const auto version=d->viewVersion();
    QDialog dialog(m_window);
    dialog.setWindowTitle(tr("窄化编辑 · 确定后仅更新原选区"));
    dialog.resize(760,520);
    QVBoxLayout layout(&dialog);
    auto* editor=new ScintillaEditorView(&dialog);
    editor->setInitialContent(d->readRange(s.startByte,s.endByte-s.startByte),true);
    layout.addWidget(editor);
    buttons(dialog,layout);
    editor->setFocus();
    if (dialog.exec()!=QDialog::Accepted || !editor->document()->isModified()) return;
    auto* local=editor->document();
    if (d->viewVersion()!=version || !d->replaceRange(s.startByte,s.endByte,local->readRange(0,local->byteLength()),d->contentVersion()))
        message(tr("原文已变化或只读，未应用编辑"));
}

void EditorTools::clipboardPanel() {
    if (!current()) return;
    QDialog dlg(m_window);
    dlg.setWindowTitle(tr("剪贴板历史 · 仅本次编辑会话"));
    dlg.resize(530,360);
    QVBoxLayout layout(&dlg);
    auto* list=new QListWidget;
    layout.addWidget(list);
    for (const auto& e:m_history) list->addItem(e.text.left(160).simplified());
    list->setCurrentRow(0);
    auto* format=new QComboBox;
    format->addItems({tr("纯文本"),tr("HTML 源码"),tr("合并为一行")});
    layout.addWidget(format);
    auto* clear=buttons(dlg,layout)->addButton(tr("清空历史"),QDialogButtonBox::ResetRole);
    connect(clear,&QPushButton::clicked,&dlg,[&]{ m_history.clear(); list->clear(); });
    connect(list,&QListWidget::itemDoubleClicked,&dlg,&QDialog::accept);
    if (dlg.exec()!=QDialog::Accepted || list->currentRow()<0 || !current()) return;
    const auto e=m_history.at(list->currentRow());
    if (format->currentIndex()==1 && e.html.isEmpty()) return message(tr("该条目无 HTML 格式"));
    auto d=current()->scintillaDocument();
    auto s=d->selection();
    auto value=format->currentIndex()==1?e.html:format->currentIndex()==2?e.text.simplified():e.text;
    d->replaceRange(s.startByte,s.endByte,value.toUtf8(),d->contentVersion());
}

void EditorTools::undoPanel() {
    auto* v=current();
    if (!v) return;
    QDialog dlg(m_window);
    dlg.setWindowTitle(tr("撤销历史 · 按编辑组回退或重做"));
    QVBoxLayout layout(&dlg);
    auto* list=new QListWidget;
    layout.addWidget(list);
    const int total=int(v->send(SCI_GETUNDOACTIONS));
    const int now=int(v->send(SCI_GETUNDOCURRENT));
    const int first=std::max(0,now-2000);
    const QStringList types{tr("插入"),tr("删除"),tr("格式")};
    for (int i=first;i<=std::min(total,now+2000);++i) {
        QString desc=i?tr("%1  %2  ·  字节 %3").arg(i)
            .arg(types.value(v->send(SCI_GETUNDOACTIONTYPE,i-1)&0xff,tr("编辑")))
            .arg(v->send(SCI_GETUNDOACTIONPOSITION,i-1)):tr("初始状态");
        list->addItem(i==now?tr("● 当前   ")+desc:desc);
    }
    list->setCurrentRow(now-first);
    connect(list,&QListWidget::itemDoubleClicked,&dlg,&QDialog::accept);
    buttons(dlg,layout);
    dlg.resize(410,420);
    const auto version=v->document()->viewVersion();
    if (dlg.exec()!=QDialog::Accepted || v!=current() || v->document()->viewVersion()!=version) return;
    int target=first+list->currentRow();
    int at=now;
    while ((now>target && at>target) || (now<target && at<target)) {
        const auto prevMarkVer = v->scintillaDocument()->markVersion();
        if (at>target) v->document()->undo(); else v->document()->redo();
        int next=int(v->send(SCI_GETUNDOCURRENT));
        if (next==at && v->scintillaDocument()->markVersion()==prevMarkVer) break;
        at=next;
    }
}

void EditorTools::insertCharacter() {
    if (!current()) return;
    auto d=current()->scintillaDocument();
    const auto version=d->viewVersion();
    auto sel=d->selection();
    const auto length=sel.isEmpty()?d->byteLength()-sel.startByte:sel.endByte-sel.startByte;
    auto text=QString::fromUtf8(d->readRange(sel.startByte,std::min<int64_t>(64,length)));
    QStringList codes;
    for (auto cp:text.toUcs4().mid(0,sel.endByte==sel.startByte?1:12))
        codes << QStringLiteral("U+%1").arg(uint(cp),4,16,QChar('0')).toUpper();
    QStringList samples{"😀","👍","❤️","🎉","✅","→","★","∞","±","×","÷","℃","…","—","U+00A0","U+3000"};
    bool ok=false;
    auto value=QInputDialog::getItem(m_window,tr("码位与特殊字符"),
        tr("光标或选区起始码位  %1\n选择字符，或输入 U+ 十六进制码位").arg(codes.join(' ')),samples,0,true,&ok);
    if (!ok || value.isEmpty()) return;
    if (value.startsWith("U+",Qt::CaseInsensitive)) {
        char32_t cp=value.mid(2).toUInt(&ok,16);
        if (!ok || !cp || cp>0x10ffff || QChar::isSurrogate(cp)) return message(tr("无效 Unicode 码位"));
        value=QString::fromUcs4(&cp,1);
    }
    if (!current() || current()->scintillaDocument()!=d || d->viewVersion()!=version ||
        !d->replaceRange(sel.startByte,sel.endByte,value.toUtf8(),d->contentVersion()))
        message(tr("文档已变化或只读，未插入字符"));
}

void EditorTools::bookmarks(int mode) {
    auto* v=current();
    if (!v) return;
    constexpr int mask=2;
    auto d=v->scintillaDocument();
    auto line=v->send(SCI_LINEFROMPOSITION,v->send(SCI_GETCURRENTPOS));
    if (!mode) return toggleBookmark(v, line);
    if (mode<=2) {
        const int cmd=mode==1?SCI_MARKERNEXT:SCI_MARKERPREVIOUS;
        auto found=v->send(cmd,line+(mode==1?1:-1),mask);
        if (found<0) found=v->send(cmd,mode==1?0:d->lineCount()-1,mask);
        if (found>=0) v->send(SCI_GOTOLINE,found);
        return;
    }
    if (mode==3) { v->send(SCI_MARKERDELETEALL,1); return; }
    if (mode==4) return invertBookmarks(v);
    QVector<QPair<qint64,qint64>> ranges;
    for (auto i=v->send(SCI_MARKERNEXT,0,mask);i>=0;i=v->send(SCI_MARKERNEXT,i+1,mask)) {
        auto start=v->send(SCI_POSITIONFROMLINE,i);
        auto end=i+1==d->lineCount()?d->byteLength():v->send(SCI_POSITIONFROMLINE,i+1);
        if (!ranges.empty() && ranges.last().second==start) ranges.last().second=end;
        else ranges.append({start,end});
    }
    if (ranges.empty()) return message(tr("没有书签行"));
    if (mode==5) {
        QByteArray output;
        for (auto [a,b]:ranges) output+=d->readRange(a,b-a);
        m_window->createNewTab(tr("书签行"),output,false);
    } else if (!d->isReadOnly()) {
        d->beginUndoAction();
        for (auto [a,b]:std::as_const(ranges) | std::views::reverse) {
            // 最后一条有内容的行若已带行尾，范围内已有分隔符。
            if (b==d->byteLength() && a>0 && (a==b || v->send(SCI_POSITIONFROMLINE,d->lineCount()-1)<b))
                a=v->send(SCI_GETLINEENDPOSITION,v->send(SCI_LINEFROMPOSITION,a)-1);
            v->send(SCI_DELETERANGE,a,b-a);
        }
        v->send(SCI_MARKERDELETEALL,1);
        d->endUndoAction();
    }
}

void EditorTools::setMarkers(const QStringList& terms) {
    auto* v=current();
    if (!v) return;
    auto clean=terms;
    clean.removeAll(QString());
    clean.removeDuplicates();
    constexpr int colors[]={0x00bcff,0xfb9744,0x64c926,0xcb64e9,0x4958ed,0xcaac00,0xee8080,0x80e0e0};
    for (int i=0;i<8;++i) {
        v->send(SCI_INDICSETSTYLE,22+i,INDIC_ROUNDBOX);
        v->send(SCI_INDICSETFORE,22+i,colors[i]);
        v->send(SCI_INDICSETALPHA,22+i,105);
    }
    v->setProperty("markerTerms",clean.mid(0,8));
    v->setProperty("markerKey",QVariant());
    markVisible(v);
}

void EditorTools::markVisible(ScintillaEditorView* v) {
    auto d=v->scintillaDocument();
    auto terms=v->property("markerTerms").toStringList();
    int64_t padding=4;
    for (auto& term:terms) padding=std::max<int64_t>(padding,term.size()*4);
    auto ranges=v->visibleRanges(0,d->byteLength(),padding,false);
    const auto key=QByteArray::number(qulonglong(d->viewVersion()))+':'+QByteArray::number(qulonglong(qHash(ranges)));
    if (v->property("markerKey").toByteArray()==key) return;
    v->setProperty("markerKey",key);
    for (int i=0;i<8;++i) {
        v->send(SCI_SETINDICATORCURRENT,22+i);
        v->send(SCI_INDICATORCLEARRANGE,0,d->byteLength());
        if (i>=terms.size()) continue;
        const auto needle=terms[i].toUtf8();
        for (auto [a,b]:ranges) {
            auto bytes=d->readRange(a,b-a);
            for (auto pos=bytes.indexOf(needle);pos>=0;pos=bytes.indexOf(needle,pos+needle.size()))
                v->send(SCI_INDICATORFILLRANGE,a+pos,needle.size());
        }
    }
}
} // namespace litetext
