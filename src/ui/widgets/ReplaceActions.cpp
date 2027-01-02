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
    m_allTabsCheck->setEnabled(!active);
    m_prevBtn->setEnabled(!active);
    m_nextBtn->setEnabled(!active);
    m_countBtn->setEnabled(!active);
    m_replaceBtn->setEnabled(!active);
    m_replaceAllBtn->setEnabled(true);
    m_replaceAllBtn->setText(active ? tr("取消替换") : allTabs() ? tr("替换全部标签页") : tr("全部替换"));
    m_replaceAllBtn->setToolTip(active && allTabs() ? tr("取消后保留已完成标签页的修改，可逐页撤销") : QString());
}

void FindReplaceBar::requestCancellation() {
    if (replacingTabs()) m_tabBatch->cancelling = true;
    if (m_stopPagedReplace) {
        *m_stopPagedReplace = true;
        m_pagedProgressTimer.stop();
        setStatusMessage(tr("正在取消替换…"));
        return;
    }
    m_orchestrator.requestCancellation();
}

void FindReplaceBar::cancelReplacement() {
    if (replacingTabs()) m_tabBatch->cancelling = true;
    if (m_stopPagedReplace) {
        *m_stopPagedReplace = true;
        m_pagedProgressTimer.stop();
        m_stopPagedReplace.reset();
        m_pagedReplacePct.reset();
        setReplacing(false);
    }
    if (m_orchestrator.isReplacing()) m_orchestrator.cancel();
    if (replacingTabs()) finishTabBatch(tr("已取消替换"));
}

void FindReplaceBar::replaceOneAction() {
    onReplaceOneClicked();
}

void FindReplaceBar::replaceAllAction() {
    onReplaceAllClicked();
}

void FindReplaceBar::onReplaceOneClicked() {
    if (isReplacing()) return;
    if (!m_view || !m_view->document()) return;
    if (m_view->document()->isReadOnly()) {
        if (allTabs()) navigate(true, true);
        else setStatusMessage(tr("当前文档只读，无法替换"));
        return;
    }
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

    if (rep.replaced) {
        if (selectionOnly() && m_scopeEnd >= m_scopeStart)
            m_scopeEnd += rep.insertedBytes - rep.matchedBytes;
        invalidateCache();
        refreshMatchStatus();
    }
    navigate(true, true);
}

void FindReplaceBar::replacePaged(ScintillaDocument* doc) {
    const auto snapshot = doc->pagedSnapshot();
    if (!snapshot) {
        if (replacingTabs()) completeTab(0, tr("无法读取文档"));
        else setStatusMessage(tr("无法读取文档"));
        return;
    }
    const auto expectedVer = doc->contentVersion();
    const QString query = queryText();
    const QString repl = replaceText();
    const bool cs = matchCase();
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
        [this, stop, result, target = QPointer(doc), expectedVer](bool ok) {
            if (m_stopPagedReplace != stop) return;
            m_pagedProgressTimer.stop();
            m_stopPagedReplace.reset();
            m_pagedReplacePct.reset();
            QString error;
            if (*stop) error = tr("已取消替换，原文未修改");
            else if (!ok || !result->error.isEmpty()) error = ok ? result->error : tr("大文件替换失败");
            else if (!target || target->contentVersion() != expectedVer || target->isReadOnly())
                error = tr("文档已变化或只读，未应用替换");
            else if (result->replacedCount > 0) {
                QScopedValueRollback<bool> applying(m_editing, true);
                if (!result->appliedInMemory || !result->patched.unchanged() ||
                    !target->applyPagedFileEdit(std::move(result->patched)))
                    error = tr("未能应用替换，请检查源文件状态");
            }
            if (replacingTabs()) return completeTab(result->replacedCount, error);
            setReplacing(false);
            invalidateCache();
            refreshMatchStatus();
            if (!error.isEmpty()) return setStatusMessage(error);
            m_lastReplacementCount = result->replacedCount;
            if (!m_lastReplacementCount) return setStatusMessage(tr("全文无匹配项"));
            m_previewLabel->setText(tr("已完成：全文共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(m_lastReplacementCount));
        });
}

void FindReplaceBar::onReplaceAllClicked() {
    if (isReplacing()) {
        requestCancellation();
        return;
    }
    if (!m_view || !m_view->document() || queryText().isEmpty()) return;
    if (allTabs()) return startTabBatch(true);
    if (m_view->document()->isReadOnly()) return setStatusMessage(tr("当前文档只读，无法替换"));
    auto* searchable = m_view->searchableDocument();
    if (!searchable) return;
    if (selectionOnly() && m_scopeEnd <= m_scopeStart) {
        m_lastReplacementCount = 0;
        m_previewLabel->clear();
        return setStatusMessage(tr("请重新选择范围"));
    }

    if (m_editor && m_editor->isPaged() && !selectionOnly()) {
        invalidateCache();
        m_lastReplacementCount = 0;
        return replacePaged(m_editor);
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
    if (r.replacedCount == 0) {
        m_previewLabel->clear();
        setStatusMessage(tr("无匹配项"));
    } else {
        m_previewLabel->setText(tr("已完成：共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(r.replacedCount));
    }
}

} // namespace litetext
