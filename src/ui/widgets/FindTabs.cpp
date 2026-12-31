#include "FindReplaceBar.h"
#include "app/IEditorHost.h"
#include "core/text/LiteralMatcher.h"
#include "ui/editor/ScintillaDocument.h"
#include <QElapsedTimer>
#include <QLabel>

namespace litetext {

void FindReplaceBar::onTabsChanged() {
    if (!allTabs() && !m_tabBatch) return;
    cancelTabSearch();
    if (replacingTabs()) {
        cancelReplacement();
        return;
    }
    invalidateCache();
    if (!isHidden()) refreshMatchStatus();
}

void FindReplaceBar::cancelTabSearch() {
    if (m_stopTabSearch) *m_stopTabSearch = true;
    m_stopTabSearch.reset();
}

void FindReplaceBar::navigateTabs(bool forward, bool writableOnly, int step, int64_t resume) {
    const int first = m_host->currentTabIndex();
    const int n = m_host->tabCount();
    if (first < 0 || n == 0 || !m_editor) return;
    const auto needle = queryText().toUtf8();
    const bool cs = matchCase();
    QElapsedTimer slice;
    slice.start();
    // 先查光标之后（或之前）的部分。直到其它标签均未命中，才允许从本页边界重新查找。
    for (; step <= n; ++step) {
        const int index = (first + (forward ? step : -step) + n) % n;
        auto* view = m_host->viewAt(index);
        auto* doc = view ? dynamic_cast<ScintillaDocument*>(view->document()) : nullptr;
        if (!doc || (writableOnly && doc->isReadOnly())) continue;
        const auto limit = forward ? doc->totalBytes() : 0;
        const auto boundary = forward ? 0 : doc->totalBytes();
        auto origin = boundary;
        if (index == first) {
            const auto sel = doc->selectionGeometry();
            const auto cursor = doc->pageStart() + (forward ? sel.endByte : sel.startByte);
            if (step == 0) origin = cursor;
            else if (cursor == boundary) break;
        }
        if (origin == limit) continue;
        constexpr int64_t block = 256 * 1024;
        if (doc->isPaged() || std::abs(limit - origin) > block) {
            // 常规文档只在界面线程复制一块。按命中起点划分区间，向右多读以覆盖跨块的折叠字符。
            const auto cursor = resume < 0 ? origin : resume;
            const auto begin = forward ? cursor : std::max<int64_t>(0, cursor - block);
            const auto end = forward ? std::min<int64_t>(limit, cursor + block) : cursor;
            const auto next = forward ? end : begin;
            const bool paged = doc->isPaged();
            const auto file = paged ? doc->pagedSnapshot() : nullptr;
            QByteArray bytes;
            if (!paged) {
                const auto overlap = cs ? needle.size() : needle.size() * 12 + 4;
                const auto length = std::min<int64_t>(std::max(origin, limit), end + overlap) - begin;
                try {
                    bytes = doc->readRange(begin, length);
                } catch (const std::bad_alloc&) {
                    return setStatusMessage(tr("内存不足，已停止查找"));
                }
                if (bytes.size() != length) return setStatusMessage(tr("文档读取失败，已停止查找"));
            }
            const auto version = doc->contentVersion();
            auto stop = m_stopTabSearch = std::make_shared<std::atomic<bool>>(false);
            auto hit = std::make_shared<PagedFile::Match>();
            if (resume < 0) setStatusMessage(tr("正在查找 %1…").arg(doc->displayName()));
            m_tabSearchQueue.submit([=] {
                if (*stop) return;
                if (paged) {
                    if (file) *hit = file->search(needle, origin, forward, cs, false, *stop, false);
                    else hit->count = -1;
                    return;
                }
                qsizetype skip = 0;
                while (skip < bytes.size() && (bytes.at(skip) & 0xc0) == 0x80) ++skip;
                scanLiteralMatches(QByteArrayView(bytes).sliced(skip), needle, cs, [&](int64_t a, int64_t b) {
                    if (begin + skip + a >= end) return false;
                    hit->start = begin + skip + a;
                    hit->end = begin + skip + b;
                    return !forward;
                }, stop.get(), !forward);
            }, [this, stop, hit, target = QPointer(doc), version, index, step, forward, writableOnly,
                paged, next, limit, origin](bool ok) {
                if (*stop) return;
                m_stopTabSearch.reset();
                auto* view = m_host->viewAt(index);
                if (!target || !view || view->document() != target.data() || target->contentVersion() != version)
                    return setStatusMessage(tr("标签页已变化，请重新查找"));
                if (!ok || hit->count < 0) return setStatusMessage(tr("文件读取失败，无法完成查找"));
                if (!paged && step == 0) {
                    const auto sel = target->selectionGeometry();
                    if ((forward ? sel.endByte : sel.startByte) != origin)
                        return setStatusMessage(tr("光标已移动，请重新查找"));
                }
                if (!(writableOnly && target->isReadOnly())) {
                    if (hit->start >= 0) return showTabMatch(index, hit->start, hit->end);
                    if (!paged && next != limit) return navigateTabs(forward, writableOnly, step, next);
                }
                navigateTabs(forward, writableOnly, step + 1);
            });
            return;
        }
        const auto hit = doc->findInRange(needle, cs, origin, limit);
        if (hit.found) return showTabMatch(index, hit.matchStart, hit.matchEnd);
        if (slice.elapsed() >= 8 && step < n) {
            auto stop = m_stopTabSearch = std::make_shared<std::atomic<bool>>(false);
            QTimer::singleShot(0, this, [this, stop, forward, writableOnly, step] {
                if (*stop) return;
                m_stopTabSearch.reset();
                navigateTabs(forward, writableOnly, step + 1);
            });
            return;
        }
    }
    m_view->setCurrentSearchMatch(-1, -1);
    setStatusMessage(writableOnly ? tr("未找到可替换的匹配文本") : tr("全部标签页均未找到匹配文本"));
}

void FindReplaceBar::showTabMatch(int index, int64_t start, int64_t end) {
    if (index != m_host->currentTabIndex()) m_host->setCurrentTabIndex(index);
    if (!m_editor || !m_view) return;
    setStatusMessage({});
    const auto offset = m_editor->pageStart();
    if (m_editor->isPaged() && (start < offset || end > offset + m_editor->byteLength())) {
        if (m_editor->isPagedSaving()) {
            setStatusMessage(tr("%1 正在保存，无法切换分段").arg(m_editor->displayName()));
            return;
        }
        m_editor->navigate(ScintillaDocument::PageAction::NextMatch, start, {}, true, 0, {start, end});
        return;
    }
    m_view->setByteSelection(start - offset, end - offset);
    m_view->setCurrentSearchMatch(start - offset, end - offset);
}

void FindReplaceBar::startTabBatch(bool replacing) {
    if (!replacing && isHidden()) return;
    if (replacing) {
        cancelTabSearch();
        if (m_editor) m_editor->cancelFileSearch();
        invalidateCache();
        m_lastReplacementCount = 0;
        m_previewLabel->clear();
        setReplacing(true);
    }
    m_cacheKey = buildCacheKey();
    ++m_scanDispatchCount;
    m_tabBatch = TabBatch{replacing};
    m_countingInBackground = !replacing;
    advanceTabBatch();
}

// 每次只为一个标签页构建快照，提交后再处理下一页。批量操作不切换活动标签。
void FindReplaceBar::advanceTabBatch() {
    auto& batch = *m_tabBatch;
    while (batch.index < m_cacheKey.tabs.size()) {
        const auto& target = m_cacheKey.tabs.at(batch.index);
        auto* doc = target.doc.data();
        if (!doc || target.version != doc->contentVersion())
            return finishTabBatch(tr("文档已变化，操作已停止"));
        if (batch.replacing && doc->isPagedSaving())
            return finishTabBatch(tr("%1：正在保存，操作已停止").arg(doc->displayName()));
        if (batch.replacing && (target.readOnly || doc->isReadOnly())) {
            ++batch.skipped;
            ++batch.index;
            continue;
        }
        if (batch.replacing && doc->isPaged()) return replacePaged(doc);
        return dispatchMatchCount(batch.replacing);
    }
    finishTabBatch();
}

void FindReplaceBar::completeTab(int64_t count, const QString& error) {
    auto& batch = *m_tabBatch;
    const auto& target = m_cacheKey.tabs.at(batch.index);
    if (batch.cancelling) return finishTabBatch(tr("已取消替换"));
    if (!error.isEmpty()) {
        const auto name = target.doc ? target.doc->displayName() : tr("已关闭的标签页");
        return finishTabBatch(tr("%1：%2").arg(name, error));
    }
    batch.matches += count;
    if (count > 0) ++batch.changed;
    ++batch.index;
    advanceTabBatch();
}

void FindReplaceBar::finishTabBatch(const QString& error) {
    const auto batch = *m_tabBatch;
    m_tabBatch.reset();
    if (!batch.replacing) {
        m_countingInBackground = false;
        m_cacheValid = error.isEmpty() && m_cacheKey == buildCacheKey();
        m_cachedTotalMatches = m_cacheValid ? batch.matches : -1;
        updateMatchLabels();
        updatePreviewLabel();
        if (!error.isEmpty()) setStatusMessage(error);
        return;
    }
    m_lastReplacementCount = batch.matches;
    setReplacing(false);
    invalidateCache();
    if (!isHidden()) refreshMatchStatus();
    auto summary = tr("已在 %1 个标签页替换 %2 处").arg(batch.changed).arg(batch.matches);
    if (batch.skipped) summary += tr("，跳过 %1 个只读标签页").arg(batch.skipped);
    if (batch.changed) summary += tr("（各页可按 Ctrl+Z 撤销）");
    if (!error.isEmpty()) summary = tr("%1。%2").arg(error, summary);
    setStatusMessage(summary);
    // 切换或关闭标签会刷新查找栏，已提交的修改仍需提示用户。
    if (!error.isEmpty() && batch.changed) emit tabReplacementInterrupted(summary);
}

} // namespace litetext
