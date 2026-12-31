#include "ReplaceOrchestrator.h"
#include "core/document/FileMetadata.h"

#include <QElapsedTimer>
#include <QPointer>
#include <algorithm>
#include <utility>

namespace litetext {

namespace {
constexpr int kSliceBudgetMs = 3;
constexpr int64_t kSnapshotChunkBytes = 512 * 1024;
}

ReplaceOrchestrator::ReplaceOrchestrator(QObject* parent) : QObject(parent) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ReplaceOrchestrator::advanceTask);
    connect(&m_counter, &AsyncMatchCounter::countFinished, this, &ReplaceOrchestrator::acceptPlan);
}

ReplaceOrchestrator::~ReplaceOrchestrator() { cancel(); }

void ReplaceOrchestrator::setPhase(Phase phase) {
    m_phase = phase;
    emit phaseChanged(phase);
}

bool ReplaceOrchestrator::targetIsCurrent() const {
    return m_document && m_document->docId() == m_docId && m_document->contentVersion() == m_version;
}

void ReplaceOrchestrator::start(IDocument* document, ISearchableDocument* searchable,
                              MatchCountRequest request, int64_t scopeEnd, bool selectionOnly, const MatchCountResult* prepared) {
    QPointer<ReplaceOrchestrator> self(this);
    cancel();
    if (!self || m_phase != Phase::Idle || !document) return;
    const auto generation = ++m_generation;
    auto destroyed = [this] {
        m_document = nullptr;
        m_searchable = nullptr;
        if (m_phase != Phase::Idle)
            finish(false, isReplacing() ? tr("已取消替换，正文未改动") : tr("文档已变化，操作已停止"));
    };
    auto* owner = dynamic_cast<QObject*>(document);
    auto* searchOwner = dynamic_cast<QObject*>(searchable);
    if (owner) m_docDestroyed = connect(owner, &QObject::destroyed, this, destroyed);
    if (searchOwner && searchOwner != owner)
        m_searchDestroyed = connect(searchOwner, &QObject::destroyed, this, destroyed);
    m_document = document;
    m_searchable = searchable;
    m_docId = request.docId;
    m_version = request.docVersion;
    m_scopeEnd = scopeEnd;
    m_selectionOnly = selectionOnly;
    m_replacement = request.replacement.has_value();
    m_snapshot = std::move(request);
    if (prepared) {
        m_jobId = prepared->jobId;
        setPhase(Phase::Planning);
        if (self && generation == m_generation) acceptPlan(*prepared);
        return;
    }
    setPhase(Phase::Snapshotting);
    if (!self || generation != m_generation) return;
    try {
        m_snapshot.haystack.reserve(std::max<int64_t>(0, scopeEnd - m_snapshot.scopeStartOffset));
    } catch (const std::bad_alloc&) {
        return finish(false, tr("内存不足，无法读取完整选区。"));
    }
    if (m_replacement) emit statusChanged(tr("正在查找替换位置…"));
    if (self && generation == m_generation) m_timer.start(0);
}

void ReplaceOrchestrator::requestCancellation() {
    if (m_finishing || m_phase == Phase::RollingBack) return;
    if (m_phase == Phase::Applying) {
        QPointer<ReplaceOrchestrator> self(this);
        setPhase(Phase::RollingBack);
        if (!self || m_phase != Phase::RollingBack) return;
        emit statusChanged(tr("正在恢复原文…"));
        if (self && m_phase == Phase::RollingBack) m_timer.start(0);
    } else {
        cancel();
    }
}

void ReplaceOrchestrator::cancel() {
    if (m_phase != Phase::Idle)
        finish(false, isReplacing() ? tr("已取消替换，正文未改动") : QString());
}

void ReplaceOrchestrator::finish(bool commit, const QString& message, bool noMatches) {
    if (m_finishing) return;
    m_finishing = true;
    const bool replacing = isReplacing();
    const bool counting = m_phase != Phase::Idle && !replacing;
    const auto docId = m_docId;
    const auto version = m_version;
    QPointer<ReplaceOrchestrator> self(this);
    auto* target = isApplying() ? m_searchable : nullptr;
    const SearchScope scope{m_selectionOnly, m_snapshot.scopeStartOffset, m_scopeEnd + (commit ? m_shift : 0)};
    disconnect(m_docDestroyed);
    disconnect(m_searchDestroyed);
    const auto generation = ++m_generation;
    const auto count = commit ? m_plan.totalMatches : 0;
    const auto growth = commit ? m_shift : 0;
    m_timer.stop();
    m_counter.cancel();
    m_jobId = 0;
    m_snapshot = {};
    m_plan = {};
    m_document = nullptr;
    m_searchable = nullptr;
    m_shift = 0;
    m_nextBlock = 0;
    // 恢复选区时会同步发出文档通知。保持应用状态，避免在回调中丢失原选区或再次结束替换。
    if (target) target->finishReplacement(commit, scope);
    if (!self || generation != m_generation) return;
    m_finishing = false;
    m_replacement = false;
    setPhase(Phase::Idle);
    if (!self || generation != m_generation) return;
    if (replacing) {
        emit replacementFinished(commit, count, growth, message, noMatches);
    } else if (counting && !message.isEmpty()) {
        MatchCountResult aborted;
        aborted.docId = docId;
        aborted.docVersion = version;
        aborted.error = message;
        aborted.cancelled = true;
        emit countFinished(aborted);
    }
}

void ReplaceOrchestrator::advanceTask() {
    if (m_phase == Phase::Idle) return;
    if (!targetIsCurrent()) {
        finish(false, isReplacing() ? tr("已取消替换，正文未改动") : tr("文档已变化，操作已停止"));
        return;
    }
    QPointer<ReplaceOrchestrator> self(this);
    const auto generation = m_generation;
    QElapsedTimer slice;
    slice.start();
    switch (m_phase) {
    case Phase::RollingBack:
        do {
            const bool done = m_searchable->rollbackReplacementSlice();
            if (!self || generation != m_generation) return;
            if (done) {
                cancel();
                return;
            }
        } while (slice.elapsed() < kSliceBudgetMs);
        m_timer.start(0);
        break;
    case Phase::Snapshotting: {
        int64_t pos = m_snapshot.scopeStartOffset + m_snapshot.haystack.size();
        while (pos < m_scopeEnd && slice.elapsed() < kSliceBudgetMs) {
            const auto length = std::min(kSnapshotChunkBytes, m_scopeEnd - pos);
            const auto chunk = m_document->readRange(pos, length);
            if (!self || generation != m_generation) return;
            if (chunk.size() != length) {
                finish(false, tr("无法读取完整选区，已取消"));
                return;
            }
            m_snapshot.haystack.append(chunk);
            pos += length;
        }
        if (pos < m_scopeEnd) {
            m_timer.start(0);
        } else {
            // 保留范围元数据，正文交给工作队列后立即释放本地引用。
            auto request = m_snapshot;
            m_snapshot.haystack.clear();
            m_jobId = m_counter.startCount(std::move(request));
            setPhase(Phase::Planning);
        }
        break;
    }
    case Phase::Applying:
        while (m_phase == Phase::Applying && m_nextBlock < m_plan.blocks.size() && slice.elapsed() < kSliceBudgetMs) {
            auto block = std::move(m_plan.blocks[m_nextBlock++]);
            const bool applied = m_searchable->applyReplacementBlock(block.start + m_shift, block.end + m_shift, block.bytes);
            if (!self || generation != m_generation) return;
            if (!applied) {
                finish(false, tr("写入失败，已撤销替换"));
                return;
            }
            m_shift += block.bytes.size() - (block.end - block.start);
        }
        if (m_phase == Phase::Idle) return;
        if (m_phase == Phase::RollingBack || m_nextBlock < m_plan.blocks.size()) {
            if (m_phase == Phase::Applying) emit progressChanged(static_cast<int>(100 * m_nextBlock / m_plan.blocks.size()));
            if (self && generation == m_generation) m_timer.start(0);
        } else {
            finish(true, tr("已替换 %1 处").arg(m_plan.totalMatches));
        }
        break;
    case Phase::Planning:
    case Phase::Idle:
        break;
    }
}

void ReplaceOrchestrator::acceptPlan(const MatchCountResult& result) {
    if (m_phase != Phase::Planning || result.jobId != m_jobId) return;
    if (result.cancelled) return finish(false, isReplacing() ? tr("已取消替换，正文未改动") : tr("已取消计数"));
    if (!targetIsCurrent()) {
        finish(false, isReplacing() ? tr("已取消替换，正文未改动") : tr("文档已变化，操作已停止"));
        return;
    }
    QPointer<ReplaceOrchestrator> self(this);
    const auto generation = m_generation;
    if (!isReplacing()) {
        finish(false, {});
        if (self && m_generation == generation + 1) emit countFinished(result);
        return;
    }
    if (!result.error.isEmpty()) {
        finish(false, result.error);
    } else if (result.growth > FileLimits::regularBytes - m_document->byteLength()) {
        finish(false, tr("替换后文档超过 100 MB，请缩小范围"));
    } else if (result.blocks.isEmpty()) {
        finish(false, tr("无匹配项"), true);
    } else {
        auto* target = m_searchable;
        QPointer<QObject> owner(dynamic_cast<QObject*>(target));
        const bool tracked = bool(owner);
        const bool began = target && target->beginReplacement(m_version);
        if (!self || generation != m_generation) {
            if (began && (!tracked || owner)) target->finishReplacement(false, {});
            return;
        }
        if (!began) return cancel();
        m_plan = result;
        setPhase(Phase::Applying);
        if (self && generation == m_generation) m_timer.start(0);
    }
}

} // namespace litetext
