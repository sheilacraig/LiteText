#include "ScintillaDocument.h"
#include "ScintillaEditBase.h"
#include "ScintillaQt.h"
#include <algorithm>

namespace litetext {

bool ScintillaDocument::resolveSearchRange(const SearchScope& scope, int64_t& outStart, int64_t& outEnd) const {
    const int64_t totalLen = byteLength();
    outStart = 0;
    outEnd = totalLen;
    if (scope.selectionOnly) {
        outStart = (scope.startByte >= 0) ? scope.startByte : static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
        outEnd = (scope.endByte >= 0) ? scope.endByte : static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
        outStart = std::clamp<int64_t>(outStart, 0, totalLen);
        outEnd = std::clamp<int64_t>(outEnd, outStart, totalLen);
    }
    return outEnd > outStart;
}

FindResult ScintillaDocument::countMatches(const QString& query, const SearchOptions& options) const {
    FindResult res;
    if (!m_view || query.isEmpty()) return res;

    int64_t rangeStart = 0;
    int64_t rangeEnd = 0;
    if (!resolveSearchRange(options.scope, rangeStart, rangeEnd)) return res;

    const QByteArray needle = query.toUtf8();
    const int64_t curSelStart = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    const int64_t curSelEnd = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));

    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);
    int64_t pos = rangeStart;
    while (pos < rangeEnd) {
        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(pos));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(rangeEnd));
        const int64_t hit = static_cast<int64_t>(
            m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                         reinterpret_cast<sptr_t>(needle.constData())));
        if (hit < 0) break;
        const int64_t hitEnd = static_cast<int64_t>(m_view->send(SCI_GETTARGETEND));
        ++res.totalMatches;
        if (!res.found) {
            res.found = true;
            res.matchStart = hit;
            res.matchEnd = hitEnd;
        }
        if (hit == curSelStart && hitEnd == curSelEnd) {
            res.currentIndex = res.totalMatches;
        }
        pos = std::max(hitEnd, hit + 1);
    }
    return res;
}

FindResult ScintillaDocument::findInRange(const QByteArray& needle, bool matchCase, int64_t from, int64_t to) const {
    FindResult res;
    if (!m_view || needle.isEmpty() || from == to) return res;
    m_view->send(SCI_SETSEARCHFLAGS, matchCase ? SCFIND_MATCHCASE : 0);
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(from));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(to));
    const auto hit = m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                                  reinterpret_cast<sptr_t>(needle.constData()));
    if (hit >= 0) {
        res.found = true;
        res.matchStart = hit;
        res.matchEnd = m_view->send(SCI_GETTARGETEND);
    }
    return res;
}

FindResult ScintillaDocument::findNext(const QString& query, bool forward, const SearchOptions& options) {
    FindResult res;
    if (!m_view || query.isEmpty()) return res;

    int64_t rangeStart = 0;
    int64_t rangeEnd = 0;
    if (!resolveSearchRange(options.scope, rangeStart, rangeEnd)) return res;

    const QByteArray needle = query.toUtf8();
    const int64_t selStart = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    const int64_t selEnd = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));

    const auto boundary = forward ? rangeStart : rangeEnd;
    const auto limit = forward ? rangeEnd : rangeStart;
    auto origin = forward ? selEnd : selStart;
    if (origin < rangeStart || origin > rangeEnd) origin = boundary;
    res = findInRange(needle, options.matchCase, origin, limit);
    if (!res.found && origin != boundary)
        res = findInRange(needle, options.matchCase, boundary, limit);
    if (res.found) setByteSelection(res.matchStart, res.matchEnd);
    return res;
}

ReplaceOneResult ScintillaDocument::replaceCurrentSelection(const QString& query,
                                                            const QString& replacement,
                                                            const SearchOptions& options) {
    ReplaceOneResult res;
    if (!m_view || isReadOnly() || query.isEmpty()) return res;

    const int64_t selStart = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    const int64_t selEnd = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
    if (selEnd <= selStart) return res;

    // Enforce locked selection-only boundary so moving caret outside scope can NEVER replace outside text!
    if (options.scope.selectionOnly) {
        int64_t rangeStart = 0;
        int64_t rangeEnd = 0;
        if (!resolveSearchRange(options.scope, rangeStart, rangeEnd)) return res;
        if (selStart < rangeStart || selEnd > rangeEnd) return res;
    }

    // Match via Scintilla's own Unicode case-folding engine so K (3 bytes) matches k (1 byte) identically to findNext!
    const QByteArray needle = query.toUtf8();
    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(selStart));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(selEnd));
    const int64_t hit = static_cast<int64_t>(
        m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                     reinterpret_cast<sptr_t>(needle.constData())));
    const int64_t hitEnd = (hit >= 0) ? static_cast<int64_t>(m_view->send(SCI_GETTARGETEND)) : -1;
    if (hit != selStart || hitEnd != selEnd) {
        return res;
    }

    const QByteArray replUtf8 = replacement.toUtf8();
    emit beforeContentMutated();
    beginUndoAction();
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(selStart));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(selEnd));
    m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(replUtf8.size()),
                 reinterpret_cast<sptr_t>(replUtf8.constData()));
    m_view->send(SCI_SETSEL, static_cast<uptr_t>(selStart),
                 static_cast<sptr_t>(selStart + replUtf8.size()));
    endUndoAction();

    res.replaced = true;
    res.matchedBytes = selEnd - selStart;
    res.insertedBytes = replUtf8.size();
    return res;
}

bool ScintillaDocument::beginReplacement(uint64_t expectedVersion) {
    if (!m_view || m_batchEditing || isReadOnly() || m_contentVersion != expectedVersion) return false;
    // 与输入法共用 Scintilla 的临时编辑机制，不能嵌套尚未结束的组词。
    auto* native = static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    if (!native || native->TentativeActive()) return false;
    emit beforeContentMutated();
    beginMarkBatch();
    m_replacing = m_batchEditing = true;
    m_hasReplacement = false;
    m_previousView = m_view;
    m_previousAnchor = m_view->send(SCI_GETANCHOR);
    m_previousCaret = m_view->send(SCI_GETCURRENTPOS);
    m_view->send(SCI_SETREADONLY, 1);
    return true;
}

bool ScintillaDocument::applyReplacementBlock(int64_t start, int64_t end, const QByteArray& text) {
    if (!m_replacing || !m_view || start < 0 || start >= end || end > byteLength()) return false;
    if (!m_hasReplacement) {
        // 到首次写入才开始临时编辑，避免零写入取消时截断已有的重做记录。
        auto* native = static_cast<Scintilla::Internal::Document*>(
            reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
        if (!native || native->TentativeActive()) return false;
        native->TentativeStart();
        beginUndoAction();
    }
    m_view->send(SCI_SETREADONLY, 0);
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(start));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(end));
    const auto size = m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(text.size()),
                                   reinterpret_cast<sptr_t>(text.constData()));
    if (!m_longLineMode) refreshLongLineMode(start, text.size());
    m_view->send(SCI_SETREADONLY, 1);
    m_hasReplacement = true;
    return size == text.size();
}

bool ScintillaDocument::rollbackReplacementSlice() {
    if (!m_replacing || !m_hasReplacement || !m_view) return true;
    auto* native = static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    const int first = native->UndoTentative();
    const int current = native->UndoCurrent();
    // 每块通常包含一次删除和一次插入。最后一小段交给 finishReplacement 统一恢复选区。
    constexpr int actionsPerSlice = 8;
    if (first < 0 || current - first <= actionsPerSlice) return true;
    m_view->send(SCI_SETREADONLY, 0);
    native->SetUndoTentative(current - actionsPerSlice);
    native->TentativeUndo();
    // 每个时间片结束前恢复原边界，切换标签或退出仍可直接完成剩余回滚。
    native->SetUndoTentative(first);
    m_view->send(SCI_SETREADONLY, 1);
    return false;
}

void ScintillaDocument::finishReplacement(bool commit, const SearchScope& scope) {
    finishTextChange(commit,scope,nullptr);
}

void ScintillaDocument::finishTextChange(bool commit, const SearchScope& scope, const EncodingInfo* format) {
    if (!m_view || !m_replacing) return;
    m_view->send(SCI_SETREADONLY, 0);
    // 格式容器动作不产生正文插删通知，先记录正文结束的撤销编号。
    if (commit) finishMarkBatch(true);
    if (m_hasReplacement) {
        if (commit && format) recordFormat(*format);
        if (commit && m_pages) m_pages->redo.clear();
        endUndoAction();
        auto* native = static_cast<Scintilla::Internal::Document*>(
            reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
        auto* targetView = m_previousView ? m_previousView.data() : m_view.data();
        if (!commit) {
            // 普通撤销会把已取消的半批修改留在重做栈中。
            native->TentativeUndo();
            targetView->send(SCI_SETSEL, static_cast<uptr_t>(m_previousAnchor), m_previousCaret);
        } else {
            native->TentativeCommit();
            ++m_contentVersion;
            if (scope.selectionOnly) {
                targetView->send(SCI_SETSEL, static_cast<uptr_t>(scope.startByte), scope.endByte);
            } else if (targetView->send(SCI_GETSELECTIONS) > 1 || targetView->send(SCI_SELECTIONISRECTANGLE)) {
                const auto caret = targetView->send(SCI_GETCURRENTPOS);
                targetView->send(SCI_SETSEL, static_cast<uptr_t>(caret), static_cast<sptr_t>(caret));
            }
        }
    }
    m_previousView.clear();
    if (!commit) finishMarkBatch(false);
    refreshLongLineMode();
    m_replacing = m_batchEditing = false;
    if (m_markDirty) m_markTimer.start(0);
    emit stateChanged();
    emit selectionChanged();
}

ReplaceAllResult ScintillaDocument::replaceAll(const QString& query, const QString& replacement,
                                               const SearchOptions& options) {
    ReplaceAllResult res;
    if (!m_view || isReadOnly() || query.isEmpty()) return res;

    int64_t rangeStart = 0;
    int64_t rangeEnd = 0;
    const bool validRange = resolveSearchRange(options.scope, rangeStart, rangeEnd);
    res.finalSelectionStart = rangeStart;
    res.finalSelectionEnd = rangeEnd;
    if (!validRange) return res;

    const QByteArray needle = query.toUtf8();
    const QByteArray repl = replacement.toUtf8();

    emit beforeContentMutated();
    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);

    m_batchEditing = true;
    bool undoStarted = false;
    int64_t pos = rangeStart;

    while (pos < rangeEnd) {
        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(pos));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(rangeEnd));
        const int64_t hit = static_cast<int64_t>(
            m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                         reinterpret_cast<sptr_t>(needle.constData())));
        if (hit < 0) break;

        const int64_t hitEnd = static_cast<int64_t>(m_view->send(SCI_GETTARGETEND));
        // Guard against any match crossing past rangeEnd
        if (hitEnd > rangeEnd) break;

        if (!undoStarted) {
            beginMarkBatch();
            beginUndoAction();
            undoStarted = true;
        }

        const int64_t actualMatchBytes = hitEnd - hit;
        const int64_t actualDelta = static_cast<int64_t>(repl.size()) - actualMatchBytes;

        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(hit));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(hitEnd));
        m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(repl.size()),
                     reinterpret_cast<sptr_t>(repl.constData()));

        ++res.replacedCount;
        // CRITICAL: adjust rangeEnd by actual replaced byte delta (e.g., K [3B] -> x [1B] shrinks scope by -2B!)
        rangeEnd += actualDelta;
        pos = hit + repl.size();
        if (repl.isEmpty() && actualMatchBytes == 0) ++pos;
    }

    if (undoStarted) {
        finishMarkBatch(true);
        endUndoAction();
        if (m_pages) m_pages->redo.clear();
        ++m_contentVersion;
    }

    res.finalSelectionStart = rangeStart;
    res.finalSelectionEnd = rangeEnd;

    refreshLongLineMode();
    if (undoStarted) {
        if (options.scope.selectionOnly) {
            m_view->send(SCI_SETSEL, static_cast<uptr_t>(rangeStart), static_cast<sptr_t>(rangeEnd));
        } else if (m_view->send(SCI_GETSELECTIONS) > 1 || m_view->send(SCI_SELECTIONISRECTANGLE)) {
            const auto caret = m_view->send(SCI_GETCURRENTPOS);
            m_view->send(SCI_SETSEL, static_cast<uptr_t>(caret), static_cast<sptr_t>(caret));
        }
    }

    m_batchEditing = false;
    if (undoStarted) {
        emit stateChanged();
        emit selectionChanged();
    }
    return res;
}

} // namespace litetext
