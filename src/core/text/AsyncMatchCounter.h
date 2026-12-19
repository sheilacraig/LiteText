#pragma once

#include "core/async/SerialTaskQueue.h"

#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QVector>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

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

// 串行后台计数器：新请求取消旧请求，完成结果通过信号返回。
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
    static MatchCountResult executeCount(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag);
    void launchPending();

    SerialTaskQueue m_tasks;
    std::optional<MatchCountRequest> m_pending;
    bool m_running = false;
    std::shared_ptr<std::atomic<bool>> m_cancelCurrent;
    uint64_t m_nextJobId = 1;
};

} // namespace litetext

Q_DECLARE_METATYPE(litetext::MatchCountResult)
