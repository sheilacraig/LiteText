#pragma once

#include "AsyncMatchCounter.h"
#include "core/document/IDocument.h"
#include "core/document/ISearchableDocument.h"

#include <QTimer>

namespace litetext {

// 不依赖控件的快照、规划、提交与回滚状态机。
class ReplaceOrchestrator final : public QObject {
    Q_OBJECT
public:
    enum class Phase { Idle, Snapshotting, Planning, Applying, RollingBack };
    Q_ENUM(Phase)

    explicit ReplaceOrchestrator(QObject* parent = nullptr);
    ~ReplaceOrchestrator() override;
    void start(IDocument* document, ISearchableDocument* searchable,
               MatchCountRequest request, int64_t scopeEnd, bool selectionOnly = false,
               const MatchCountResult* prepared = nullptr);
    void requestCancellation();
    void cancel();
    Phase phase() const { return m_phase; }
    bool isReplacing() const { return m_phase != Phase::Idle && m_replacement; }
    bool isApplying() const { return m_phase == Phase::Applying || m_phase == Phase::RollingBack; }

signals:
    void phaseChanged(litetext::ReplaceOrchestrator::Phase phase);
    void countFinished(const litetext::MatchCountResult& result);
    void replacementFinished(bool committed, int64_t count, int64_t growth, const QString& message, bool noMatches);
    void statusChanged(const QString& message);
    void progressChanged(int percent);

private:
    void advanceTask();
    void acceptPlan(const MatchCountResult& result);
    void setPhase(Phase phase);
    void finish(bool commit, const QString& message, bool noMatches = false);
    bool targetIsCurrent() const;

    Phase m_phase = Phase::Idle;
    QMetaObject::Connection m_docDestroyed;
    QMetaObject::Connection m_searchDestroyed;
    uint64_t m_generation = 0;
    bool m_replacement = false;
    bool m_finishing = false;
    IDocument* m_document = nullptr;
    ISearchableDocument* m_searchable = nullptr;
    AsyncMatchCounter m_counter;
    QTimer m_timer;
    MatchCountRequest m_snapshot;
    int64_t m_scopeEnd = 0;
    bool m_selectionOnly = false;
    uint64_t m_docId = 0;
    uint64_t m_version = 0;
    uint64_t m_jobId = 0;
    MatchCountResult m_plan;
    qsizetype m_nextBlock = 0;
    int64_t m_shift = 0;
};

} // namespace litetext
