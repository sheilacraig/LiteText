#include "DraftSessionController.h"
#include "DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/storage/TextMarks.h"

#include <QDir>
#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QPointer>
#include <algorithm>
#include <utility>

namespace litetext {

namespace {
constexpr int kSnapshotSliceBytes = 256 * 1024;
constexpr int kSnapshotBudgetMs = 3;
constexpr int kFastDebounceMs = 150;
}

DraftSessionController::DraftSessionController(IEditorHost* host, DocumentManager* docs,
                                               QObject* parent, DraftWriter writer)
    : QObject(parent), m_host(host), m_docs(docs), m_writer(std::move(writer)) {
    if (!m_writer) {
        m_writer = [](DraftStore& store, const QString& id, const QVector<QByteArray>& chunks) {
            return store.saveDraftStream(id, [&chunks](const AtomicFileWriter::ChunkWriter& write) {
                for (const auto& chunk : chunks) {
                    if (!write(chunk.constData(), static_cast<int>(chunk.size()))) return false;
                }
                return true;
            });
        };
    }
    m_flushTimer.setSingleShot(true);
    connect(&m_flushTimer, &QTimer::timeout, this, [this]() { startFlush(); });
    m_snapshotTimer.setSingleShot(true);
    connect(&m_snapshotTimer, &QTimer::timeout, this, &DraftSessionController::advanceSnapshot);
    connect(&m_tasks, &SerialTaskQueue::taskFinished, this, [this]() { continuePending(); });
    connect(&m_draftWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        if (!m_store || !m_host) return;
        for (int i = 0; i < m_host->tabCount(); ++i) {
            auto* view = m_host->viewAt(i);
            if (!view || !view->isDraftSynced() || m_store->draftFilePath(view->draftId()) != path) continue;
            if (QFileInfo(path).isFile()) {
                // 原子替换后部分平台会移除监视。
                if (!m_draftWatcher.files().contains(path)) m_draftWatcher.addPath(path);
            } else {
                view->markDraftPersisted(0);
                scheduleFlush();
                emit draftsFlushed();
            }
            break;
        }
    });
    if (m_docs) connect(m_docs, &DocumentManager::saveFinished, this, [this](uint64_t, bool) { continuePending(); });
}

DraftSessionController::~DraftSessionController() {
    m_flushTimer.stop();
    m_snapshotTimer.stop();
    // 正常关闭已等待完成信号；直接销毁时，工作队列仍独立持有已提交快照。
}

void DraftSessionController::enable(const QString& customDraftDir) {
    const QString dir = customDraftDir.trimmed().isEmpty() ? DraftStore::defaultDraftDir() : customDraftDir;
    auto previous = m_store ? m_store : m_pausedStore;
    m_pausedStore.reset();
    if (m_destination) {
        abandonSnapshot(true);
        m_destination.reset();
        m_commitDirectory = {};
    }
    if (!previous || !m_host) {
        m_store = std::make_shared<DraftStore>(dir);
        return;
    }
    m_store = previous;
    if (FileIO::canonicalPathKey(previous->baseDir()) == FileIO::canonicalPathKey(dir)) {
        watchSyncedDrafts();
        return;
    }
    // 切换完成前仍由旧目录持有草稿，失败时可直接在原位置继续保存。
    abandonSnapshot(true);
    m_destination = std::make_shared<DraftStore>(dir);
    requestFlush();
}

void DraftSessionController::watchSyncedDrafts() {
    QSet<QString> paths;
    if (m_host && m_store) {
        for (int tab = 0; tab < m_host->tabCount(); ++tab) {
            const auto* view = m_host->viewAt(tab);
            if (view && view->isDraftSynced()) paths.insert(m_store->draftFilePath(view->draftId()));
        }
    }
    const auto watched = m_draftWatcher.files();
    for (const auto& path : watched) {
        if (!paths.remove(path)) m_draftWatcher.removePath(path);
    }
    if (!paths.isEmpty()) m_draftWatcher.addPaths(paths.values());
}

void DraftSessionController::disable() {
    m_destination.reset();
    m_commitDirectory = {};
    m_flushTimer.stop();
    abandonSnapshot(false);
    finishRequests(std::exchange(m_pendingRequests, {}), false);
    m_flushPending = false;
    if (m_store) m_pausedStore = std::move(m_store);
    watchSyncedDrafts();
    emit draftsFlushed();
}

quint64 DraftSessionController::discardPausedSession() {
    const auto request = newRequest(10000);
    const auto store = m_pausedStore;
    auto ok = std::make_shared<bool>(true);
    const auto retired = m_retiredStores;
    m_tasks.submit([store, retired, ok]() {
        if (store) *ok = store->saveSession({});
        for (const auto& previous : retired) *ok &= previous->saveSession({});
    }, [this, store, retired, ok, request](bool executed) {
        if (executed && *ok) {
            if (m_pausedStore == store) {
                m_pausedStore.reset();
                m_cleanupPending = false;
            }
            for (const auto& previous : retired) m_retiredStores.removeAll(previous);
        }
        finishRequests({request}, executed && *ok);
    });
    return request;
}

void DraftSessionController::reconfigure(const AppSettings& oldSettings, const AppSettings& newSettings) {
    const bool changed = oldSettings.draftAutoSaveEnabled != newSettings.draftAutoSaveEnabled ||
        QDir::cleanPath(oldSettings.effectiveDraftDir()).compare(
            QDir::cleanPath(newSettings.effectiveDraftDir()), Qt::CaseInsensitive) != 0;
    if (!changed && !m_destination) return;
    if (newSettings.draftAutoSaveEnabled) {
        enable(newSettings.effectiveDraftDir());
        if (!m_destination) requestFlush();
    } else {
        disable();
    }
}

void DraftSessionController::setAutomaticFlushEnabled(bool enabled) {
    m_automaticFlushEnabled = enabled;
    if (!enabled && m_pendingRequests.isEmpty()) m_flushTimer.stop();
    else if (enabled && m_flushPending && m_pendingRequests.isEmpty()) m_flushTimer.start(kFastDebounceMs);
}

void DraftSessionController::scheduleFlush() {
    if (!m_store || m_restoring) return;
    if (auto job = m_removingEmpty.lock()) {
        for (const auto& empty : std::as_const(job->emptyDrafts)) {
            if (!findSnapshotView(empty)) *job->emptyInvalidated = true;
        }
    }
    m_flushPending = true;
    // 连续输入不反复推迟首次快照。
    if (m_automaticFlushEnabled && !m_flushTimer.isActive()) m_flushTimer.start(kFastDebounceMs);
}

// 插删通知先于版本递增。只修补已经复制的部分，未读取的后缀直接取新版本。
void DraftSessionController::onTextSpliced(IEditorView* view, int64_t position, int64_t removed, int64_t inserted) try {
    if (!m_snapshot || !view || view->draftId().isEmpty()) return;
    auto* doc = view->document();
    for (qsizetype i = 0; i < m_snapshot->writes.size(); ++i) {
        auto& write = m_snapshot->writes[i];
        if (write.docId != doc->docId()) continue;
        // 同一版本可能收到多次插删（输入法或多步撤销）。不确定时整批重新取样。
        const auto retry = [this] {
            abandonSnapshot(true);
            if (!m_pendingRequests.isEmpty() || m_automaticFlushEnabled) m_flushTimer.start(kFastDebounceMs);
        };
        if (doc->contentVersion() != write.version || !doc->byteLength() || position < 0 ||
            doc->byteLength() != write.length + inserted - removed || inserted > kSnapshotSliceBytes) return retry();
        const auto copied = i < m_snapshotWrite ? write.length : i == m_snapshotWrite ? m_snapshotOffset : 0;
        if (position < copied || (i < m_snapshotWrite && position == copied)) {
            auto local = position;
            bool patched = false;
            for (auto& chunk : write.chunks) {
                if (local > chunk.size()) {
                    local -= chunk.size();
                    continue;
                }
                if (local + removed > chunk.size()) return retry();
                const auto bytes = doc->readRange(position, inserted);
                if (bytes.size() != inserted) return retry();
                chunk.replace(local, removed, bytes);
                patched = true;
                break;
            }
            if (!patched) return retry();
            if (i == m_snapshotWrite) m_snapshotOffset += inserted - removed;
        }
        write.length = doc->byteLength();
        ++write.version;
        return;
    }
} catch (const std::bad_alloc&) {
    abandonSnapshot(false);
}

void DraftSessionController::flushIfPending() {
    if (m_automaticFlushEnabled && m_flushPending && !m_restoring) startFlush();
}

quint64 DraftSessionController::newRequest(int timeoutMs) {
    const auto request = m_nextRequest++;
    m_liveRequests.insert(request);
    QTimer::singleShot(std::max(1, timeoutMs), this, [this, request]() {
        if (!m_liveRequests.remove(request)) return;
        emit flushFinished(request, false);
    });
    return request;
}

quint64 DraftSessionController::requestFlush(int timeoutMs) {
    const auto request = newRequest(timeoutMs);
    m_pendingRequests.push_back(request);
    m_flushPending = true;
    m_flushTimer.stop();
    QTimer::singleShot(0, this, [this]() { startFlush(); });
    return request;
}

quint64 DraftSessionController::drain(const QStringList& discarded) {
    const auto request = newRequest(10000);
    m_flushTimer.stop();
    abandonSnapshot(false);
    finishRequests(std::exchange(m_pendingRequests, {}), false);
    m_flushPending = false;
    // 正文写完才会触发大草稿的标注写入，关窗还需等待各文档的最后一次提交。
    auto cleaned = std::make_shared<bool>(true);
    m_tasks.submit([store = m_store, discarded, cleaned]() {
        for (const auto& id : discarded)
            *cleaned &= store && store->releaseDraftOwnership(id, true, true);
    }, [this, request, discarded, cleaned](bool ok) {
        if (!m_liveRequests.contains(request)) return;
        // 清理任务与这个屏障在同一串行队列，回调按提交顺序到达。
        if (m_cleanupPending) m_flushPending = true;
        ok &= *cleaned && !m_cleanupPending;
        const int count = m_host ? m_host->tabCount() : 0;
        if (!ok || !count) {
            finishRequests({request}, ok);
            return;
        }
        struct Pending { int remaining; bool ok = true; };
        auto pending = std::make_shared<Pending>(Pending{count});
        auto complete = [self = QPointer<DraftSessionController>(this), request, pending](bool saved) {
            pending->ok &= saved;
            if (--pending->remaining == 0 && self) self->finishRequests({request}, pending->ok);
        };
        for (int i = 0; i < count; ++i) {
            auto* view = m_host->viewAt(i);
            if (view && discarded.contains(view->draftId())) {
                view->clearDraftIdentity();
                complete(true);
            } else if (view) view->flushDraftMarks(complete);
            else complete(false);
        }
    });
    return request;
}

bool DraftSessionController::deferUntilIdle(std::function<void()> operation) {
    // 尚未交给工作线程的快照可以直接撤销，防止稍后覆盖另存为的目标。
    abandonSnapshot(true);
    if (!m_tasks.isBusy()) {
        if (m_flushPending || !m_pendingRequests.isEmpty())
            QTimer::singleShot(0, this, &DraftSessionController::continuePending);
        return false;
    }
    m_idleOperations.push_back(std::move(operation));
    return true;
}

void DraftSessionController::continuePending() {
    if (isFlushing()) return;
    auto operations = std::exchange(m_idleOperations, {});
    for (auto& operation : operations) operation();
    if (!m_pendingRequests.isEmpty() || (m_flushPending && m_automaticFlushEnabled)) {
        QTimer::singleShot(0, this, [this]() { startFlush(); });
    }
}

void DraftSessionController::onDocumentSaved(const QString& clearedDraftId, const QString& savedFilePath) {
    auto store = m_store ? m_store : m_pausedStore;
    if (clearedDraftId.isEmpty() || !store) return;
    abandonSnapshot(true);
    const bool preserveFile = store->isSameDraftFile(clearedDraftId, savedFilePath);
    const auto retired = m_retiredStores;
    auto released = std::make_shared<bool>(false);
    m_tasks.submit([store, retired, clearedDraftId, savedFilePath, preserveFile, released]() {
        for (const auto& oldStore : retired) oldStore->preserveFileIfManaged(savedFilePath);
        *released = store->releaseDraftOwnership(clearedDraftId, true, !preserveFile);
    }, [this, released](bool ok) {
        if (!ok || !*released) {
            m_cleanupPending = true;
            emit cleanupFailed();
        }
    });
    scheduleFlush();
}

void DraftSessionController::onDocumentClosed(const QString& closedDraftId) {
    if (closedDraftId.isEmpty()) return;
    abandonSnapshot(true);
    if (m_store) {
        scheduleFlush();
    } else if (auto store = m_pausedStore) {
        m_tasks.submit([store, closedDraftId]() {
            store->releaseDraftOwnership(closedDraftId, true, true);
        });
    }
}

QString DraftSessionController::tooltipForDraft(const IDraftTrackable* view) const {
    if (!m_store || !view || view->draftId().isEmpty()) return {};
    return (view->isDraftSynced() ? tr("临时草稿（已自动保存）：%1") : tr("临时草稿（等待保存）：%1"))
        .arg(QDir::toNativeSeparators(m_store->draftFilePath(view->draftId())));
}

int DraftSessionController::restoreSession() {
    if (!m_store || !m_host || !m_docs) return 0;

    if (isFlushing() || m_flushPending || m_docs->isSaving()) {
        if (m_flushPending) flushIfPending();
        emit recoveryPending(true);
        return 0;
    }
    // Atomically claim unlocked drafts (and migrate any legacy v1 .txt drafts) under our OS instance lock
    bool committed = false;
    bool legacyPending = false;
    QString backupPath;
    const DraftSession session = m_store->claimRecoverableSession(&committed, &legacyPending, &backupPath);
    if (!backupPath.isEmpty()) emit manifestBackedUp(backupPath);
    if (!committed || session.drafts.isEmpty()) {
        if (committed) m_store->setUnrestoredDrafts({});
        emit recoveryPending(!committed || legacyPending);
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
        if (!restoredCount && m_host->tabCount() == 1 && !m_host->isTabPinned(0)) {
            auto* only = m_host->viewAt(0);
            auto* doc = only ? only->document() : nullptr;
            if (doc && doc->isUntitled() && !doc->isApplyingReplacement() && only->draftId().isEmpty() && !doc->isModified() && !doc->byteLength()) {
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
    emit recoveryPending(legacyPending || !unreadable.isEmpty());
    if (restoredCount > 0) {
        m_host->setCurrentTabIndex(targetIdx);
        watchSyncedDrafts();
        emit draftsFlushed();
        if (auto* v = m_host->currentView()) {
            v->focusEditor();
        }
    }
    return restoredCount;
}

void DraftSessionController::startFlush(bool allowQueued) {
    if (!m_flushPending && m_pendingRequests.isEmpty()) return;
    // 正式保存已等待旧草稿写完；完成前不再派发可能覆盖同一路径的新草稿。
    if (!allowQueued && m_docs && m_docs->isSaving()) return;
    if (!m_store || !m_host || m_restoring) {
        finishRequests(std::exchange(m_pendingRequests, {}), false);
        return;
    }
    if (m_snapshot || (!allowQueued && (m_tasks.isBusy() || !m_idleOperations.isEmpty()))) return;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* view = m_host->viewAt(i);
        if (view && view->document() && (view->document()->isApplyingReplacement() || view->isImeComposing())) {
            if (!m_pendingRequests.isEmpty()) m_flushTimer.start(32);
            else scheduleFlush();
            return;
        }
    }
    m_flushPending = false;
    FlushJob job;
    job.migrating = bool(m_destination);
    job.store = job.migrating ? m_destination : m_store;
    if (!job.migrating) job.retiredStores = m_retiredStores;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* view = m_host->viewAt(i);
        auto* doc = view ? view->document() : nullptr;
        if (!doc || !doc->isUntitled()) continue;
        if (!doc->byteLength()) {
            if (!view->draftId().isEmpty()) {
                job.emptyDrafts.push_back({view->draftId(), doc->docId(), doc->contentVersion(), 0, {}});
            }
            continue;
        }
        if (view->draftId().isEmpty()) view->setDraftId(DraftStore::generateDraftId());
        if (job.migrating || view->lastSavedDraftVersion() != doc->contentVersion()) {
            job.writes.push_back({view->draftId(), doc->docId(), doc->contentVersion(), doc->byteLength(), {}});
        } else {
            job.skipped.insert(view->draftId());
        }
        const auto selection = doc->selection();
        DraftEntry entry;
        entry.draftId = view->draftId();
        entry.title = doc->displayName();
        entry.caretByte = selection.caretByte;
        entry.selStartByte = selection.startByte;
        entry.selEndByte = selection.endByte;
        entry.wordWrap = view->wordWrap();
        entry.language = languageKey(doc->languageSelection());
        entry.hasBom = doc->encoding().hasBom;
        entry.eol = doc->encoding().eol;
        if (i == m_host->currentTabIndex()) job.session.activeDraftIndex = job.session.drafts.size();
        job.session.drafts.push_back(entry);
    }
    m_snapshot = std::move(job);
    m_snapshotWrite = 0;
    m_snapshotOffset = 0;
    m_snapshotRequests = std::exchange(m_pendingRequests, {});
    m_snapshotTimer.start(0);
}

IEditorView* DraftSessionController::findSnapshotView(const PendingWrite& write) const {
    if (!m_host) return nullptr;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* view = m_host->viewAt(i);
        if (view && view->document()->docId() == write.docId && view->draftId() == write.draftId &&
            view->document()->contentVersion() == write.version && !view->isImeComposing() && !view->document()->isApplyingReplacement()) return view;
    }
    return nullptr;
}

void DraftSessionController::advanceSnapshot() {
    if (!m_snapshot) return;
    QElapsedTimer slice;
    slice.start();
    try {
        while (m_snapshotWrite < m_snapshot->writes.size() && slice.elapsed() < kSnapshotBudgetMs) {
            auto& write = m_snapshot->writes[m_snapshotWrite];
            auto* view = findSnapshotView(write);
            if (!view) {
                abandonSnapshot(true);
                continuePending();
                return;
            }
            const auto length = std::min<int64_t>(kSnapshotSliceBytes, write.length - m_snapshotOffset);
            auto chunk = view->document()->readRange(m_snapshotOffset, length);
            if (chunk.size() != length) {
                abandonSnapshot(false);
                return;
            }
            write.chunks.push_back(std::move(chunk));
            m_snapshotOffset += length;
            if (m_snapshotOffset == write.length) {
                ++m_snapshotWrite;
                m_snapshotOffset = 0;
            }
        }
    } catch (const std::bad_alloc&) {
        abandonSnapshot(false);
        return;
    }
    if (m_snapshotWrite < m_snapshot->writes.size()) m_snapshotTimer.start(0);
    else submitSnapshot();
}

void DraftSessionController::abandonSnapshot(bool retry) {
    m_snapshotTimer.stop();
    if (!m_snapshot) return;
    m_snapshot.reset();
    if (retry) {
        m_pendingRequests += std::exchange(m_snapshotRequests, {});
        m_flushPending = true;
    } else {
        finishRequests(std::exchange(m_snapshotRequests, {}), false);
    }
}

DraftSessionController::FlushResult DraftSessionController::writeSnapshot(const FlushJob& job, const DraftWriter& writer) {
    FlushResult result;
    result.ok = true;
    for (const auto& write : job.writes) {
        const bool ok = writer(*job.store, write.draftId, write.chunks);
        result.written.push_back(ok);
        result.writtenMeta.push_back(ok ? FileIO::queryDiskMeta(job.store->draftFilePath(write.draftId)) : FileDiskMeta{});
        result.ok = result.ok && ok;
    }
    DraftSession valid;
    for (qsizetype i = 0; i < job.session.drafts.size(); ++i) {
        const auto& entry = job.session.drafts[i];
        if (!QFileInfo(job.store->draftFilePath(entry.draftId)).isFile()) {
            result.missing.insert(entry.draftId);
            result.ok = false;
            continue;
        }
        if (i == job.session.activeDraftIndex) valid.activeDraftIndex = valid.drafts.size();
        valid.drafts.push_back(entry);
    }
    // 迁移必须整批完成。空草稿若已重新输入，不允许旧任务移除上一版可恢复正文。
    if ((job.migrating && !result.ok) || (job.emptyInvalidated && *job.emptyInvalidated)) {
        result.ok = false;
        return result;
    }
    result.sessionOk = !result.missing.intersects(job.skipped) &&
        job.store->saveSession(valid, &result.backupPath, job.emptyInvalidated.get());
    result.ok = result.ok && result.sessionOk;
    if (result.ok) {
        for (const auto& store : job.retiredStores) {
            if (store->saveSession({})) result.cleanedStores.push_back(store);
            else qWarning() << "旧草稿目录清理失败，下次暂存时重试" << store->baseDir();
        }
    }
    return result;
}

void DraftSessionController::submitSnapshot() {
    for (const auto& empty : m_snapshot->emptyDrafts) {
        if (!findSnapshotView(empty)) {
            abandonSnapshot(true);
            continuePending();
            return;
        }
    }
    qsizetype entryIndex = 0;
    for (const auto& write : std::as_const(m_snapshot->writes)) {
        auto* view = findSnapshotView(write);
        if (!view) {
            abandonSnapshot(true);
            continuePending();
            return;
        }
        // 收集期间可能发生了可增量更新的输入，光标位置随最终正文一起保存。
        auto& entries = m_snapshot->session.drafts;
        while (entryIndex < entries.size() && entries.at(entryIndex).draftId != write.draftId) ++entryIndex;
        if (entryIndex < entries.size()) {
            const auto selection = view->document()->selection();
            auto& entry = entries[entryIndex++];
            entry.caretByte = selection.caretByte;
            entry.selStartByte = selection.startByte;
            entry.selEndByte = selection.endByte;
        }
    }
    auto job = std::make_shared<FlushJob>(std::move(*m_snapshot));
    m_snapshot.reset();
    if (!job->emptyDrafts.isEmpty()) {
        job->emptyInvalidated = std::make_shared<std::atomic_bool>(false);
        m_removingEmpty = job;
    }
    if (job->migrating) {
        // 各目录使用独立标识，避免旧目录清理时删除新草稿的标注。
        for (qsizetype i = 0; i < job->writes.size(); ++i) {
            const auto id = DraftStore::generateDraftId();
            job->writes[i].draftId = id;
            job->session.drafts[i].draftId = id;
        }
    }
    const auto requests = std::exchange(m_snapshotRequests, {});
    auto result = std::make_shared<FlushResult>();
    m_tasks.submit([job, result, writer = m_writer]() { *result = writeSnapshot(*job, writer); },
                   [this, job, result, requests](bool executed) {
        if (job->emptyInvalidated && *job->emptyInvalidated && m_host &&
            (job->store == m_store || job->store == m_destination)) {
            m_pendingRequests += requests;
            m_flushPending = true;
            return;
        }
        if (job->migrating) {
            if (!m_host || job->store != m_destination || !executed || !result->ok ||
                (m_commitDirectory && !m_commitDirectory())) {
                if (job->store == m_destination) {
                    m_destination.reset();
                    m_commitDirectory = {};
                    m_flushPending = true;
                    emit directorySwitchFinished(false);
                }
                m_tasks.submit([store = job->store] { store->saveSession({}); });
                finishRequests(requests, false);
                return;
            }
            m_commitDirectory = {};
            m_retiredStores.push_back(m_store);
            m_store = std::exchange(m_destination, {});
            for (const auto& write : std::as_const(job->writes)) {
                for (int i = 0; i < m_host->tabCount(); ++i) {
                    auto* view = m_host->viewAt(i);
                    if (view && view->document()->docId() == write.docId && view->document()->isUntitled())
                        view->setDraftId(write.draftId);
                }
            }
            emit directorySwitchFinished(true);
            m_flushPending = true;
        }
        const bool current = job->store == m_store;
        if (executed && current && m_docs) {
            for (qsizetype i = 0; i < job->writes.size(); ++i) {
                const auto& write = job->writes[i];
                if (result->written.value(i))
                    m_docs->recordDraftWrite(write.docId, job->store->draftFilePath(write.draftId), result->writtenMeta.at(i));
            }
        }
        if (executed && current && !result->backupPath.isEmpty()) emit manifestBackedUp(result->backupPath);
        if (executed && current && m_host && result->missing.intersects(job->skipped)) {
            bool retry = false;
            for (int tab = 0; tab < m_host->tabCount(); ++tab) {
                auto* view = m_host->viewAt(tab);
                if (view && result->missing.contains(view->draftId()) && job->skipped.contains(view->draftId())) {
                    if (view->isDraftSynced()) view->markDraftPersisted(0);
                    retry = true;
                }
            }
            // 仅重试被版本号跳过的正文。实际写入失败不能无限重试。
            if (retry) {
                m_pendingRequests += requests;
                m_flushPending = true;
                emit draftsFlushed();
                return;
            }
        }
        if (executed && result->sessionOk && current && m_host) {
            for (qsizetype i = 0; i < job->writes.size(); ++i) {
                if (!result->written.value(i) || result->missing.contains(job->writes[i].draftId)) continue;
                const auto& write = job->writes[i];
                for (int tab = 0; tab < m_host->tabCount(); ++tab) {
                    auto* view = m_host->viewAt(tab);
                    if (view && view->draftId() == write.draftId) view->markDraftPersisted(write.version);
                }
            }
            for (const auto& empty : job->emptyDrafts) {
                if (auto* view = findSnapshotView(empty)) view->clearDraftIdentity();
            }
            for (const auto& store : result->cleanedStores) m_retiredStores.removeAll(store);
            if (result->ok && m_retiredStores.isEmpty()) m_cleanupPending = false;
            watchSyncedDrafts();
        }
        emit draftsFlushed();
        finishRequests(requests, executed && result->ok && current);
    });
}

void DraftSessionController::finishRequests(const QVector<quint64>& requests, bool ok) {
    for (const auto request : requests) {
        if (m_liveRequests.remove(request)) emit flushFinished(request, ok);
    }
}

void DraftSessionController::detachHost() {
    m_flushTimer.stop();
    if (m_store && m_host && (m_flushPending || m_snapshot || !m_pendingRequests.isEmpty())) {
        // 直接销毁没有事件循环可用，只收集内存快照，不等待任何磁盘操作。
        abandonSnapshot(true);
        startFlush(true);
        while (m_snapshot) advanceSnapshot();
    }
    m_snapshotTimer.stop();
    m_host = nullptr;
}

} // namespace litetext
