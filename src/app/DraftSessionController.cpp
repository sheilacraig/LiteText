#include "DraftSessionController.h"
#include "DocumentManager.h"
#include "core/io/FileIO.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <algorithm>
#include <utility>

namespace litetext {

namespace {
// Interactive drafts <= 4 MB are snapshotted in 256 KB slices and flushed off the UI thread.
// Larger untitled drafts defer during active typing and stream directly via saveDraftStream (zero extra full copy).
constexpr int64_t kAsyncSnapshotLimitBytes = 4 * 1024 * 1024;
constexpr int kSnapshotSliceBytes = 256 * 1024;
constexpr int kFastDebounceMs = 150;
constexpr int kLargeDraftDebounceMs = 1500;
} // namespace

DraftSessionController::DraftSessionController(IEditorHost* host,
                                               DocumentManager* docs,
                                               QObject* parent)
    : QObject(parent), m_host(host), m_docs(docs) {
    m_flushTimer.setSingleShot(true);
    m_flushTimer.setInterval(kFastDebounceMs);
    connect(&m_flushTimer, &QTimer::timeout, this, [this]() { flushAsyncFromTimer(); });

    m_largeDraftTimer.setSingleShot(true);
    m_largeDraftTimer.setInterval(kLargeDraftDebounceMs);
    connect(&m_largeDraftTimer, &QTimer::timeout, this, [this]() { flushAll(); });
}

DraftSessionController::~DraftSessionController() {
    const bool hadPending = m_flushTimer.isActive() || m_largeDraftTimer.isActive() ||
                            m_rescheduleAfterBg || hasBackgroundWork();
    m_flushTimer.stop();
    m_largeDraftTimer.stop();
    if (m_store && m_host && !m_restoring && hadPending) {
        flushAll();
    } else {
        waitForBackgroundWorker();
    }
    stopBackgroundWorker();
}

void DraftSessionController::enable(const QString& customDraftDir) {
    waitForBackgroundWorker();
    const QString dir = customDraftDir.trimmed().isEmpty() ? DraftStore::defaultDraftDir() : customDraftDir;
    auto previous = m_store ? m_store : m_pausedStore;
    m_pausedStore.reset();
    if (previous && FileIO::canonicalPathKey(previous->baseDir()) == FileIO::canonicalPathKey(dir)) {
        m_store = previous;
        return;
    }
    m_store = std::make_shared<DraftStore>(dir);
    if (!previous || !m_host) return;

    // 换目录时使用新的 ID。新清单提交成功后，才可以清理旧目录中的这批草稿。
    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* view = m_host->viewAt(i);
        if (view && view->document()->isUntitled()) view->clearDraftIdentity();
    }
    if (flushAll()) previous->saveSession({});
}

void DraftSessionController::disable() {
    m_flushTimer.stop();
    m_largeDraftTimer.stop();
    m_rescheduleAfterBg = false;
    waitForBackgroundWorker();
    // 暂停写入不等于关闭标签。保留实例锁，避免其他窗口接管正在编辑的草稿。
    if (m_store) m_pausedStore = std::move(m_store);
    emit draftsFlushed();
}

void DraftSessionController::discardPausedSession() {
    if (m_pausedStore) m_pausedStore->saveSession({});
}

void DraftSessionController::reconfigure(const AppSettings& oldSettings, const AppSettings& newSettings) {
    const bool enabledChanged = (oldSettings.draftAutoSaveEnabled != newSettings.draftAutoSaveEnabled);
    const QString oldDir = oldSettings.effectiveDraftDir();
    const QString newDir = newSettings.effectiveDraftDir();
    const bool dirChanged = (QDir::cleanPath(oldDir).compare(QDir::cleanPath(newDir), Qt::CaseInsensitive) != 0);

    if (!enabledChanged && !dirChanged) return;

    if (newSettings.draftAutoSaveEnabled) {
        const bool resuming = !m_store;
        enable(newDir);
        if (resuming) flushAll();
    } else {
        disable();
    }
}

void DraftSessionController::scheduleFlush() {
    if (!m_store || m_restoring) return;
    m_flushTimer.start();
}

bool DraftSessionController::hasBackgroundWork() const {
    std::lock_guard<std::mutex> lock(m_bgMutex);
    return m_bgBusy || m_pendingJob.has_value() || !m_completedResults.isEmpty();
}

bool DraftSessionController::flushIfPending() {
    if (m_restoring) return true;
    if (m_flushTimer.isActive() || m_largeDraftTimer.isActive() || m_rescheduleAfterBg || hasBackgroundWork()) {
        return flushAll();
    }
    return true;
}

void DraftSessionController::onDocumentSaved(const QString& clearedDraftId, const QString& savedFilePath) {
    auto store = m_store ? m_store : m_pausedStore;
    if (clearedDraftId.isEmpty() || !store) return;
    if (store->isSameDraftFile(clearedDraftId, savedFilePath)) {
        store->releaseDraftOwnership(clearedDraftId);
    } else if (m_pausedStore) {
        store->removeDraftFile(clearedDraftId);
        store->releaseDraftOwnership(clearedDraftId);
    }
    if (m_store) flushAll();
}

void DraftSessionController::onDocumentClosed(const QString& closedDraftId) {
    if (closedDraftId.isEmpty()) return;
    if (m_store) {
        flushAll();
    } else if (m_pausedStore) {
        m_pausedStore->removeDraftFile(closedDraftId);
        m_pausedStore->releaseDraftOwnership(closedDraftId);
    }
}

QString DraftSessionController::tooltipForDraft(const IEditorView* view) const {
    if (!m_store || !view || view->draftId().isEmpty()) return {};
    return (view->isDraftSynced() ? QStringLiteral("临时草稿（已自动保存）：%1") : QStringLiteral("临时草稿（等待保存）：%1"))
        .arg(QDir::toNativeSeparators(m_store->draftFilePath(view->draftId())));
}

int DraftSessionController::restoreSession() {
    if (!m_store || !m_host || !m_docs) return 0;

    waitForBackgroundWorker();
    // Atomically claim unlocked drafts (and migrate any legacy v1 .txt drafts) under our OS instance lock
    bool committed = false;
    const DraftSession session = m_store->claimRecoverableSession(&committed);
    if (!committed || session.drafts.isEmpty()) {
        emit recoveryPending(!committed);
        return 0;
    }

    m_restoring = true;
    QSet<QString> openIds;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        if (auto* view = m_host->viewAt(i)) openIds.insert(view->draftId());
    }
    QVector<DraftEntry> unreadable;
    int restoredCount = 0;
    int targetIdx = -1;
    for (int i = 0; i < session.drafts.size(); ++i) {
        const auto& entry = session.drafts.at(i);
        if (openIds.contains(entry.draftId)) continue;
        QByteArray content;
        if (!m_store->loadDraftContent(entry.draftId, content)) {
            unreadable.push_back(entry);
            continue;
        }
        // 确认至少有一份内容可读，才移除启动时的空白标签。
        if (!restoredCount && m_host->tabCount() == 1) {
            auto* only = m_host->viewAt(0);
            auto* doc = only ? only->document() : nullptr;
            if (doc && doc->isUntitled() && only->draftId().isEmpty() && !doc->isModified() && !doc->byteLength()) {
                m_host->removeAndDestroyTab(0);
            }
        }
        IEditorView* view = m_host->createEditorView();
        view->applyEditorPreferences(m_docs->appSettings());
        view->loadDraftContent(content, entry);
        m_docs->updateUntitledCounterFromTitle(entry.title);
        const int idx = m_host->addViewTab(view, view->document()->displayName());
        if (targetIdx < 0 || session.activeDraftIndex == i) targetIdx = idx;
        ++restoredCount;
    }

    m_store->setUnrestoredDrafts(unreadable);
    m_restoring = false;
    emit recoveryPending(!unreadable.isEmpty());
    if (restoredCount > 0) {
        m_host->setCurrentTabIndex(targetIdx);
        emit draftsFlushed();
        if (auto* v = m_host->currentView()) {
            v->focusEditor();
        }
    }
    return restoredCount;
}

void DraftSessionController::ensureWorkerStarted() {
    std::lock_guard<std::mutex> lock(m_bgMutex);
    if (m_bgStarted) return;
    m_bgStop = false;
    m_bgStarted = true;
    m_bgThread = std::thread([this]() { workerLoop(); });
}

void DraftSessionController::workerLoop() {
    while (true) {
        BgFlushJob job;
        {
            std::unique_lock<std::mutex> lock(m_bgMutex);
            m_bgCv.wait(lock, [this]() { return m_bgStop || m_pendingJob.has_value(); });
            if (m_bgStop && !m_pendingJob.has_value()) {
                break;
            }
            job = std::move(*m_pendingJob);
            m_pendingJob.reset();
            m_bgBusy = true;
        }

        BgFlushResult res;
        res.store = job.store;
        if (job.store) {
            for (const QString& remId : job.removals) {
                job.store->removeDraftFile(remId);
            }
            for (const auto& w : job.writes) {
                const bool ok = job.store->saveDraftStream(
                    w.draftId,
                    [&w](const AtomicFileWriter::ChunkWriter& writeChunk) -> bool {
                        for (const QByteArray& chunk : w.chunks) {
                            if (!chunk.isEmpty() && !writeChunk(chunk.constData(), static_cast<int>(chunk.size()))) {
                                return false;
                            }
                        }
                        return true;
                    });
                res.writes.push_back(CompletedWrite{w.draftId, w.version, ok});
            }
            if (job.updateSession) {
                DraftSession validSession;
                int keptIdx = 0;
                for (int i = 0; i < job.session.drafts.size(); ++i) {
                    const auto& entry = job.session.drafts[i];
                    if (QFileInfo::exists(job.store->draftFilePath(entry.draftId))) {
                        if (i == job.session.activeDraftIndex) {
                            validSession.activeDraftIndex = keptIdx;
                        }
                        validSession.drafts.push_back(entry);
                        ++keptIdx;
                    }
                }
                res.sessionOk = job.store->saveSession(validSession);
            }
        }

        {
            std::lock_guard<std::mutex> lock(m_bgMutex);
            m_completedResults.push_back(std::move(res));
            m_bgBusy = false;
        }
        m_bgDoneCv.notify_all();
        QMetaObject::invokeMethod(this, "onBackgroundFlushComplete", Qt::QueuedConnection);
    }
}

void DraftSessionController::waitForBackgroundWorker() {
    {
        std::unique_lock<std::mutex> lock(m_bgMutex);
        m_bgDoneCv.wait(lock, [this]() { return !m_bgBusy && !m_pendingJob.has_value(); });
    }
    applyCompletedResults();
}

void DraftSessionController::stopBackgroundWorker() {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(m_bgMutex);
        if (!m_bgStarted) return;
        m_bgStop = true;
        toJoin = std::move(m_bgThread);
        m_bgStarted = false;
    }
    m_bgCv.notify_all();
    if (toJoin.joinable()) {
        toJoin.join();
    }
}

void DraftSessionController::applyCompletedResults() {
    QVector<BgFlushResult> results;
    {
        std::lock_guard<std::mutex> lock(m_bgMutex);
        if (m_completedResults.isEmpty()) return;
        results.swap(m_completedResults);
    }

    if (m_host) {
        for (const auto& res : results) {
            // Only mark drafts persisted when BOTH file write AND session manifest succeeded for the active store
            if (!res.sessionOk || res.store != m_store) continue;
            for (const auto& w : res.writes) {
                if (!w.ok) continue;
                for (int i = 0; i < m_host->tabCount(); ++i) {
                    auto* view = m_host->viewAt(i);
                    if (view && view->draftId() == w.draftId) {
                        view->markDraftPersisted(w.version);
                        break;
                    }
                }
            }
        }
    }
    emit draftsFlushed();
}

void DraftSessionController::onBackgroundFlushComplete() {
    applyCompletedResults();
    if (m_rescheduleAfterBg && m_store && !m_restoring) {
        m_rescheduleAfterBg = false;
        flushAsyncFromTimer();
    }
}

void DraftSessionController::flushAsyncFromTimer() {
    if (!m_store || !m_host || m_restoring) return;

    // Drain any already-finished background completions before taking the next snapshot
    applyCompletedResults();

    {
        std::lock_guard<std::mutex> lock(m_bgMutex);
        if (m_bgBusy || m_pendingJob.has_value()) {
            m_rescheduleAfterBg = true;
            return;
        }
    }

    // 分批操作提交前禁止将半成品写入草稿，完成或回滚时会重新安排暂存。
    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* v = m_host->viewAt(i);
        if (v && v->document()->isApplyingReplacement()) return;
    }
    BgFlushJob job;
    job.store = m_store;
    bool hasLargeDeferredDraft = false;
    int draftIdx = 0;
    const int activeTabIdx = m_host->currentTabIndex();

    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* view = m_host->viewAt(i);
        if (!view || !view->document() || !view->document()->isUntitled()) continue;
        const IDocument* doc = view->document();
        const int64_t len = doc->byteLength();

        if (len <= 0) {
            if (!view->draftId().isEmpty()) {
                job.removals.push_back(view->draftId());
                view->clearDraftIdentity();
            }
            continue;
        }

        if (view->draftId().isEmpty()) {
            view->setDraftId(DraftStore::generateDraftId());
        }

        const bool dirty = (view->lastSavedDraftVersion() != doc->contentVersion());
        if (dirty) {
            if (len <= kAsyncSnapshotLimitBytes) {
                PendingWrite pw;
                pw.draftId = view->draftId();
                pw.version = doc->contentVersion();
                doc->streamAllBytes([&pw](const char* data, int chunkLen) -> bool {
                    int offset = 0;
                    while (offset < chunkLen) {
                        const int take = std::min(kSnapshotSliceBytes, chunkLen - offset);
                        pw.chunks.push_back(QByteArray(data + offset, take));
                        offset += take;
                    }
                    return true;
                });
                job.writes.push_back(std::move(pw));
            } else {
                // Defer large untitled drafts (> 4 MB) until typing pauses to avoid RAM duplication
                hasLargeDeferredDraft = true;
            }
        }

        const SelectionRange sel = doc->selection();
        DraftEntry entry;
        entry.draftId = view->draftId();
        entry.title = doc->displayName();
        entry.caretByte = sel.caretByte;
        entry.selStartByte = sel.startByte;
        entry.selEndByte = sel.endByte;
        entry.wordWrap = view->wordWrap();
        entry.hasBom = doc->encoding().hasBom;
        entry.eol = doc->encoding().eol;
        if (i == activeTabIdx) {
            job.session.activeDraftIndex = draftIdx;
        }
        job.session.drafts.push_back(entry);
        ++draftIdx;
    }

    if (hasLargeDeferredDraft) {
        m_largeDraftTimer.start();
    }

    if (job.writes.isEmpty() && job.removals.isEmpty() && hasLargeDeferredDraft) {
        return;
    }

    ensureWorkerStarted();
    {
        std::lock_guard<std::mutex> lock(m_bgMutex);
        m_pendingJob = std::move(job);
    }
    m_bgCv.notify_one();
}

bool DraftSessionController::flushAll() {
    m_flushTimer.stop();
    m_largeDraftTimer.stop();
    m_rescheduleAfterBg = false;
    waitForBackgroundWorker();
    if (!m_store || !m_host) return false;

    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* v = m_host->viewAt(i);
        if (v && v->document()->isApplyingReplacement()) return false;
    }
    bool allOk = true;
    DraftSession session;
    int draftIdx = 0;
    const int activeTabIdx = m_host->currentTabIndex();
    QVector<std::pair<IEditorView*, uint64_t>> writtenThisFlush;

    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* view = m_host->viewAt(i);
        if (!view || !view->document() || !view->document()->isUntitled()) continue;
        const IDocument* doc = view->document();

        if (doc->byteLength() <= 0) {
            if (!view->draftId().isEmpty()) {
                m_store->removeDraftFile(view->draftId());
                view->clearDraftIdentity();
            }
            continue;
        }

        if (view->draftId().isEmpty()) {
            view->setDraftId(DraftStore::generateDraftId());
        }

        if (view->lastSavedDraftVersion() != doc->contentVersion()) {
            // Stream directly from document chunks without duplicating entire document via allBytes()
            const bool saved = m_store->saveDraftStream(
                view->draftId(),
                [doc](const AtomicFileWriter::ChunkWriter& writeChunk) -> bool {
                    return doc->streamAllBytes(writeChunk);
                });
            if (saved) {
                writtenThisFlush.push_back({view, doc->contentVersion()});
            } else {
                allOk = false;
            }
        }

        if (QFileInfo::exists(m_store->draftFilePath(view->draftId()))) {
            const SelectionRange sel = doc->selection();
            DraftEntry entry;
            entry.draftId = view->draftId();
            entry.title = doc->displayName();
            entry.caretByte = sel.caretByte;
            entry.selStartByte = sel.startByte;
            entry.selEndByte = sel.endByte;
            entry.wordWrap = view->wordWrap();
            entry.hasBom = doc->encoding().hasBom;
            entry.eol = doc->encoding().eol;

            if (i == activeTabIdx) {
                session.activeDraftIndex = draftIdx;
            }
            session.drafts.push_back(entry);
            ++draftIdx;
        } else {
            allOk = false;
        }
    }

    const bool sessionOk = m_store->saveSession(session);
    if (sessionOk) {
        for (const auto& [v, ver] : writtenThisFlush) {
            v->markDraftPersisted(ver);
        }
    } else {
        allOk = false;
    }
    emit draftsFlushed();
    return allOk;
}

} // namespace litetext
