#include "ReplaceOrchestrator.h"

#include <QElapsedTimer>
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
                              MatchCountRequest request, int64_t scopeEnd, bool selectionOnly) {
    cancel();
    m_document = document;
    m_searchable = searchable;
    m_docId = request.docId;
    m_version = request.docVersion;
    m_scopeEnd = scopeEnd;
    m_selectionOnly = selectionOnly;
    m_replacement = request.replacement.has_value();
    m_snapshot = std::move(request);
    m_snapshot.haystack.reserve(std::max<int64_t>(0, scopeEnd - m_snapshot.scopeStartOffset));
    setPhase(Phase::Snapshotting);
    if (m_replacement) emit statusChanged(tr("正在查找替换位置…"));
    m_timer.start(0);
}

void ReplaceOrchestrator::requestCancellation() {
    if (isApplying()) {
        setPhase(Phase::RollingBack);
        emit statusChanged(tr("正在恢复原文…"));
        m_timer.start(0);
    } else {
        cancel();
    }
}

void ReplaceOrchestrator::cancel() {
    if (m_phase != Phase::Idle) finish(false, tr("已取消替换，正文未改动"));
}

void ReplaceOrchestrator::finish(bool commit, const QString& message) {
    const bool replacing = isReplacing();
    if (isApplying()) {
        m_searchable->finishReplacement(commit, {m_selectionOnly, m_snapshot.scopeStartOffset, m_scopeEnd + (commit ? m_shift : 0)});
    }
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
    setPhase(Phase::Idle);
    if (replacing) emit replacementFinished(commit, count, growth, message);
}

void ReplaceOrchestrator::advanceTask() {
    if (m_phase == Phase::Idle) return;
    if (!targetIsCurrent()) {
        cancel();
        return;
    }
    QElapsedTimer slice;
    slice.start();
    switch (m_phase) {
    case Phase::RollingBack:
        do {
            if (m_searchable->rollbackReplacementSlice()) {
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
            auto& block = m_plan.blocks[m_nextBlock++];
            if (!m_searchable->applyReplacementBlock(block.start + m_shift, block.end + m_shift, block.bytes)) {
                finish(false, tr("写入失败，已撤销替换"));
                return;
            }
            m_shift += block.bytes.size() - (block.end - block.start);
            block.bytes.clear();
        }
        if (m_phase == Phase::RollingBack || m_nextBlock < m_plan.blocks.size()) {
            if (m_phase == Phase::Applying) emit progressChanged(static_cast<int>(100 * m_nextBlock / m_plan.blocks.size()));
            m_timer.start(0);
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
    if (m_phase != Phase::Planning || result.cancelled || result.jobId != m_jobId) return;
    if (!targetIsCurrent()) {
        cancel();
        return;
    }
    if (!isReplacing()) {
        finish(false, {});
        emit countFinished(result);
        return;
    }
    if (!result.error.isEmpty()) {
        finish(false, result.error);
    } else if (result.blocks.isEmpty()) {
        finish(false, tr("无匹配项"));
    } else if (!m_searchable || !m_searchable->beginReplacement(m_version)) {
        cancel();
    } else {
        m_plan = result;
        setPhase(Phase::Applying);
        m_timer.start(0);
    }
}

} // namespace litetext
