#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

namespace litetext {

struct MatchCountRequest {
    uint64_t jobId = 0;
    uint64_t docId = 0;
    uint64_t docVersion = 0;
    QByteArray haystack;
    int64_t scopeStartOffset = 0;
    QString query;
    bool matchCase = false;
    int64_t currentSelStart = -1;
    int64_t currentSelEnd = -1;
    std::optional<QByteArray> replacement;
};

struct ReplacementBlock {
    int64_t start = 0;
    int64_t end = 0;
    QByteArray bytes;
};

struct MatchCountResult {
    uint64_t jobId = 0;
    uint64_t docId = 0;
    uint64_t docVersion = 0;
    int64_t totalMatches = 0;
    QVector<ReplacementBlock> blocks;
    int64_t growth = 0;
    QString error;
    int64_t currentIndex = 0; // 1-based index if current selection matches a hit
    bool cancelled = false;
};

// Dedicated single-worker cooperative-cancellable match counter.
// Sleeps on condition_variable with zero CPU usage when idle; cancels in-flight scans in < 1 ms.
class AsyncMatchCounter : public QObject {
    Q_OBJECT
public:
    explicit AsyncMatchCounter(QObject* parent = nullptr);
    ~AsyncMatchCounter() override;

    // Cancels any previous job and schedules a new count asynchronously. Returns assigned jobId.
    uint64_t startCount(MatchCountRequest request);
    void cancel();

signals:
    void countFinished(const litetext::MatchCountResult& result);

private:
    void ensureWorkerStarted();
    void workerLoop();
    static MatchCountResult executeCount(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag);

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::optional<MatchCountRequest> m_pending;
    std::atomic<bool> m_cancelCurrent{false};
    bool m_stopWorker = false;
    bool m_workerStarted = false;
    std::thread m_worker;
    uint64_t m_nextJobId = 1;
};

} // namespace litetext

Q_DECLARE_METATYPE(litetext::MatchCountResult)
