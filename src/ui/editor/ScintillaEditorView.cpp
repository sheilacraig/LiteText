#include "ScintillaEditorView.h"
#include "SyntaxHighlighter.h"
#include "ui/theme/ThemeManager.h"
#include <algorithm>

namespace litetext {

namespace {

constexpr int kLineNumberMargin = 0;

int toSciColor(const QColor& c) {
    return (c.blue() << 16) | (c.green() << 8) | c.red();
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
        if (m_doc->isPaged()) {
            send(SCI_SETENDATLASTLINE,m_doc->pageStart()+m_doc->byteLength()==m_doc->totalBytes());
            updateFileScroll();
            updateLineScroll();
        }
    }
}

ScintillaEditorView::~ScintillaEditorView() {
    if (m_lineStop) *m_lineStop=true;
    if (m_highlightCancel) m_highlightCancel->store(true, std::memory_order_relaxed);
    if (m_doc) {
        m_doc->detachView(this);
    }
}

void ScintillaEditorView::initializeView(bool attachNewDocument) {
    m_primary=attachNewDocument;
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
    send(SCI_HIDESELECTION, 0);
    // 按布局字节数限制页面缓存，让绘制和查找定位复用同一批长行。
    send(SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);
    connect(this, &ScintillaEditBase::styleNeeded, this, [this](Scintilla::Position) {
        // 长行模式没有词法器。标记纯文本已处理，避免每次绘制都递增样式版本并复核整行。
        if (m_doc->usesLongLineMode() && send(SCI_GETLEXER) == 0)
            send(SCI_STARTSTYLING, static_cast<uptr_t>(send(SCI_GETLENGTH)));
    });
    m_highlightTimer.setSingleShot(true);
    connect(&m_highlightTimer, &QTimer::timeout, this, &ScintillaEditorView::refreshSearchHighlights);

    connect(m_doc.get(), &ScintillaDocument::backingDocumentReset, this, [this]() {
        // Re-apply user's indentation & caret preferences whenever Scintilla swaps backing documents (fixes Bug #1!)
        applyIndentationAndCaretPrefs();
        m_lastMarginLineDigits = 0;
        updateLineNumberMargin();
        applyLanguage(true);
        m_highlightVersion = 0;
        scheduleSearchHighlight();
    });
    connect(m_doc.get(), &ScintillaDocument::beforeContentMutated, this, &ScintillaEditorView::clearGhostSuggestion);
    connect(m_doc.get(), &ScintillaDocument::markLayoutChanged, this, &ScintillaEditorView::refreshMarkLayout);
    connect(this,&ScintillaEditBase::resized,this,&ScintillaEditorView::updateFileScroll);
    connect(m_doc.get(),&ScintillaDocument::horizontalReady,this,&ScintillaEditorView::alignLongLine);
    connect(m_doc.get(),&ScintillaDocument::pageLineOffsetChanged,this,[this] { viewport()->update(); });
    connect(m_doc.get(),&ScintillaDocument::pageLayoutChanged,this,[this] {
        send(SCI_SETENDATLASTLINE,m_doc->pageStart()+m_doc->byteLength()==m_doc->totalBytes());
        send(SCI_SETXOFFSET,0);
        send(SCI_SETFIRSTVISIBLELINE,0);
    });
    connect(m_doc.get(),&ScintillaDocument::pageScrollRequested,this,[this](qint64 row,qint64 x) {
        send(SCI_GOTOLINE,row);
        send(SCI_SETFIRSTVISIBLELINE,row);
        send(SCI_SETXOFFSET,x);
    });
    connect(m_doc.get(),&ScintillaDocument::pageEndRequested,this,[this](qint64 position) {
        send(SCI_GOTOPOS,position);
        send(SCI_SCROLLCARET);
    });
    connect(this,&ScintillaEditBase::resized,this,&ScintillaEditorView::updateLineScroll);
    connect(m_doc.get(), &ScintillaDocument::stateChanged, this, [this]() {
        updateLineNumberMargin();
        updateFileScroll();
        updateLineScroll();
        scheduleSearchHighlight();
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

    // 共享文档的每个视图都收到同一条修改通知，仅主视图推进文档版本。
    connect(this, &ScintillaEditBase::modified, this, &ScintillaEditorView::onScintillaModified);
    connect(this, &ScintillaEditBase::resized, this, &ScintillaEditorView::scheduleSearchHighlight);
    connect(this, &ScintillaEditBase::updateUi, this, &ScintillaEditorView::onScintillaUpdateUi);
    connect(this, &ScintillaEditBase::savePointChanged, this, [this](bool) {
        if (!m_doc->m_processingImeEvent && !m_doc->isBatchEditing()) emit documentStateChanged();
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
    configureMarks(*this);
    for (const auto indicator : {kSearchMatchIndicator, kCurrentSearchMatchIndicator}) {
        send(SCI_INDICSETSTYLE, indicator, INDIC_ROUNDBOX);
        send(SCI_INDICSETUNDER, indicator, 1);
        send(SCI_INDICSETFORE, indicator, toSciColor(indicator == kSearchMatchIndicator
            ? m_palette.warningBorder : m_palette.accent));
        send(SCI_INDICSETALPHA, indicator, indicator == kSearchMatchIndicator ? 65 : 110);
        send(SCI_INDICSETOUTLINEALPHA, indicator, indicator == kSearchMatchIndicator ? 130 : 255);
    }
}

void ScintillaEditorView::applyLanguage(bool force) {
    auto language = m_doc->usesLongLineMode() ? TextLanguage::PlainText : m_doc->effectiveLanguage();
    if (!force && m_appliedLanguage == language) return;
    if (m_primary) {
        if (language!=TextLanguage::PlainText && !m_doc->ensureStyleStorage()) language=TextLanguage::PlainText;
        SyntaxHighlighter::applyLexer(*this, language);
    }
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
    const int64_t lines = std::max<int64_t>({1,m_doc->indexedLines(),m_doc->lineOffset()+m_doc->lineCount()});
    int64_t digits = 1;
    int64_t v = lines;
    while (v >= 10) {
        v /= 10;
        ++digits;
    }
    digits = std::max<int64_t>(digits, 4);
    const int zoom = static_cast<int>(send(SCI_GETZOOM));
    if (digits == m_lastMarginLineDigits && zoom == m_lastMarginZoom) return;
    m_lastMarginLineDigits = digits;
    m_lastMarginZoom = zoom;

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
        m_currentSearchMatch = {-1, -1};
        if (m_ghost.isActive()) {
            clearGhostSuggestion();
        }
        if (!m_primary) return;
        clearSearchIndicators();
        emit textSpliced(position, (raw & SC_MOD_DELETETEXT) ? length : 0,
                         (raw & SC_MOD_INSERTTEXT) ? length : 0);
        if (m_doc->m_processingImeEvent) {
            m_doc->m_imeTextChanged = true;
            return;
        }
        // 选区边界逐段跟踪，文档状态只在整组撤销或重做完成后刷新。
        if ((raw & SC_MULTISTEPUNDOREDO) && !(raw & SC_LASTSTEPINUNDOREDO)) return;
        if (raw & SC_MULTISTEPUNDOREDO) m_doc->notifyExternalTextModified();
        else m_doc->notifyExternalTextModified(position, (raw & SC_MOD_INSERTTEXT) ? length : 0);
    }
}

void ScintillaEditorView::onScintillaUpdateUi(Scintilla::Update updated) {
    if (m_doc->isBatchEditing()) return;

    const auto raw = static_cast<int>(updated);
    if (static_cast<int>(send(SCI_GETZOOM)) != m_lastMarginZoom) updateLineNumberMargin();
    if (raw & SC_UPDATE_V_SCROLL) updateFileScroll();
    if (raw & (SC_UPDATE_V_SCROLL|SC_UPDATE_H_SCROLL|SC_UPDATE_SELECTION)) updateLineScroll();
    if (raw & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL)) scheduleSearchHighlight();
    if (raw & SC_UPDATE_SELECTION) refreshCurrentSearchMatch();
    if ((raw & (SC_UPDATE_SELECTION | SC_UPDATE_CONTENT)) != 0) {
        if (m_ghost.isActive()) {
            const int64_t caretPos = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
            if (!m_ghost.matches(m_doc->viewVersion(), caretPos)) {
                clearGhostSuggestion();
            }
        }
        emit selectionOrCaretChanged();
    }
}

} // namespace litetext
