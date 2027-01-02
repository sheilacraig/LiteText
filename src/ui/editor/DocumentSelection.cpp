#include "ScintillaDocument.h"
#include "ScintillaEditBase.h"
#include "core/text/GraphemeUtils.h"
#include <QElapsedTimer>
#include <algorithm>

namespace litetext {

SelectionRange ScintillaDocument::selectionGeometry() const {
    SelectionRange sel;
    if (!m_view) return sel;
    sel.startByte = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    sel.endByte = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
    sel.caretByte = static_cast<int64_t>(m_view->send(SCI_GETCURRENTPOS));
    sel.line = static_cast<int64_t>(m_view->send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(sel.caretByte)));
    return sel;
}

SelectionRange ScintillaDocument::selection() const {
    auto sel = selectionGeometry();
    if (!m_view) return sel;
    const bool sameGeometry = sel.startByte == m_metricsCache.startByte &&
        sel.endByte == m_metricsCache.endByte && sel.caretByte == m_metricsCache.caretByte;
    if (m_metricsCacheVersion == viewVersion() && sameGeometry) return m_metricsCache;

    constexpr int64_t syncLimit = 64 * 1024;
    const auto lineStart = static_cast<int64_t>(m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(sel.line)));
    const auto lineEnd = static_cast<int64_t>(m_view->send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(sel.line)));
    const auto prefixBytes = std::max<int64_t>(0, sel.caretByte - lineStart);
    int64_t lookaheadEnd = sel.caretByte;
    if (sel.caretByte < lineEnd) {
        lookaheadEnd = sel.caretByte + 1;
        while (lookaheadEnd < lineEnd &&
               (m_view->send(SCI_GETCHARAT, static_cast<uptr_t>(lookaheadEnd)) & 0xc0) == 0x80)
            ++lookaheadEnd;
    }
    const QByteArray lookahead = lookaheadEnd > sel.caretByte
        ? readRange(sel.caretByte, lookaheadEnd - sel.caretByte) : QByteArray{};
    if (prefixBytes <= syncLimit) {
        sel.graphemeColumn = lookahead.isEmpty()
            ? GraphemeUtils::countGraphemes(readRange(lineStart, prefixBytes))
            : GraphemeUtils::utf8OffsetToGraphemeColumn(readRange(lineStart, lookaheadEnd - lineStart), prefixBytes);
    } else {
        sel.graphemeColumn = -1;
    }
    sel.selectedGraphemes = sel.selectedBytes() <= syncLimit
        ? GraphemeUtils::countGraphemes(readRange(sel.startByte, sel.selectedBytes())) : -1;
    m_metricsCacheVersion = viewVersion();
    m_metricsCache = sel;

    auto* self = const_cast<ScintillaDocument*>(this);
    if (m_metricsCancel) m_metricsCancel->store(true, std::memory_order_relaxed);
    self->m_metricsWanted.reset();
    self->m_metricsTimer.stop();
    if (sel.graphemeColumn < 0 || sel.selectedGraphemes < 0) {
        auto request = std::make_shared<MetricsRequest>();
        request->version = viewVersion();
        request->selection = sel;
        request->lineStart = lineStart;
        request->columnLookahead = lookahead;
        self->m_metricsWanted = std::move(request);
        if (!m_metricsRunning) self->m_metricsTimer.start(0);
    }
    return sel;
}

bool ScintillaDocument::metricsAreCurrent(const MetricsRequest& request) const {
    if (!m_view || request.version != viewVersion()) return false;
    const auto current = selectionGeometry();
    return current.startByte == request.selection.startByte && current.endByte == request.selection.endByte &&
        current.caretByte == request.selection.caretByte;
}

void ScintillaDocument::advanceMetricsSnapshot() try {
    if (m_metricsRunning || !m_metricsWanted) return;
    auto request = m_metricsWanted;
    if (!metricsAreCurrent(*request)) {
        m_metricsWanted.reset();
        return;
    }
    QElapsedTimer slice;
    slice.start();
    const auto copyRange = [&](QByteArray& bytes, int64_t start, int64_t end) {
        // 长行快照按最终长度预留，避免扩容时在界面线程重复搬移已复制的前缀。
        if (bytes.isEmpty()) bytes.reserve(end - start);
        while (start + bytes.size() < end && slice.elapsed() < 3) {
            const auto length = std::min<int64_t>(256 * 1024, end - start - bytes.size());
            const auto chunk = readRange(start + bytes.size(), length);
            if (chunk.size() != length) return false;
            bytes.append(chunk);
        }
        return true;
    };
    const auto& sel = request->selection;
    const bool shared=sel.selectedGraphemes<0 && sel.graphemeColumn<0 &&
        request->columnLookahead.isEmpty() && request->lineStart==sel.startByte && sel.caretByte==sel.endByte;
    if ((sel.selectedGraphemes < 0 && !copyRange(request->selectedBytes, sel.startByte, sel.endByte)) ||
        (!shared && sel.graphemeColumn < 0 && !copyRange(request->columnBytes, request->lineStart, sel.caretByte))) {
        m_metricsWanted.reset();
        return;
    }
    if ((sel.selectedGraphemes < 0 && request->selectedBytes.size() < sel.selectedBytes()) ||
        (!shared && sel.graphemeColumn < 0 && request->columnBytes.size() < sel.caretByte - request->lineStart)) {
        m_metricsTimer.start(0);
        return;
    }
    m_metricsWanted.reset();
    m_metricsRunning = true;
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_metricsCancel = cancelled;
    auto result = std::make_shared<SelectionRange>(sel);
    m_metricsTasks.submit([request, cancelled, result, shared]() {
        if (result->selectedGraphemes < 0) result->selectedGraphemes = GraphemeUtils::countGraphemes(request->selectedBytes, *cancelled);
        if (shared) result->graphemeColumn=result->selectedGraphemes;
        else if (result->graphemeColumn < 0) {
            if (request->columnLookahead.isEmpty()) {
                result->graphemeColumn = GraphemeUtils::countGraphemes(request->columnBytes, *cancelled);
            } else {
                const auto total = GraphemeUtils::countGraphemes(request->columnBytes + request->columnLookahead, *cancelled);
                result->graphemeColumn = total < 0 ? -1 : std::max<int64_t>(0, total - 1);
            }
        }
    }, [this, request, cancelled, result](bool ok) {
        m_metricsRunning = false;
        if (ok && !cancelled->load(std::memory_order_relaxed) && metricsAreCurrent(*request)) {
            m_metricsCacheVersion = request->version;
            m_metricsCache = *result;
            emit selectionChanged();
        }
        if (m_metricsWanted) m_metricsTimer.start(0);
    });
} catch (const std::bad_alloc&) {
    m_metricsWanted.reset();
    m_metricsRunning=false;
    emit pageStatus(tr("内存不足，暂时无法统计选区字数和列号。"));
}

} // namespace litetext
