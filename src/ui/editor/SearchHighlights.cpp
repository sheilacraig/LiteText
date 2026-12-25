#include "ScintillaEditorView.h"
#include "core/text/LiteralMatcher.h"
#include <algorithm>

namespace litetext {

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
    for (int row = 0; row * height < viewport()->height(); ++row) {
        const auto line = send(SCI_DOCLINEFROMVISIBLE, static_cast<uptr_t>(first + row));
        if (line < 0 || line >= m_doc->lineCount()) break;
        const auto lineStart = send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line));
        const auto lineEnd = send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line + 1));
        int64_t start = lineStart;
        int64_t end = lineEnd < 0 ? total : lineEnd;
        if (end - start > 1024) {
            // 超长行只读取水平可见区域，并为跨边界匹配保留余量。
            const auto y = std::min(row * height + height / 2, viewport()->height() - 1);
            start = send(SCI_POSITIONFROMPOINTCLOSE, static_cast<uptr_t>(textLeft + 1), y);
            end = send(SCI_POSITIONFROMPOINT, static_cast<uptr_t>(viewport()->width() - 1), y);
            if (start < 0 || end < start) continue;
            start = std::max<int64_t>(multiline ? scopeStart : lineStart, start - padding);
            end = std::min<int64_t>(multiline || lineEnd < 0 ? total : lineEnd, end + padding);
        } else if (multiline) {
            start -= padding;
            end += padding;
        }
        start = std::clamp(start, scopeStart, scopeEnd);
        end = std::clamp(end, start, scopeEnd);
        while (start > scopeStart && start < total && (send(SCI_GETCHARAT, start) & 0xc0) == 0x80) --start;
        while (end < scopeEnd && (send(SCI_GETCHARAT, end) & 0xc0) == 0x80) ++end;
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
    const auto version = m_doc->viewVersion();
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
            version != m_doc->viewVersion()) return;
        send(SCI_SETINDICATORCURRENT, kSearchMatchIndicator);
        send(SCI_INDICATORCLEARRANGE, 0, m_doc->byteLength());
        for (const auto& [start, end] : *matches) {
            send(SCI_INDICATORFILLRANGE, static_cast<uptr_t>(start), end - start);
        }
        refreshCurrentSearchMatch();
    });
}

} // namespace litetext
