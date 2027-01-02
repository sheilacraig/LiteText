#include "EditorTools.h"
#include "ScintillaEditorView.h"
#include "ui/MainWindow.h"
#include <QTimer>
#include <QMenuBar>
#include <QMenu>
#include <QSplitter>
#include <QTabWidget>
#include <QStatusBar>
#include <QInputDialog>
#include <QLineEdit>
#include <QBoxLayout>

namespace litetext {
using Jump = ScintillaDocument::PageAction;
static constexpr int bookmark = 1;
static constexpr int mask = 1 << bookmark;

EditorTools::EditorTools(MainWindow* w, QVBoxLayout* layout, QTabWidget* tabs, QToolBar* styleToolBar)
    : QObject(w), m_window(w), m_styleToolBar(styleToolBar) {
    m_split = new QSplitter(Qt::Horizontal);
    delete layout->replaceWidget(tabs, m_split);
    m_split->addWidget(tabs);
    m_split->setChildrenCollapsible(false);
    auto menu = [w](const char* name) { return w->menuBar()->findChild<QMenu*>(QString::fromLatin1(name)); };
    auto* text = new QMenu(tr("文本(&X)"), w->menuBar());
    w->menuBar()->insertMenu(menu("viewMenu")->menuAction(), text);
    installEditing(menu("editMenu"), menu("searchMenu"), menu("viewMenu"));
    installText(menu("fileMenu"), text);
    installPanels(menu("editMenu"), menu("viewMenu"));
    installAi(menu("aiMenu"));
    connect(tabs, &QTabWidget::currentChanged, this, &EditorTools::unsplit);
    connect(tabs, &QTabWidget::currentChanged, this, &EditorTools::syncMarks);
}

EditorTools::~EditorTools() {
    if (m_stop) *m_stop = true;
}

ScintillaEditorView* EditorTools::current() const { return m_window->currentScintillaView(); }
void EditorTools::message(const QString& text) { m_window->statusBar()->showMessage(text, 5000); }

void EditorTools::bind(ScintillaEditorView* v) {
    auto refreshMarks = [this, v] { if (v == current()) syncMarks(); };
    connect(v, &ScintillaEditorView::selectionOrCaretChanged, this, refreshMarks);
    connect(v, &ScintillaEditorView::documentStateChanged, this, refreshMarks);
    // 限定样式快捷键只在文本编辑区生效，避免占用查找框、表格和 AI 输入框。
    if (auto* styles=m_window->findChild<QMenu*>("textStylesMenu")) {
        for (auto* action:styles->actions())
            if (!action->shortcut().isEmpty()) v->addAction(action);
    }
    auto* d = v->scintillaDocument().get();
    connect(d, &ScintillaDocument::pageStatus, this, [this, view=QPointer(v)](const QString& msg) {
        if (view && view == current()) message(msg);
    });
    connect(d, &ScintillaDocument::backingDocumentReset, this, [this, view=QPointer(v)] {
        if (view && (view == m_splitSource || view == m_splitLeft)) unsplit();
    });
    v->send(SCI_SETMULTIPLESELECTION, 1);
    v->send(SCI_SETADDITIONALSELECTIONTYPING, 1);
    v->send(SCI_SETMULTIPASTE, SC_MULTIPASTE_EACH);
    v->send(SCI_SETRECTANGULARSELECTIONMODIFIER, SCMOD_ALT);
    v->send(SCI_SETVIRTUALSPACEOPTIONS, SCVS_RECTANGULARSELECTION);
    v->send(SCI_MARKERDEFINE, bookmark, SC_MARK_BOOKMARK);
    v->send(SCI_MARKERSETBACK, bookmark, 0xd67926);
    v->send(SCI_SETMARGINWIDTHN,1,14);
    v->send(SCI_SETMARGINMASKN, 1, mask);
    v->send(SCI_SETMARGINSENSITIVEN, 1, 1);
    constexpr int colors[]={0x00bcff,0xfb9744,0x64c926,0xcb64e9,0x4958ed,0xcaac00,0xee8080,0x80e0e0};
    for (int i=0;i<8;++i) {
        v->send(SCI_INDICSETSTYLE,22+i,INDIC_ROUNDBOX);
        v->send(SCI_INDICSETFORE,22+i,colors[i]);
        v->send(SCI_INDICSETALPHA,22+i,105);
    }
    connect(v, &ScintillaEditBase::marginClicked, v, [v](auto pos, auto, int margin) {
        if (margin != 1) return;
        const auto line = v->send(SCI_LINEFROMPOSITION, pos);
        v->send(v->send(SCI_MARKERGET,line) & mask ? SCI_MARKERDELETE : SCI_MARKERADD, line, bookmark);
    });
    connect(v, &ScintillaEditBase::charAdded, this, [this,v](int ch) {
        if (v != current() || v->isImeComposing()) return;
        if (m_indent && v->send(SCI_GETSELECTIONS) == 1 &&
            (ch == '\n' || (ch == '\r' && v->send(SCI_GETEOLMODE) == SC_EOL_CR))) {
            const auto line = v->send(SCI_LINEFROMPOSITION, v->send(SCI_GETCURRENTPOS));
            if (line > 0 && v->send(SCI_GETLINEINDENTATION, line) == 0) {
                const auto amount = v->send(SCI_GETLINEINDENTATION, line-1);
                if (amount) {
                    v->send(SCI_SETLINEINDENTATION, line, amount);
                    v->send(SCI_GOTOPOS, v->send(SCI_GETLINEINDENTPOSITION, line));
                }
            }
        }
        armCompletion(v);
    });
    auto* timer = new QTimer(v);
    timer->setSingleShot(true);
    connect(v, &ScintillaEditBase::updateUi, timer, [timer,v](auto flags) {
        if ((int(flags) & (SC_UPDATE_CONTENT|SC_UPDATE_V_SCROLL|SC_UPDATE_H_SCROLL)) &&
            !v->scintillaDocument()->property("markerTerms").toStringList().isEmpty() && !timer->isActive()) timer->start(40);
    });
    connect(timer, &QTimer::timeout, this, [this,v] { markVisible(v); });
}

void EditorTools::goLine() {
    if (!current()) return;
    auto d = current()->scintillaDocument();
    const auto version = d->viewVersion();
    bool ok = false;
    const auto n = QInputDialog::getText(m_window, tr("跳转到行"), tr("行号（从 1 开始）"),
        QLineEdit::Normal, {}, &ok).toLongLong();
    if (!ok || n < 1 || !current() || current()->scintillaDocument() != d ||
        d->viewVersion() != version || d->isApplyingReplacement()) return;
    if (d->isPaged()) d->navigate(Jump::Line, n);
    else if (n <= d->lineCount()) current()->send(SCI_GOTOLINE, n-1);
    else message(tr("行号超出范围"));
}

void EditorTools::installEditing(QMenu* edit, QMenu* search, QMenu* view) {
    edit->addSeparator();
    installMarks(edit);
    auto* cursors = edit->addMenu(tr("多光标与列编辑"));
    auto send = [this](int code, int arg=0) {
        return [this,code,arg] { if (auto* v = current()) v->send(code,arg); };
    };
    cursors->addAction(tr("选中下一个相同文本"), QKeySequence("Ctrl+D"), this, send(SCI_MULTIPLESELECTADDNEXT));
    cursors->addAction(tr("选中全部相同文本"), QKeySequence("Ctrl+Shift+L"), this, send(SCI_MULTIPLESELECTADDEACH));
    cursors->addAction(tr("矩形选区（Alt + 拖动）"), this, send(SCI_SETSELECTIONMODE, SC_SEL_RECTANGLE));
    cursors->addAction(tr("恢复单光标"), this, [this] {
        if (auto* v=current()) { v->send(SCI_SETSELECTIONMODE, SC_SEL_STREAM); v->send(SCI_CLEARSELECTIONS); }
    });
    auto* indent = edit->addAction(tr("自动缩进"));
    indent->setCheckable(true);
    indent->setChecked(true);
    connect(indent, &QAction::toggled, this, [this](bool enabled){ m_indent = enabled; });
    search->addSeparator();
    search->addAction(tr("跳转到行…"), QKeySequence("Ctrl+G"), this, &EditorTools::goLine);
    auto* marks = search->addMenu(tr("书签"));
    const QStringList titles{tr("切换书签"), tr("下一个书签"), tr("上一个书签"), tr("清除全部"),
        tr("反选书签行"), tr("提取书签行到新文档"), tr("删除书签行")};
    const QStringList keys{"Ctrl+F2", "F2", "Shift+F2"};
    for (int i=0; i<titles.size(); ++i)
        marks->addAction(titles[i], QKeySequence(keys.value(i)), this, [this,i] { bookmarks(i); });
    search->addAction(tr("多词自动着色…"), this, [this] {
        if (!current()) return;
        bool ok = false;
        auto value = QInputDialog::getMultiLineText(m_window, tr("自动标记"), tr("每行一个词，最多 8 种颜色。留空清除。"),
            current()->scintillaDocument()->property("markerTerms").toStringList().join('\n'), &ok);
        if (ok) setMarkers(value.split('\n', Qt::SkipEmptyParts));
    });
    view->addAction(tr("窄化编辑选区…"), this, &EditorTools::focusSelection);
}
} // namespace litetext
