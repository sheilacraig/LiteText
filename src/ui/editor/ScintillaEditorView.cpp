#include "ScintillaEditorView.h"
#include "core/text/GraphemeUtils.h"
#include "SyntaxHighlighter.h"
#include "core/text/LiteralMatcher.h"
#include "ui/theme/ThemeManager.h"

#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QApplication>
#include <QScrollBar>
#include <QWheelEvent>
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
    if (m_lineStop) *m_lineStop=true;
    if (m_highlightCancel) m_highlightCancel->store(true, std::memory_order_relaxed);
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
    connect(this,&ScintillaEditBase::resized,this,&ScintillaEditorView::updateFileScroll);
    connect(m_doc.get(),&ScintillaDocument::horizontalReady,this,&ScintillaEditorView::alignLongLine);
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

void ScintillaEditorView::clearSearchIndicators() {
    for (const auto indicator : {kSearchMatchIndicator, kCurrentSearchMatchIndicator}) {
        send(SCI_SETINDICATORCURRENT, indicator);
        send(SCI_INDICATORCLEARRANGE, 0, m_doc->byteLength());
    }
}

void ScintillaEditorView::setSearchHighlights(const QString& query, const SearchOptions& options) {
    const auto bytes = query.toUtf8();
    if (bytes == m_searchQuery && options.matchCase == m_searchOptions.matchCase &&
        options.scope.selectionOnly == m_searchOptions.scope.selectionOnly &&
        options.scope.startByte == m_searchOptions.scope.startByte && options.scope.endByte == m_searchOptions.scope.endByte) {
        scheduleSearchHighlight();
        return;
    }
    if (m_highlightCancel) m_highlightCancel->store(true, std::memory_order_relaxed);
    ++m_highlightGeneration;
    m_highlightVersion = 0;
    m_searchQuery = bytes;
    m_searchOptions = options;
    m_currentSearchMatch = {-1, -1};
    clearSearchIndicators();
    m_highlightTimer.stop();
    if (!bytes.isEmpty()) m_highlightTimer.start(0);
}

void ScintillaEditorView::setCurrentSearchMatch(int64_t startByte, int64_t endByte) {
    m_currentSearchMatch = {startByte, endByte};
    refreshCurrentSearchMatch();
}

void ScintillaEditorView::refreshCurrentSearchMatch() {
    send(SCI_SETINDICATORCURRENT, kCurrentSearchMatchIndicator);
    send(SCI_INDICATORCLEARRANGE, 0, m_doc->byteLength());
    if (m_currentSearchMatch.first < 0) return;
    const auto [start, end] = m_currentSearchMatch;
    if (m_searchQuery.isEmpty() || send(SCI_GETSELECTIONSTART) != start || send(SCI_GETSELECTIONEND) != end) {
        m_currentSearchMatch = {-1, -1};
        return;
    }
    if (end > start) send(SCI_INDICATORFILLRANGE, static_cast<uptr_t>(start), end - start);
}

void ScintillaEditorView::scheduleSearchHighlight() {
    if (!m_searchQuery.isEmpty() && !m_highlightTimer.isActive()) m_highlightTimer.start(20);
}

QVector<QPair<int64_t,int64_t>> ScintillaEditorView::visibleRanges(
    int64_t scopeStart, int64_t scopeEnd, int64_t padding, bool multiline) {
    QVector<QPair<int64_t,int64_t>> windows;
    const auto total = m_doc->byteLength();
    const auto first = send(SCI_GETFIRSTVISIBLELINE);
    const int height = std::max(1, static_cast<int>(send(SCI_TEXTHEIGHT, 0)));
    int textLeft = static_cast<int>(send(SCI_GETMARGINLEFT));
    for (int margin = 0; margin < send(SCI_GETMARGINS); ++margin)
        textLeft += static_cast<int>(send(SCI_GETMARGINWIDTHN, margin));
    for (int row = 0; row <= viewport()->height() / height; ++row) {
        const auto line = send(SCI_DOCLINEFROMVISIBLE, static_cast<uptr_t>(first + row));
        if (line < 0 || line >= m_doc->lineCount()) break;
        const auto lineStart = send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line));
        const auto lineEnd = send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line + 1));
        int64_t start = lineStart;
        int64_t end = lineEnd < 0 ? total : lineEnd;
        if (end - start > 1024) {
            // 超长行只读取水平可见区域，并为跨边界匹配保留余量。
            const auto y = row * height + height / 2;
            start = send(SCI_POSITIONFROMPOINTCLOSE, static_cast<uptr_t>(textLeft + 1), y);
            end = send(SCI_POSITIONFROMPOINT, static_cast<uptr_t>(viewport()->width() - 1), y);
            if (start < 0 || end < start) continue;
            start = std::max<int64_t>(lineStart, start - padding);
            end = std::min<int64_t>(lineEnd < 0 ? total : lineEnd, end + padding);
        } else if (multiline) {
            start -= padding;
            end += padding;
        }
        start = std::clamp(start, scopeStart, scopeEnd);
        end = std::clamp(end, start, scopeEnd);
        if (end <= start) continue;
        if (!windows.isEmpty() && start <= windows.last().second)
            windows.last().second = std::max(windows.last().second, end);
        else windows.push_back({start, end});
    }
    return windows;
}

void ScintillaEditorView::refreshSearchHighlights() {
    if (m_searchQuery.isEmpty() || m_doc->isBatchEditing()) return;
    const auto total = m_doc->byteLength();
    const auto scopeStart = m_searchOptions.scope.selectionOnly
        ? std::clamp<int64_t>(m_searchOptions.scope.startByte, 0, total) : 0;
    const auto scopeEnd = m_searchOptions.scope.selectionOnly
        ? std::clamp<int64_t>(m_searchOptions.scope.endByte, scopeStart, total) : total;
    const auto windows = visibleRanges(scopeStart, scopeEnd, std::max<int64_t>(4, m_searchQuery.size()*4),
        m_searchQuery.contains('\n') || m_searchQuery.contains('\r'));
    const auto version = m_doc->contentVersion();
    if (version == m_highlightVersion && windows == m_highlightWindows) return;
    if (m_highlightCancel) m_highlightCancel->store(true, std::memory_order_relaxed);
    const auto generation = ++m_highlightGeneration;
    m_highlightVersion = version;
    m_highlightWindows = windows;
    m_lastHighlightScanBytes = 0;
    QVector<QPair<int64_t, QByteArray>> snapshots;
    for (const auto& [start, end] : windows) {
        snapshots.push_back({start, m_doc->readRange(start, end - start)});
        m_lastHighlightScanBytes += end - start;
    }
    const auto query = m_searchQuery;
    const bool matchCase = m_searchOptions.matchCase;
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_highlightCancel = cancelled;
    auto matches = std::make_shared<QVector<QPair<int64_t, int64_t>>>();
    m_highlightTasks.submit([snapshots = std::move(snapshots), query, matchCase, cancelled, matches]() {
        for (const auto& [offset, text] : snapshots) {
            if (!scanLiteralMatches(text, query, matchCase, [&](int64_t start, int64_t end) {
                if (!matches->isEmpty() && matches->last().second == offset + start) {
                    matches->last().second = offset + end;
                } else {
                    matches->push_back({offset + start, offset + end});
                }
                return true;
            }, cancelled.get())) return;
        }
    }, [this, cancelled, generation, version, matches](bool ok) {
        if (!ok || cancelled->load(std::memory_order_relaxed) || generation != m_highlightGeneration ||
            version != m_doc->contentVersion()) return;
        send(SCI_SETINDICATORCURRENT, kSearchMatchIndicator);
        send(SCI_INDICATORCLEARRANGE, 0, m_doc->byteLength());
        for (const auto& [start, end] : *matches) {
            send(SCI_INDICATORFILLRANGE, static_cast<uptr_t>(start), end - start);
        }
        refreshCurrentSearchMatch();
    });
}

void ScintillaEditorView::applyLanguage(bool force) {
    auto language = m_doc->usesLongLineMode() ? TextLanguage::PlainText : m_doc->effectiveLanguage();
    if (!force && m_appliedLanguage == language) return;
    if (language!=TextLanguage::PlainText && !m_doc->ensureStyleStorage()) language=TextLanguage::PlainText;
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
    const int64_t lines = std::max<int64_t>({1,m_doc->indexedLines(),m_doc->lineOffset()+m_doc->lineCount()});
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
    scheduleSearchHighlight();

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

// Scintilla 只知道当前窗口，保留其内部滚动位置，另用一个覆盖全文件的滚动条。
void ScintillaEditorView::updateFileScroll() {
    if (m_doc->isBatchEditing()) return;
    if (!m_doc->isPaged()) {
        if (m_fileScroll && !m_fileScroll->isHidden()) {
            m_fileScroll->hide();
            setViewportMargins(0,0,0,0);
            send(SCI_SETVSCROLLBAR,1);
        }
        return;
    }
    if (!m_fileScroll) {
        m_fileScroll=new QScrollBar(Qt::Vertical,this);
        m_fileScroll->setObjectName("fileScroll");
        m_fileScroll->setAccessibleName(tr("全文件滚动条"));
        m_fileScroll->setFocusPolicy(Qt::NoFocus);
        m_scrollDelay.setSingleShot(true);
        connect(&m_scrollDelay,&QTimer::timeout,this,&ScintillaEditorView::scrollFile);
        connect(m_fileScroll,&QScrollBar::valueChanged,this,[this] {
            if (m_fileScroll->isSliderDown()) {
                if (!m_scrollDelay.isActive()) m_scrollDelay.start(16);
            } else scrollFile();
        });
        connect(m_fileScroll,&QScrollBar::sliderReleased,this,[this] {
            if (m_scrollDelay.isActive()) scrollFile();
            else updateFileScroll();
        });
    }
    if (m_fileScroll->isHidden()) {
        m_fileScroll->show();
        send(SCI_SETVSCROLLBAR,0);
    }
    const int widthBar=m_fileScroll->sizeHint().width();
    if (viewportMargins().right()!=widthBar) setViewportMargins(0,0,widthBar,viewportMargins().bottom());
    m_fileScroll->setGeometry(width()-frameWidth()-widthBar,viewport()->y(),widthBar,viewport()->height());
    if (m_doc->pageMoving() || m_fileScroll->isSliderDown() || m_scrollDelay.isActive()) return;
    const auto rows=std::max<qint64>(1,send(SCI_LINESONSCREEN));
    const auto total=m_doc->indexedLines();
    const auto first=send(SCI_GETFIRSTVISIBLELINE);
    const auto bytes=m_doc->totalBytes();
    const bool byLine=total>rows && m_doc->lineOffset()>=0;
    const auto maxPos=byLine?total-rows:std::max<qint64>(0,bytes-1);
    const auto visible=m_doc->pageStart()+send(SCI_POSITIONFROMLINE,first);
    const bool last=m_doc->pageStart()+m_doc->byteLength()==bytes && first+rows>=m_doc->lineCount();
    const qint64 position=last?maxPos:byLine?m_doc->lineOffset()+first:visible;
    const QSignalBlocker blocked(m_fileScroll);
    m_scrollLines=byLine;
    m_scrollLimit=maxPos;
    const int limit=int(std::min<qint64>(maxPos,INT_MAX));
    const auto scale=[=](qint64 n) { return maxPos>INT_MAX?qRound(double(n)*limit/maxPos):int(n); };
    m_fileScroll->setRange(0,limit);
    m_fileScroll->setPageStep(std::max(1,scale(byLine?rows:PagedFile::windowSize)));
    m_fileScroll->setSingleStep(byLine?1:std::max(1,m_fileScroll->pageStep()/4));
    m_fileScroll->setValue(scale(std::clamp<qint64>(position,0,maxPos)));
    m_fileScroll->setToolTip(byLine?tr("按全文件行号滚动"):tr("按全文件字节位置滚动"));
}

void ScintillaEditorView::scrollFile() {
    m_scrollDelay.stop();
    if (!m_doc->isPaged() || m_doc->isBatchEditing()) return;
    using Action=ScintillaDocument::PageAction;
    const auto value=m_fileScroll->value();
    const auto max=m_fileScroll->maximum();
    const qint64 target=m_scrollLimit>INT_MAX?qRound64(double(value)*m_scrollLimit/max):value;
    if (value==0) {
        if (m_doc->pageStart()==0) {
            m_doc->cancelPageTask();
            send(SCI_SETFIRSTVISIBLELINE,0);
        } else m_doc->navigate(Action::Jump,0);
    } else if (value==max) {
        if (m_doc->pageStart()+m_doc->byteLength()==m_doc->totalBytes()) {
            m_doc->cancelPageTask();
            send(SCI_SETFIRSTVISIBLELINE,m_doc->lineCount()-1);
        } else m_doc->navigate(Action::Previous,m_doc->totalBytes());
    } else if (m_scrollLines) {
        const auto local=target-m_doc->lineOffset();
        const auto rows=std::max<qint64>(1,send(SCI_LINESONSCREEN));
        if (m_doc->lineOffset()>=0 && local>=0 && local+rows<m_doc->lineCount()) {
            m_doc->cancelPageTask();
            send(SCI_SETFIRSTVISIBLELINE,local);
        } else m_doc->navigate(Action::Scroll,target+1);
    } else {
        m_doc->navigate(Action::Jump,target);
    }
}

void ScintillaEditorView::wheelEvent(QWheelEvent* event) {
    if (m_lineScroll && !m_lineScroll->isHidden() &&
        (event->modifiers()==Qt::ShiftModifier || event->angleDelta().x()!=0)) {
        const auto delta=event->angleDelta().x()?event->angleDelta().x():event->angleDelta().y();
        m_lineScroll->setValue(m_lineScroll->value()-delta*m_lineScroll->singleStep()/40);
        event->accept();
        return;
    }
    if (m_doc->isPaged() && event->modifiers()==Qt::NoModifier && !m_doc->isBatchEditing()
        && m_fileScroll && event->angleDelta().y()!=0) {
        if (m_scrollLines) {
            // Qt 原生滚动条处理系统滚轮行数、触控板小步增量及方向设置。
            QApplication::sendEvent(m_fileScroll,event);
            event->accept();
            return;
        }
        // 索引生成期间仍允许在当前窗口逐行滚动。
        const auto direction=event->angleDelta().y();
        const auto first=send(SCI_GETFIRSTVISIBLELINE);
        const auto start=m_doc->pageStart();
        const auto end=start+m_doc->byteLength();
        if (direction<0 && first+send(SCI_LINESONSCREEN)>=m_doc->lineCount() && end<m_doc->totalBytes())
            m_doc->navigate(ScintillaDocument::PageAction::Jump,end);
        else if (direction>0 && first==0 && start>0)
            m_doc->navigate(ScintillaDocument::PageAction::Previous,start);
        else send(SCI_LINESCROLL,0,direction<0?3:-3);
        event->accept();
        return;
    }
    ScintillaEditBase::wheelEvent(event);
}

void ScintillaEditorView::keyPressEvent(QKeyEvent* event) {
    if (!m_imeComposing && m_ghost.isActive()) {
        if (event->key()==Qt::Key_Right && event->modifiers()==Qt::ControlModifier) {
            const auto caret=send(SCI_GETCURRENTPOS);
            const auto text=m_ghost.text();
            const auto first=GraphemeUtils::sliceFirstGraphemes(text,1);
            if (m_ghost.matches(m_doc->contentVersion(),caret) && !first.isEmpty()) {
                setGhostSuggestion(first,m_doc->contentVersion(),caret);
                if (acceptGhostSuggestion() && text.size()>first.size())
                    setGhostSuggestion(text.mid(first.size()),m_doc->contentVersion(),send(SCI_GETCURRENTPOS));
            }
            event->accept();
            return;
        }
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
    if (m_doc->isPaged() && event->modifiers()==Qt::ControlModifier &&
        (event->key()==Qt::Key_Home || event->key()==Qt::Key_End)) {
        const bool end=event->key()==Qt::Key_End;
        using Action=ScintillaDocument::PageAction;
        m_doc->navigate(end ? Action::Previous : Action::Jump, end ? m_doc->totalBytes() : 0);
        event->accept();
        return;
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
        m_currentSearchMatch = {-1, -1};
        clearSearchIndicators();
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
    if (raw & SC_UPDATE_V_SCROLL) updateFileScroll();
    if (raw & (SC_UPDATE_V_SCROLL|SC_UPDATE_H_SCROLL)) updateLineScroll();
    if (raw & (SC_UPDATE_CONTENT | SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL)) scheduleSearchHighlight();
    if (raw & SC_UPDATE_SELECTION) refreshCurrentSearchMatch();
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
