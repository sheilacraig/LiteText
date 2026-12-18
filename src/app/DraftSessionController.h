#pragma once

#include "IEditorHost.h"
#include "core/storage/AppSettings.h"
#include "core/storage/DraftStore.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace litetext {

class DocumentManager;

// Coordinates debounced (150 ms) crash-safe auto-persistence and startup recovery for unnamed drafts.
// Uses chunked background worker flushing during interactive editing (no UI disk-I/O stalls)
// and zero-copy streaming persistence for large documents and synchronous shutdown flushes.
class DraftSessionController : public QObject {
    Q_OBJECT
public:
    DraftSessionController(IEditorHost* host,
                           DocumentManager* docs,
                           QObject* parent = nullptr);
    ~DraftSessionController() override;

    void enable(const QString& customDraftDir = {});
    void disable();
    void discardPausedSession();
    bool isEnabled() const { return m_store != nullptr; }
    QString draftDirectory() const { return m_store ? m_store->baseDir() : QString(); }

    void reconfigure(const AppSettings& oldSettings, const AppSettings& newSettings);
    void scheduleFlush();
    bool flushIfPending();
    bool flushAll();
    int restoreSession();

    void waitForBackgroundWorker();
    void onDocumentSaved(const QString& clearedDraftId, const QString& savedFilePath = {});
    void onDocumentClosed(const QString& closedDraftId);
    QString tooltipForDraft(const IEditorView* view) const;

signals:
    void draftsFlushed();
    void recoveryPending(bool pending);

private:
    struct PendingWrite {
        QString draftId;
        uint64_t version = 0;
        QVector<QByteArray> chunks;
    };

    struct BgFlushJob {
        std::shared_ptr<DraftStore> store;
        QVector<QString> removals;
        QVector<PendingWrite> writes;
        DraftSession session;
        bool updateSession = true;
    };

    struct CompletedWrite {
        QString draftId;
        uint64_t version = 0;
        bool ok = false;
    };

    struct BgFlushResult {
        std::shared_ptr<DraftStore> store;
        QVector<CompletedWrite> writes;
        bool sessionOk = false;
    };

    void flushAsyncFromTimer();
    void ensureWorkerStarted();
    void workerLoop();
    void stopBackgroundWorker();
    bool hasBackgroundWork() const;
    void applyCompletedResults();

    Q_INVOKABLE void onBackgroundFlushComplete();

    IEditorHost* m_host = nullptr;
    DocumentManager* m_docs = nullptr;
    std::shared_ptr<DraftStore> m_store;
    std::shared_ptr<DraftStore> m_pausedStore;
    QTimer m_flushTimer;
    QTimer m_largeDraftTimer;
    bool m_restoring = false;
    bool m_rescheduleAfterBg = false;

    mutable std::mutex m_bgMutex;
    std::condition_variable m_bgCv;
    std::condition_variable m_bgDoneCv;
    std::thread m_bgThread;
    bool m_bgStarted = false;
    bool m_bgStop = false;
    bool m_bgBusy = false;
    std::optional<BgFlushJob> m_pendingJob;
    QVector<BgFlushResult> m_completedResults;
};

} // namespace litetext
