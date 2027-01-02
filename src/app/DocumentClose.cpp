#include "DocumentManager.h"
#include <QPointer>

namespace litetext {

bool DocumentManager::closeTab(int index, bool interactive, bool draftAutoSaveActive) {
    auto* view = m_host ? m_host->viewAt(index) : nullptr;
    if (!view || !view->document()) return false;

    const auto* doc = view->document();
    const auto closedDocId = doc->docId();
    PendingClose pending{closedDocId, interactive};
    if (savingDocument(closedDocId)) {
        pending.waitingForExistingSave = true;
        m_closeAfterSave = pending;
        return false;
    }

    const bool draft = doc->isUntitled() && draftAutoSaveActive;
    if (interactive && (doc->isUntitled() ? doc->byteLength() > 0 : doc->isModified())) {
        const auto version = doc->contentVersion();
        QPointer<DocumentManager> self(this);
        const auto choice = interaction(true)->askSaveBeforeClose(doc->displayName(), draft);
        if (!self) return false;
        if (choice == SavePromptChoice::Cancel) return false;

        // 确认框内可能完成其他标签的异步保存和关闭，原来的下标与指针都可能失效。
        view = unchangedView(closedDocId, version);
        if (!view || savingDocument(closedDocId)) return false;
        if (choice == SavePromptChoice::Save) {
            if (isSaving()) {
                emit saveStatusChanged(tr("其他文档正在保存，此标签已保留，请稍后重试。"));
                return false;
            }
            if (!draft) m_host->setCurrentTabIndex(m_host->indexOfView(view));
            saveView(unchangedView(closedDocId, version), true);
            if (self && savingDocument(closedDocId)) m_closeAfterSave = pending;
            return false;
        }
    }

    const int currentIndex = m_host->indexOfView(view);
    if (currentIndex < 0) return false;
    const QString closedPath = view->document()->filePath();
    const QString closedDraftId = view->draftId();
    if (!closedDraftId.isEmpty()) view->clearDraftIdentity();
    m_host->removeAndDestroyTab(currentIndex);
    unwatchFilePathIfUnused(closedPath);
    emit documentClosed(closedDocId, closedDraftId);

    if (m_host->tabCount() == 0) {
        createNewTab();
    } else {
        emit uiSyncRequested();
    }
    return true;
}

QStringList DocumentManager::discardedDrafts() const {
    QStringList ids;
    for (auto it = m_closeDiscardedDocs.cbegin(); it != m_closeDiscardedDocs.cend(); ++it) {
        auto* view = unchangedView(it.key(), it.value());
        if (view && view->document()->isUntitled() && !view->draftId().isEmpty()) ids.append(view->draftId());
    }
    return ids;
}

bool DocumentManager::confirmCloseAllDocuments(bool draftAutoSaveActive, bool draftsFlushedOk) {
    if (!m_host) return true;
    QPointer<DocumentManager> self(this);
    bool warnedDraftFailure = false;
    // 每次弹框后重新检查现有标签。放弃决定仅对提示时的正文版本有效。
    while (!isSaving()) {
        bool prompted = false;
        for (int i = 0; i < m_host->tabCount(); ++i) {
            auto* view = m_host->viewAt(i);
            const auto* doc = view ? view->document() : nullptr;
            if (!doc) continue;
            const auto id = doc->docId();
            const auto version = doc->contentVersion();
            if (m_closeDiscardedDocs.contains(id) && m_closeDiscardedDocs.value(id) == version) continue;

            const bool draft = doc->isUntitled() && draftAutoSaveActive;
            if (doc->isUntitled()) {
                if (doc->byteLength() <= 0 || (draft && draftsFlushedOk && view->isDraftSynced())) continue;
            } else if (!doc->isModified()) {
                continue;
            }

            const auto name = doc->displayName();
            m_host->setCurrentTabIndex(i);
            if (draft && !warnedDraftFailure) {
                warnedDraftFailure = true;
                interaction(true)->showWarning(
                    QStringLiteral("临时草稿保存失败"),
                    QStringLiteral("无法将未命名草稿「%1」写入临时目录（目录可能只读、不可访问或磁盘空间不足）。\n请先另存为正式文件，或确认放弃后再退出。")
                        .arg(name));
            }
            if (!self || !unchangedView(id, version) || isSaving()) return false;
            const auto choice = interaction(true)->askSaveBeforeClose(name, draft);
            if (!self) return false;
            view = unchangedView(id, version);
            if (!view || isSaving() || choice == SavePromptChoice::Cancel) return false;
            if (choice == SavePromptChoice::Save) {
                saveView(view, true);
                return false;
            }
            m_closeDiscardedDocs.insert(id, version);
            prompted = true;
            break;
        }
        if (!prompted) return true;
    }
    return false;
}

} // namespace litetext
