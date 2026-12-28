#include "FindReplaceBar.h"
#include "app/IEditorHost.h"
#include "core/document/IPagedDocument.h"
#include "ui/editor/ScintillaDocument.h"
#include "core/document/IEditorView.h"
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <algorithm>

namespace litetext {

FindReplaceBar::MatchCacheKey FindReplaceBar::buildCacheKey() const {
    MatchCacheKey key;
    if (allTabs()) {
        QSet<uint64_t> seen;
        for (int i = 0; i < m_host->tabCount(); ++i) {
            auto* view = m_host->viewAt(i);
            auto* doc = view ? dynamic_cast<ScintillaDocument*>(view->document()) : nullptr;
            if (!doc || seen.contains(doc->docId())) continue;
            seen.insert(doc->docId());
            key.tabs.append({doc, doc->contentVersion(), doc->isUserReadOnly()});
        }
    } else if (m_view && m_view->document()) {
        key.docId = m_view->document()->docId();
        key.docVersion = m_view->document()->contentVersion();
    }
    key.query = m_findEdit->text();
    key.matchCase = m_caseCheck->isChecked();
    key.selectionOnly = m_selectionOnlyCheck->isChecked();
    key.scopeStart = m_scopeStart;
    key.scopeEnd = m_scopeEnd;
    return key;
}

void FindReplaceBar::invalidateCache() {
    if (m_tabBatch && !m_tabBatch->replacing) m_tabBatch.reset();
    if (m_stopCount) *m_stopCount=true;
    m_stopCount.reset();
    m_cacheValid = false;
    m_countingInBackground = false;
    m_cachedTotalMatches = -1;
    m_orchestrator.cancel();
    updateMatchLabels();
}

void FindReplaceBar::refreshMatchStatus() {
    if (isReplacing()) return;
    if (!m_view || !m_view->document()) {
        invalidateCache();
        updatePreviewLabel();
        return;
    }
    const auto key = buildCacheKey();
    if ((m_cacheValid || m_countingInBackground) && !(key == m_cacheKey)) invalidateCache();
    SearchOptions options;
    options.matchCase = key.matchCase;
    options.scope = {key.selectionOnly, m_scopeStart, m_scopeEnd};
    m_view->setSearchHighlights(isHidden() ? QString() : key.query, options);
    setStatusMessage(key.selectionOnly && m_scopeEnd <= m_scopeStart ? tr("请重新选择范围") : QString());
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::countMatchesAction() {
    if (isReplacing()) return;
    if (m_countingInBackground) {
        invalidateCache();
        updatePreviewLabel();
        return;
    }
    if (!m_view || queryText().isEmpty()) {
        setStatusMessage(tr("请输入查找文本"));
        return;
    }
    if (selectionOnly() && m_scopeEnd <= m_scopeStart) {
        setStatusMessage(tr("请重新选择范围"));
        return;
    }
    invalidateCache();
    setStatusMessage({});
    if (allTabs()) startTabBatch(false);
    else dispatchMatchCount();
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::dispatchMatchCount(bool replacing) {
    auto* doc = m_view ? m_view->document() : nullptr;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (m_tabBatch) {
        auto* target = m_cacheKey.tabs.at(m_tabBatch->index).doc.data();
        doc = target;
        searchable = target;
    }
    if (!doc || m_findEdit->text().isEmpty() || (isHidden() && !replacing)) {
        m_countingInBackground = false;
        return;
    }

    const MatchCacheKey key = m_tabBatch ? m_cacheKey : buildCacheKey();
    const int64_t totalLen = doc->byteLength();
    int64_t rangeStart = 0;
    int64_t rangeEnd = totalLen;
    if (key.selectionOnly) {
        rangeStart = std::clamp<int64_t>(m_scopeStart >= 0 ? m_scopeStart : 0, 0, totalLen);
        rangeEnd = std::clamp<int64_t>(m_scopeEnd >= 0 ? m_scopeEnd : 0, rangeStart, totalLen);
    }

    MatchCountRequest req;
    req.docId = doc->docId();
    req.docVersion = doc->contentVersion();
    req.scopeStartOffset = rangeStart;
    if (replacing) req.replacement = replaceText().toUtf8();
    req.query = key.query;
    req.matchCase = key.matchCase;
    if (!m_tabBatch) {
        const SelectionRange sel = doc->selection();
        req.currentSelStart = sel.startByte;
        req.currentSelEnd = sel.endByte;
        m_cacheKey = key;
        ++m_scanDispatchCount;
    }
    m_countingInBackground = !replacing;
    m_cacheValid = false;
    if (!replacing && doc->isPaged() && !key.selectionOnly) {
        const auto* paged = dynamic_cast<const IPagedDocument*>(doc);
        const auto file = paged ? paged->pagedSnapshot() : nullptr;
        auto stop=m_stopCount=std::make_shared<std::atomic<bool>>(false);
        auto count=std::make_shared<qint64>(-1);
        m_fileCounts.submit([file,stop,count,query=key.query,cs=key.matchCase] {
            if (file) *count=file->search(query.toUtf8(),0,true,cs,true,*stop).count;
        },[this,stop,count,key](bool ok) {
            if (*stop) return;
            if (m_tabBatch && !m_tabBatch->replacing) {
                completeTab(*count, ok && *count >= 0 ? QString() : tr("文件读取失败，无法完成统计"));
                return;
            }
            if (!(key==buildCacheKey())) return;
            m_countingInBackground=false;
            m_cacheValid=ok && *count>=0;
            m_cachedTotalMatches=*count;
            if (!m_cacheValid) setStatusMessage(tr("文件读取失败，无法完成统计"));
            updateMatchLabels();
            updatePreviewLabel();
        });
        return;
    }
    m_orchestrator.start(doc, searchable, std::move(req), rangeEnd, key.selectionOnly);
}

void FindReplaceBar::onAsyncCountFinished(const MatchCountResult& result) {
    if (m_tabBatch && !m_tabBatch->replacing) {
        if (result.cancelled && result.error.isEmpty()) {
            invalidateCache();
            updatePreviewLabel();
        } else {
            completeTab(result.totalMatches, result.error);
        }
        return;
    }
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!m_countingInBackground) return;
    if (result.cancelled) {
        invalidateCache();
        updatePreviewLabel();
        if (!result.error.isEmpty()) setStatusMessage(result.error);
        return;
    }
    if (!(m_cacheKey == buildCacheKey()) || !doc ||
        doc->docId() != result.docId || doc->contentVersion() != result.docVersion) return;
    m_countingInBackground = false;
    if (!result.error.isEmpty()) {
        invalidateCache();
        updatePreviewLabel();
        setStatusMessage(result.error);
        return;
    }
    m_cacheValid = true;
    m_cachedTotalMatches = result.totalMatches;
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::updateMatchLabels() {
    m_countBtn->setText(m_countingInBackground ? tr("取消计数")
        : m_cacheValid ? tr("计数：%1").arg(m_cachedTotalMatches) : tr("计数"));
}

void FindReplaceBar::updatePreviewLabel() {
    const bool paged=m_editor && m_editor->isPaged() && !selectionOnly() && !allTabs();
    if (!isReplacing()) m_replaceAllBtn->setText(allTabs() ? tr("替换全部标签页") : tr("全部替换"));
    if (m_replaceRow->isHidden() || m_findEdit->text().isEmpty()) {
        m_previewLabel->clear();
        return;
    }
    const QString scopeText = allTabs() ? tr("全部标签页") : selectionOnly() ? tr("选区内") : tr("全文");
    if (m_countingInBackground) {
        m_previewLabel->setText(tr("预览：正在后台统计%1匹配数...").arg(scopeText));
        return;
    }
    if (allTabs()) {
        m_previewLabel->setText(m_cacheValid
            ? tr("全部标签页共匹配 %1 处，替换时跳过只读页").arg(m_cachedTotalMatches)
            : tr("全部标签页 · 跳过只读页 · 各页可单独撤销"));
    } else if (!m_cacheValid) {
        m_previewLabel->setText(paged
            ? tr("预览：全文「%1」→「%2」（大文件全文替换，点击计数查看匹配数）")
                .arg(queryText().left(16), replaceText().left(16))
            : tr("预览：%1「%2」→「%3」（点击计数查看匹配数）")
                .arg(scopeText, queryText().left(16), replaceText().left(16)));
    } else if (m_cachedTotalMatches <= 0) {
        m_previewLabel->setText(tr("预览：%1无匹配项").arg(scopeText));
    } else {
        const QString src = m_findEdit->text().left(16);
        const QString dst = m_replaceEdit->text().left(16);
        m_previewLabel->setText(
            tr("预览：%1将替换 %2 处「%3」→「%4」")
                .arg(scopeText).arg(m_cachedTotalMatches).arg(src, dst));
    }
}

} // namespace litetext
