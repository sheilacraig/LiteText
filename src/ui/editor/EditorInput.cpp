#include "ScintillaEditorView.h"
#include "core/text/GraphemeUtils.h"
#include "ui/LocalFileDrop.h"
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QScopedValueRollback>
#include <algorithm>

namespace litetext {

void ScintillaEditorView::setGhostSuggestion(const QString& text, uint64_t expectedVersion, int64_t expectedCaret) {
    if (text.isEmpty() || isImeComposing() || m_doc->isReadOnly()) return;
    const int64_t currentCaret = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
    if (expectedVersion != m_doc->viewVersion() || expectedCaret != currentCaret) {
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
    if (!m_ghost.isActive() || isImeComposing()) return false;
    if (m_doc->isReadOnly() || m_doc->isApplyingReplacement()) {
        clearGhostSuggestion();
        return false;
    }
    const int64_t currentCaret = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
    if (!m_ghost.matches(m_doc->viewVersion(), currentCaret) || send(SCI_GETSELECTIONS) != 1 ||
        send(SCI_GETSELECTIONSTART) != send(SCI_GETSELECTIONEND)) {
        clearGhostSuggestion();
        return false;
    }

    QString text = m_ghost.text();
    text.replace("\r\n", "\n").replace('\r', '\n');
    const auto mode = send(SCI_GETEOLMODE);
    if (mode == SC_EOL_CRLF) text.replace("\n", "\r\n");
    else if (mode == SC_EOL_CR) text.replace('\n', '\r');
    m_ghost.clear();

    m_doc->insertUtf8AtCaret(text.toUtf8());

    viewport()->update();
    emit ghostSuggestionAccepted(text);
    return true;
}

void ScintillaEditorView::paintEvent(QPaintEvent* event) {
    ScintillaEditBase::paintEvent(event);

    if (!m_ghost.isActive() || isImeComposing()) return;
    const int64_t caretPos = static_cast<int64_t>(send(SCI_GETCURRENTPOS));
    if (!m_ghost.matches(m_doc->viewVersion(), caretPos)) return;

    const int x = static_cast<int>(send(SCI_POINTXFROMPOSITION, 0, static_cast<sptr_t>(caretPos)));
    const int y = static_cast<int>(send(SCI_POINTYFROMPOSITION, 0, static_cast<sptr_t>(caretPos)));
    const int lineHeight = std::max(14, static_cast<int>(send(SCI_TEXTHEIGHT, 0)));
    const int64_t curLine = static_cast<int64_t>(send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(caretPos)));
    const int64_t curLineEnd = static_cast<int64_t>(send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(curLine)));
    const bool atLineEnd = (caretPos == curLineEnd);

    int left = int(send(SCI_GETMARGINLEFT));
    for (int i = 0; i < send(SCI_GETMARGINS); ++i) left += int(send(SCI_GETMARGINWIDTHN, i));
    if (x < left || x >= viewport()->width() || y + lineHeight <= 0 || y >= viewport()->height()) return;
    QPainter painter(viewport());
    painter.setClipRect(viewport()->rect().adjusted(left, 0, 0, 0));
    m_ghost.paint(painter,
                  viewport()->width(),
                  x,
                  y,
                  lineHeight,
                  atLineEnd,
                  m_prefs.fontFamily.isEmpty() ? QStringLiteral("Cascadia Mono") : m_prefs.fontFamily,
                  std::max(1, std::clamp(m_prefs.fontSizePt, 7, 48) + int(send(SCI_GETZOOM))),
                  m_palette);
}

void ScintillaEditorView::keyPressEvent(QKeyEvent* event) {
    if (!isImeComposing() && m_ghost.isActive()) {
        if (event->key()==Qt::Key_Right && event->modifiers()==Qt::ControlModifier) {
            const auto caret=send(SCI_GETCURRENTPOS);
            const auto text=m_ghost.text();
            const auto first=GraphemeUtils::sliceFirstGraphemes(text,1);
            if (m_ghost.matches(m_doc->viewVersion(),caret) && !first.isEmpty()) {
                setGhostSuggestion(first,m_doc->viewVersion(),caret);
                if (acceptGhostSuggestion()) {
                    if (text.size() > first.size())
                        setGhostSuggestion(text.mid(first.size()), m_doc->viewVersion(), send(SCI_GETCURRENTPOS));
                    event->accept();
                    return;
                }
            }
            clearGhostSuggestion();
        }
        if (event->key() == Qt::Key_Tab && event->modifiers() == Qt::NoModifier && acceptGhostSuggestion()) {
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
            clearGhostSuggestion();
            event->accept();
            return;
        }
    }
    if (!isImeComposing() &&
        ((event->key() == Qt::Key_Backspace && event->modifiers() == Qt::AltModifier) ||
         (event->key() == Qt::Key_Z && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier)))) {
        if (event->key() == Qt::Key_Backspace) m_doc->undo();
        else m_doc->redo();
        event->accept();
        return;
    }
    if (m_doc->isPaged() && event->modifiers()==Qt::ControlModifier &&
        (event->key()==Qt::Key_Home || event->key()==Qt::Key_End)) {
        const bool end=event->key()==Qt::Key_End;
        using Action=ScintillaDocument::PageAction;
        if (end ? m_doc->pageStart() + m_doc->byteLength() == m_doc->totalBytes() : !m_doc->pageStart()) {
            m_doc->cancelPageTask();
            send(SCI_GOTOPOS, end ? m_doc->byteLength() : 0);
            send(SCI_SCROLLCARET);
        } else {
            m_doc->navigate(end ? Action::Previous : Action::Jump, end ? m_doc->totalBytes() : 0);
        }
        event->accept();
        return;
    }
    ScintillaEditBase::keyPressEvent(event);
}

QVariant ScintillaEditorView::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (!m_doc || !m_doc->usesLongLineMode() ||
        (query != Qt::ImSurroundingText && query != Qt::ImCursorPosition &&
         query != Qt::ImAnchorPosition && query != Qt::ImCurrentSelection))
        return ScintillaEditBase::inputMethodQuery(query);

    // 原生查询会复制整个段落或从段首数到光标。文字与 UTF-16 坐标必须用同一个起点。
    constexpr int64_t contextBytes = 4096;
    const int64_t caret = send(SCI_GETCURRENTPOS);
    const int64_t anchor = send(SCI_GETANCHOR);
    const auto length = m_doc->byteLength();
    auto first = std::max<int64_t>(0, caret - contextBytes);
    auto last = std::min(length, caret + contextBytes);
    while (first < caret && (send(SCI_GETCHARAT, first) & 0xc0) == 0x80) ++first;
    while (last > caret && last < length && (send(SCI_GETCHARAT, last) & 0xc0) == 0x80) --last;
    if (query == Qt::ImSurroundingText)
        return QString::fromUtf8(m_doc->readRange(first, last - first));
    // 远端锚点截到同一段上下文的边界，保留方向，不把片段冒充完整选区。
    const auto visibleAnchor = std::clamp<int64_t>(anchor, first, last);
    if (query == Qt::ImCurrentSelection) {
        if (anchor != visibleAnchor) return {};
        return QString::fromUtf8(m_doc->readRange(std::min(caret, anchor), std::abs(caret - anchor)));
    }
    const auto pos = query == Qt::ImAnchorPosition ? visibleAnchor : caret;
    return static_cast<int>(send(SCI_COUNTCODEUNITS, first, pos));
}

void ScintillaEditorView::inputMethodEvent(QInputMethodEvent* event) {
    const bool hasPreedit = !event->preeditString().isEmpty();
    const bool hasCommit = !event->commitString().isEmpty();

    if (m_doc->isReadOnly() || m_doc->isBatchEditing()) {
        event->ignore();
        return;
    }
    m_doc->setActiveView(this);
    if (hasPreedit || hasCommit) {
        clearGhostSuggestion();
    }
    // Scintilla 逐字插入预编辑串，提交时还会逐字回退。保留每段位置变化，
    // 在本次输入事件返回前一次性通知查找、草稿、AI 和状态栏。
    {
        QScopedValueRollback<bool> processing(m_doc->m_processingImeEvent, true);
        ScintillaEditBase::inputMethodEvent(event);
    }
    if (!m_doc->m_processingImeEvent && m_doc->m_imeTextChanged) {
        m_doc->m_imeTextChanged = false;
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
            if (isLocalFileUrl(url)) {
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

} // namespace litetext
