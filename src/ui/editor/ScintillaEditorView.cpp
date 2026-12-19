#include "ScintillaEditorView.h"
#include "SyntaxHighlighter.h"
#include "ui/theme/ThemeManager.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QPainter>
#include <QScopedValueRollback>
#include <QUrl>
#include <algorithm>

namespace litetext {

namespace {

constexpr int kLineNumberMargin = 0;

int toSciColor(const QColor& c) {
    return (c.blue() << 16) | (c.green() << 8) | c.red();
}

bool hasLocalFileUrls(const QMimeData* mime) {
    if (!mime || !mime->hasUrls()) return false;
    for (const QUrl& url : mime->urls()) {
        if (url.isLocalFile()) return true;
    }
    return false;
}

} // namespace

ScintillaEditorView::ScintillaEditorView(QWidget* parent)
    : ScintillaEditBase(parent),
      m_doc(std::make_shared<ScintillaDocument>()),
      m_palette(ThemeManager::instance().palette()) {
    initializeView(/*attachNewDocument=*/true);
}

ScintillaEditorView::ScintillaEditorView(std::shared_ptr<ScintillaDocument> sharedDoc, QWidget* parent)
    : ScintillaEditBase(parent),
      m_doc(sharedDoc ? std::move(sharedDoc) : std::make_shared<ScintillaDocument>()),
      m_palette(ThemeManager::instance().palette()) {
    const bool hasExistingPtr = (m_doc->nativeDocPointer() != 0);
    initializeView(/*attachNewDocument=*/!hasExistingPtr);
    if (hasExistingPtr) {
        const sptr_t ptr = static_cast<sptr_t>(m_doc->nativeDocPointer());
        send(SCI_ADDREFDOCUMENT, 0, ptr);
        send(SCI_SETDOCPOINTER, 0, ptr);
        send(SCI_RELEASEDOCUMENT, 0, ptr);
        applyIndentationAndCaretPrefs();
        updateLineNumberMargin();
    }
}

ScintillaEditorView::~ScintillaEditorView() {
    if (m_doc) {
        m_doc->detachView(this);
    }
}

void ScintillaEditorView::initializeView(bool attachNewDocument) {
    send(SCI_SETIMEINTERACTION, SC_IME_INLINE);
    send(SCI_SETIDLESTYLING, SC_IDLESTYLING_NONE);
    send(SCI_SETBUFFEREDDRAW, 0);
    send(SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DEFAULT);

    send(SCI_SETMARGINTYPEN, kLineNumberMargin, SC_MARGIN_NUMBER);
    send(SCI_SETMARGINWIDTHN, 1, 8);
    send(SCI_SETMARGINWIDTHN, 2, 0);
    send(SCI_SETCARETWIDTH, 2);
    send(SCI_SETSCROLLWIDTHTRACKING, 1);
    send(SCI_SETSCROLLWIDTH, 200);
    send(SCI_SETWRAPMODE, SC_WRAP_NONE);

    connect(m_doc.get(), &ScintillaDocument::backingDocumentReset, this, [this]() {
        // Re-apply user's indentation & caret preferences whenever Scintilla swaps backing documents (fixes Bug #1!)
        applyIndentationAndCaretPrefs();
        m_lastMarginLineDigits = 0;
        updateLineNumberMargin();
        applyLanguage(true);
    });
    connect(m_doc.get(), &ScintillaDocument::beforeContentMutated, this, &ScintillaEditorView::clearGhostSuggestion);
    connect(m_doc.get(), &ScintillaDocument::stateChanged, this, [this]() {
        updateLineNumberMargin();
        emit documentStateChanged();
    });
    connect(m_doc.get(), &ScintillaDocument::selectionChanged, this, &ScintillaEditorView::selectionOrCaretChanged);
    connect(m_doc.get(), &ScintillaDocument::languageChanged, this, [this]() {
        applyLanguage();
        emit languageChanged();
    });
    connect(m_doc.get(), &ScintillaDocument::longLineModeChanged, this, [this]() {
        // 先停止换行和词法分析，再进行光标定位或重绘，避免首次显示触发整行重排。
        send(SCI_SETWRAPMODE, wordWrap() ? SC_WRAP_WORD : SC_WRAP_NONE);
        send(SCI_SETLAYOUTCACHE, m_doc->usesLongLineMode() ? SC_CACHE_CARET : SC_CACHE_PAGE);
        applyLanguage();
        emit documentStateChanged();
    });

    if (attachNewDocument) {
        m_doc->attachPrimaryView(this);
    }

    applyVisualStyling();
    applyLanguage();
    applyIndentationAndCaretPrefs();
    updateLineNumberMargin();

    connect(this, &ScintillaEditBase::modified, this, &ScintillaEditorView::onScintillaModified);
    connect(this, &ScintillaEditBase::updateUi, this, &ScintillaEditorView::onScintillaUpdateUi);
    connect(this, &ScintillaEditBase::savePointChanged, this, [this](bool) {
        if (!m_processingImeEvent) emit documentStateChanged();
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &ScintillaEditorView::applyTheme);
}

void ScintillaEditorView::applyVisualStyling() {
    const QString fontName = m_prefs.fontFamily.isEmpty() ? QStringLiteral("Cascadia Mono") : m_prefs.fontFamily;
    const int fontSize = std::clamp(m_prefs.fontSizePt, 7, 48);
    const QByteArray fontUtf8 = fontName.toUtf8();

    sends(SCI_STYLESETFONT, STYLE_DEFAULT, fontUtf8.constData());
    send(SCI_STYLESETSIZE, STYLE_DEFAULT, fontSize);
    send(SCI_STYLESETCHECKMONOSPACED, STYLE_DEFAULT, 1);
    send(SCI_STYLESETFORE, STYLE_DEFAULT, toSciColor(m_palette.editorFg));
    send(SCI_STYLESETBACK, STYLE_DEFAULT, toSciColor(m_palette.editorBg));
    send(SCI_STYLECLEARALL);

    send(SCI_STYLESETFORE, STYLE_LINENUMBER, toSciColor(m_palette.editorMarginFg));
    send(SCI_STYLESETBACK, STYLE_LINENUMBER, toSciColor(m_palette.editorMarginBg));

    send(SCI_SETCARETLINEBACK, toSciColor(m_palette.editorCaretLineBg));
    send(SCI_SETSELBACK, 1, toSciColor(m_palette.editorSelectionBg));
    send(SCI_SETCARETFORE, toSciColor(m_palette.editorCaretFg));
    SyntaxHighlighter::applyColors(*this, m_doc->effectiveLanguage(), m_palette);
}

void ScintillaEditorView::applyLanguage(bool force) {
    const auto language = m_doc->usesLongLineMode() ? TextLanguage::PlainText : m_doc->effectiveLanguage();
    if (!force && m_appliedLanguage == language) return;
    SyntaxHighlighter::applyLexer(*this, language);
    m_appliedLanguage = language;
    // 恢复默认配色，避免上一个语言的同编号样式遗留。
    applyVisualStyling();
    viewport()->update();
}

void ScintillaEditorView::applyIndentationAndCaretPrefs() {
    const int tabW = std::clamp(m_prefs.tabWidth, 1, 16);
    send(SCI_SETTABWIDTH, static_cast<uptr_t>(tabW));
    send(SCI_SETINDENT, static_cast<uptr_t>(tabW));
    send(SCI_SETUSETABS, m_prefs.useSpacesForTab ? 0 : 1);
    send(SCI_SETCARETLINEVISIBLE, m_prefs.highlightCurrentLine ? 1 : 0);
}

void ScintillaEditorView::applyEditorPreferences(const AppSettings& settings) {
    m_prefs = settings;
    applyVisualStyling();
    applyIndentationAndCaretPrefs();
    m_lastMarginLineDigits = 0;
    updateLineNumberMargin();
    viewport()->update();
}

void ScintillaEditorView::applyTheme(const ThemePalette& palette) {
    m_palette = palette;
    applyVisualStyling();
    m_lastMarginLineDigits = 0;
    updateLineNumberMargin();
    viewport()->update();
}

void ScintillaEditorView::updateLineNumberMargin() {
    if (!m_prefs.showLineNumbers) {
        m_lastMarginLineDigits = -1;
        send(SCI_SETMARGINWIDTHN, kLineNumberMargin, 0);
        return;
    }
    const int64_t lines = std::max<int64_t>(1, m_doc->lineCount());
    int64_t digits = 1;
    int64_t v = lines;
    while (v >= 10) {
        v /= 10;
        ++digits;
    }
    digits = std::max<int64_t>(digits, 4);
    if (digits == m_lastMarginLineDigits) return;
    m_lastMarginLineDigits = digits;

    QByteArray sample(static_cast<int>(digits), '9');
    sample.prepend('_');
    const int width = static_cast<int>(sends(SCI_TEXTWIDTH, STYLE_LINENUMBER, sample.constData())) + 12;
    send(SCI_SETMARGINWIDTHN, kLineNumberMargin, width);
}

PreflightResult ScintillaEditorView::loadFromFile(const QString& path, const FileLimits& limits) {
    return m_doc->loadFromFile(path, limits);
}

SaveResult ScintillaEditorView::saveToFile(const QString& targetPath, bool checkExternalModification) {
    return m_doc->saveToFile(targetPath, checkExternalModification);
}

void ScintillaEditorView::loadDraftContent(const QByteArray& utf8, const DraftEntry& entry) {
    m_doc->loadDraftContent(utf8, entry);
    setWordWrap(entry.wordWrap);
}

void ScintillaEditorView::setInitialContent(const QByteArray& utf8, bool markClean) {
    m_doc->setInitialContent(utf8, markClean);
}

void ScintillaEditorView::setWordWrap(bool enabled) {
    m_wordWrap = enabled;
    send(SCI_SETWRAPMODE, wordWrap() ? SC_WRAP_WORD : SC_WRAP_NONE);
}

void ScintillaEditorView::cut() {
    if (!m_doc->isReadOnly()) {
        clearGhostSuggestion();
        send(SCI_CUT);
    }
}

void ScintillaEditorView::copy() {
    send(SCI_COPY);
}

void ScintillaEditorView::paste() {
    if (!m_doc->isReadOnly()) {
        clearGhostSuggestion();
        send(SCI_PASTE);
    }
}

void ScintillaEditorView::selectAll() {
    send(SCI_SELECTALL);
}

void ScintillaEditorView::setGhostSuggestion(const QString& text, uint64_t expectedVersion, int64_t expectedCaret) {
    if (text.isEmpty() || m_imeComposing || m_doc->isReadOnly()) return;
    const int64_t currentCaret = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
    if (expectedVersion != m_doc->contentVersion() || expectedCaret != currentCaret) {
        return;
    }
    m_ghost.set(text, expectedVersion, expectedCaret);
    viewport()->update();
}

void ScintillaEditorView::clearGhostSuggestion() {
    if (m_ghost.clear()) {
        viewport()->update();
        emit ghostSuggestionDismissed();
    }
}

bool ScintillaEditorView::acceptGhostSuggestion() {
    if (!m_ghost.isActive() || m_imeComposing || m_doc->isReadOnly()) return false;
    const int64_t currentCaret = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
    if (!m_ghost.matches(m_doc->contentVersion(), currentCaret)) {
        clearGhostSuggestion();
        return false;
    }

    const QString text = m_ghost.text();
    m_ghost.clear();

    const QByteArray utf8 = text.toUtf8();
    m_doc->beginUndoAction();
    send(SCI_INSERTTEXT, static_cast<uptr_t>(currentCaret), reinterpret_cast<sptr_t>(utf8.constData()));
    send(SCI_GOTOPOS, static_cast<uptr_t>(currentCaret + utf8.size()));
    m_doc->endUndoAction();

    viewport()->update();
    emit ghostSuggestionAccepted(text);
    return true;
}

void ScintillaEditorView::paintEvent(QPaintEvent* event) {
    ScintillaEditBase::paintEvent(event);

    if (!m_ghost.isActive() || m_imeComposing) return;
    const int64_t caretPos = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
    if (!m_ghost.matches(m_doc->contentVersion(), caretPos)) return;

    const int x = static_cast<int>(send(SCI_POINTXFROMPOSITION, 0, static_cast<sptr_t>(caretPos)));
    const int y = static_cast<int>(send(SCI_POINTYFROMPOSITION, 0, static_cast<sptr_t>(caretPos)));
    const int lineHeight = std::max(14, static_cast<int>(send(SCI_TEXTHEIGHT, 0)));
    const int64_t curLine = static_cast<int64_t>(send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(caretPos)));
    const int64_t curLineEnd = static_cast<int64_t>(send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(curLine)));
    const bool atLineEnd = (caretPos == curLineEnd);

    QPainter painter(viewport());
    m_ghost.paint(painter,
                  viewport()->width(),
                  x,
                  y,
                  lineHeight,
                  atLineEnd,
                  m_prefs.fontFamily,
                  m_prefs.fontSizePt,
                  m_palette);
}

void ScintillaEditorView::keyPressEvent(QKeyEvent* event) {
    if (!m_imeComposing && m_ghost.isActive()) {
        if (event->key() == Qt::Key_Tab && event->modifiers() == Qt::NoModifier) {
            acceptGhostSuggestion();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
            clearGhostSuggestion();
            event->accept();
            return;
        }
    }
    ScintillaEditBase::keyPressEvent(event);
}

void ScintillaEditorView::inputMethodEvent(QInputMethodEvent* event) {
    const bool hasPreedit = !event->preeditString().isEmpty();
    const bool hasCommit = !event->commitString().isEmpty();

    m_imeComposing = hasPreedit;
    if (hasPreedit || hasCommit) {
        clearGhostSuggestion();
    }
    // Scintilla 逐字插入预编辑串，提交时还会逐字回退。保留每段位置变化，
    // 在本次输入事件返回前一次性通知查找、草稿、AI 和状态栏。
    {
        QScopedValueRollback<bool> processing(m_processingImeEvent, true);
        ScintillaEditBase::inputMethodEvent(event);
    }
    if (!m_processingImeEvent && m_imeTextChanged) {
        m_imeTextChanged = false;
        m_doc->notifyExternalTextModified();
    }
}

void ScintillaEditorView::contextMenuEvent(QContextMenuEvent* event) {
    emit contextMenuRequested(event->globalPos());
    event->accept();
}

void ScintillaEditorView::dragEnterEvent(QDragEnterEvent* event) {
    // 拦截 URL 拖放，避免被 ScintillaEditBase 静默吞掉；纯文本拖拽仍交给 Scintilla。
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        if (hasLocalFileUrls(event->mimeData())) {
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
        return;
    }
    ScintillaEditBase::dragEnterEvent(event);
}

void ScintillaEditorView::dragMoveEvent(QDragMoveEvent* event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        if (hasLocalFileUrls(event->mimeData())) {
            event->acceptProposedAction();
        } else {
            event->ignore();
        }
        return;
    }
    ScintillaEditBase::dragMoveEvent(event);
}

void ScintillaEditorView::dropEvent(QDropEvent* event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        QStringList localFiles;
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                localFiles.append(url.toLocalFile());
            }
        }
        if (!localFiles.isEmpty()) {
            event->acceptProposedAction();
            emit localFilesDropped(localFiles);
        } else {
            event->ignore();
        }
        return;
    }
    ScintillaEditBase::dropEvent(event);
}

void ScintillaEditorView::onScintillaModified(Scintilla::ModificationFlags type,
                                              Scintilla::Position position,
                                              Scintilla::Position length,
                                              Scintilla::Position /*linesAdded*/,
                                              const QByteArray& /*text*/,
                                              Scintilla::Position /*line*/,
                                              Scintilla::FoldLevel /*foldNow*/,
                                              Scintilla::FoldLevel /*foldPrev*/) {
    if (m_doc->isBatchEditing()) return;

    const auto raw = static_cast<int>(type);
    if ((raw & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT)) != 0) {
        if (m_ghost.isActive()) {
            clearGhostSuggestion();
        }
        emit textSpliced(position, (raw & SC_MOD_DELETETEXT) ? length : 0,
                         (raw & SC_MOD_INSERTTEXT) ? length : 0);
        if (m_processingImeEvent) {
            m_imeTextChanged = true;
            return;
        }
        // 选区边界逐段跟踪，文档状态只在整组撤销或重做完成后刷新。
        if ((raw & SC_MULTISTEPUNDOREDO) && !(raw & SC_LASTSTEPINUNDOREDO)) return;
        m_doc->notifyExternalTextModified();
    }
}

void ScintillaEditorView::onScintillaUpdateUi(Scintilla::Update updated) {
    if (m_doc->isBatchEditing()) return;

    const auto raw = static_cast<int>(updated);
    if ((raw & (SC_UPDATE_SELECTION | SC_UPDATE_CONTENT)) != 0) {
        if (m_ghost.isActive()) {
            const int64_t caretPos = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
            if (!m_ghost.matches(m_doc->contentVersion(), caretPos)) {
                clearGhostSuggestion();
            }
        }
        emit selectionOrCaretChanged();
    }
}

} // namespace litetext
