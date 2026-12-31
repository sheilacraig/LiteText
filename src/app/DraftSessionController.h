#pragma once

#include "IEditorHost.h"
#include "core/async/SerialTaskQueue.h"
#include "core/storage/AppSettings.h"
#include "core/storage/DraftStore.h"

#include <QSet>
#include <atomic>
#include <QFileSystemWatcher>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

namespace litetext {

class DocumentManager;
class IDraftTrackable;

// 界面线程分片收集不可变快照，磁盘操作在串行工作队列执行。
class DraftSessionController : public QObject {
    Q_OBJECT
public:
    using DraftWriter = std::function<bool(DraftStore&, const QString&, const QVector<QByteArray>&)>;

    DraftSessionController(IEditorHost* host, DocumentManager* docs,
                           QObject* parent = nullptr, DraftWriter writer = {});
    ~DraftSessionController() override;

    void enable(const QString& customDraftDir = {});
    void disable();
    quint64 discardPausedSession();
    bool isEnabled() const { return m_store != nullptr; }
    bool isFlushing() const { return m_snapshot.has_value() || m_tasks.isBusy(); }
    QString draftDirectory() const { return m_store ? m_store->baseDir() : QString(); }

    void reconfigure(const AppSettings& oldSettings, const AppSettings& newSettings);
    void scheduleFlush();
    void onTextSpliced(IEditorView* view, int64_t position, int64_t removed, int64_t inserted);
    bool switchingDirectory() const { return bool(m_destination); }
    void setDirectoryCommitter(std::function<bool()> commit) { m_commitDirectory = std::move(commit); }
    void flushIfPending();
    quint64 requestFlush(int timeoutMs = 10000);
    quint64 drain(const QStringList& discarded = {});
    void setAutomaticFlushEnabled(bool enabled);
    // 返回 true 表示操作已排队；false 表示调用方现在就可以安全执行。
    bool deferUntilIdle(std::function<void()> operation);
    void detachHost();
    int restoreSession();

    void onDocumentSaved(const QString& clearedDraftId, const QString& savedFilePath = {});
    void onDocumentClosed(const QString& closedDraftId);
    QString tooltipForDraft(const IDraftTrackable* view) const;

signals:
    void draftsFlushed();
    void flushFinished(quint64 requestId, bool ok);
    void recoveryPending(bool pending);
    void directorySwitchFinished(bool ok);
    void cleanupFailed();
    void manifestBackedUp(const QString& path);

private:
    struct PendingWrite {
        QString draftId;
        uint64_t docId = 0;
        uint64_t version = 0;
        int64_t length = 0;
        QVector<QByteArray> chunks;
    };
    struct FlushJob {
        std::shared_ptr<DraftStore> store;
        QVector<PendingWrite> writes;
        QSet<QString> skipped;
        QVector<PendingWrite> emptyDrafts;
        std::shared_ptr<std::atomic_bool> emptyInvalidated;
        bool migrating = false;
        DraftSession session;
        QVector<std::shared_ptr<DraftStore>> retiredStores;
    };
    struct FlushResult {
        bool ok = false;
        bool sessionOk = false;
        QString backupPath;
        QVector<bool> written;
        QVector<FileDiskMeta> writtenMeta;
        QSet<QString> missing;
        QVector<std::shared_ptr<DraftStore>> cleanedStores;
    };

    void startFlush(bool allowQueued = false);
    void advanceSnapshot();
    void abandonSnapshot(bool retry);
    void submitSnapshot();
    void finishRequests(const QVector<quint64>& requests, bool ok);
    void continuePending();
    void watchSyncedDrafts();
    quint64 newRequest(int timeoutMs);
    IEditorView* findSnapshotView(const PendingWrite& write) const;
    static FlushResult writeSnapshot(const FlushJob& job, const DraftWriter& writer);

    IEditorHost* m_host = nullptr;
    DocumentManager* m_docs = nullptr;
    std::shared_ptr<DraftStore> m_store;
    std::shared_ptr<DraftStore> m_pausedStore;
    std::shared_ptr<DraftStore> m_destination;
    std::function<bool()> m_commitDirectory;
    std::weak_ptr<FlushJob> m_removingEmpty;
    QVector<std::shared_ptr<DraftStore>> m_retiredStores;
    SerialTaskQueue m_tasks;
    DraftWriter m_writer;
    QFileSystemWatcher m_draftWatcher;
    QTimer m_flushTimer;
    QTimer m_snapshotTimer;
    bool m_restoring = false;
    bool m_automaticFlushEnabled = true;
    bool m_flushPending = false;
    bool m_cleanupPending = false;
    std::optional<FlushJob> m_snapshot;
    qsizetype m_snapshotWrite = 0;
    int64_t m_snapshotOffset = 0;
    quint64 m_nextRequest = 1;
    QSet<quint64> m_liveRequests;
    QVector<quint64> m_pendingRequests;
    QVector<quint64> m_snapshotRequests;
    QVector<std::function<void()>> m_idleOperations;
};

} // namespace litetext
