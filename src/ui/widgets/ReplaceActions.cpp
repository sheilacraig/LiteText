#include "FindReplaceBar.h"
#include "core/document/IEditorView.h"
#include "core/io/LargeFileOps.h"
#include "ui/editor/ScintillaDocument.h"
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <algorithm>

namespace litetext {

namespace {
constexpr int64_t kSyncReplaceMaxBytes = 256 * 1024;
} // namespace

void FindReplaceBar::setReplacing(bool active) {
    m_findEdit->setEnabled(!active);
    m_replaceEdit->setEnabled(!active);
    m_caseCheck->setEnabled(!active);
    m_selectionOnlyCheck->setEnabled(!active);
    m_prevBtn->setEnabled(!active);
    m_nextBtn->setEnabled(!active);
    m_countBtn->setEnabled(!active);
    m_replaceBtn->setEnabled(!active);
    m_replaceAllBtn->setEnabled(true);
    m_replaceAllBtn->setText(active ? tr("取消替换") : tr("全部替换"));
}

void FindReplaceBar::requestCancellation() {
    if (m_stopPagedReplace) {
        *m_stopPagedReplace = true;
        setStatusMessage(tr("正在取消替换…"));
        return;
    }
    m_orchestrator.requestCancellation();
}

void FindReplaceBar::cancelReplacement() {
    if (m_stopPagedReplace) {
        *m_stopPagedReplace = true;
        m_pagedProgressTimer.stop();
        m_stopPagedReplace.reset();
        m_pagedReplacePct.reset();
        setReplacing(false);
    }
    if (m_orchestrator.isReplacing()) m_orchestrator.cancel();
}

void FindReplaceBar::replaceOneAction() {
    onReplaceOneClicked();
}

void FindReplaceBar::replaceAllAction() {
    onReplaceAllClicked();
}

void FindReplaceBar::onReplaceOneClicked() {
    if (isReplacing()) return;
    if (!m_view || !m_view->document() || m_view->document()->isReadOnly()) return;
    auto* searchable = m_view->searchableDocument();
    if (!searchable || m_findEdit->text().isEmpty()) return;
    if (selectionOnly() && m_scopeEnd <= m_scopeStart) {
        m_lastReplacementCount = 0;
        m_previewLabel->clear();
        return setStatusMessage(tr("请重新选择范围"));
    }

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};

    QScopedValueRollback<bool> applying(m_editing, true);
    const ReplaceOneResult rep = searchable->replaceCurrentSelection(
        m_findEdit->text(), m_replaceEdit->text(), opts);

    if (rep.replaced && selectionOnly() && m_scopeEnd>=m_scopeStart)
        m_scopeEnd+=rep.insertedBytes-rep.matchedBytes;
    navigate(true);
    invalidateCache();
    refreshMatchStatus();
}

void FindReplaceBar::onReplaceAllClicked() {
    if (isReplacing()) {
        requestCancellation();
        return;
    }
    if (!m_view || !m_view->document() || m_view->document()->isReadOnly()) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (!searchable || m_findEdit->text().isEmpty()) return;
    if (selectionOnly() && m_scopeEnd <= m_scopeStart) {
        m_lastReplacementCount = 0;
        m_previewLabel->clear();
        return setStatusMessage(tr("请重新选择范围"));
    }

    if (m_editor && m_editor->isPaged() && !selectionOnly()) {
        const auto snapshot = m_editor->pagedSnapshot();
        if (!snapshot) return;
        const uint64_t expectedDocId = m_editor->docId();
        const uint64_t expectedVer = m_editor->contentVersion();
        const QString query = queryText();
        const QString repl = replaceText();
        const bool cs = matchCase();
        invalidateCache();
        m_lastReplacementCount = 0;
        auto stop = m_stopPagedReplace = std::make_shared<std::atomic<bool>>(false);
        auto pctAtomic = m_pagedReplacePct = std::make_shared<std::atomic<int>>(0);
        auto result = std::make_shared<LargeReplaceResult>();
        setReplacing(true);
        m_previewLabel->clear();
        setStatusMessage(tr("正在全文替换 0%"));
        m_pagedProgressTimer.start();
        m_pagedReplaceQueue.submit(
            [snapshot, query, repl, cs, stop, pctAtomic, result]() {
                *result = LargeFileOps::replaceAll(
                    *snapshot, query, repl, false, cs, {}, *stop,
                    [stop, pctAtomic](qint64 done, qint64 total) {
                        if (*stop || total <= 0) return;
                        const int pct = int(std::min<qint64>(99, done * 100 / total));
                        pctAtomic->store(pct, std::memory_order_relaxed);
                    });
            },
            [this, stop, result, expectedDocId, expectedVer](bool ok) {
                if (m_stopPagedReplace != stop) return;
                m_pagedProgressTimer.stop();
                m_stopPagedReplace.reset();
                m_pagedReplacePct.reset();
                setReplacing(false);
                if (*stop) {
                    setStatusMessage(tr("已取消替换，原文未修改"));
                    updatePreviewLabel();
                    return;
                }
                if (!ok || !result->error.isEmpty()) {
                    setStatusMessage(ok ? result->error : tr("大文件替换失败"));
                    updatePreviewLabel();
                    return;
                }
                if (!m_editor || m_editor->docId() != expectedDocId || m_editor->contentVersion() != expectedVer ||
                    m_editor->isReadOnly()) {
                    setStatusMessage(tr("文档已变化或只读，未应用替换"));
                    updatePreviewLabel();
                    return;
                }
                m_lastReplacementCount = result->replacedCount;
                if (result->replacedCount == 0) {
                    invalidateCache();
                    refreshMatchStatus();
                    setStatusMessage(tr("全文无匹配项"));
                    return;
                }
                QScopedValueRollback<bool> applying(m_editing, true);
                if (!m_editor->applyPagedFileEdit(std::move(result->patched))) {
                    setStatusMessage(tr("未能应用替换，请检查源文件状态"));
                    return;
                }
                invalidateCache();
                refreshMatchStatus();
                m_previewLabel->setText(tr("已完成：全文共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(m_lastReplacementCount));
            });
        return;
    }

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};

    const auto span = selectionOnly() ? (m_scopeEnd - m_scopeStart) : m_view->document()->byteLength();
    // 短选区也可能被扩展为超大正文，按每个字节均命中的上限判断。
    if (span > 64 * 1024 || span * replaceText().toUtf8().size() > kSyncReplaceMaxBytes ||
        m_view->document()->byteLength() > FileLimits::regularBytes - kSyncReplaceMaxBytes) {
        invalidateCache();
        m_lastReplacementCount = 0;
        m_previewLabel->clear();
        dispatchMatchCount(true);
        return;
    }
    QScopedValueRollback<bool> applying(m_editing, true);
    const ReplaceAllResult r = searchable->replaceAll(m_findEdit->text(), m_replaceEdit->text(), opts);
    m_lastReplacementCount = r.replacedCount;
    if (m_selectionOnlyCheck->isChecked()) {
        m_scopeStart = r.finalSelectionStart;
        m_scopeEnd = r.finalSelectionEnd;
    }
    invalidateCache();
    refreshMatchStatus();
    m_previewLabel->setText(tr("已完成：共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(r.replacedCount));
}

} // namespace litetext
