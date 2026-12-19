#include "AsyncMatchCounter.h"
#include "LiteralMatcher.h"
#include "core/document/FileMetadata.h"

#include <QCoreApplication>
#include <utility>

namespace litetext {
namespace {

// 密集命中按块合并，稀疏命中只保留改动区间。所有偏移均基于同一份 UTF-8 快照。
bool appendReplacement(const MatchCountRequest& req, MatchCountResult& out, int64_t start, int64_t end) {
    if (!req.replacement) return true;
    constexpr int64_t maxGap = 256;
    constexpr int64_t blockSize = 128 * 1024;
    out.growth += req.replacement->size() - (end - start);
    if (out.growth > FileLimits{}.maxFileBytes) {
        out.error = QCoreApplication::translate("AsyncMatchCounter", "单次替换增加的内容超过 100 MB，请缩小替换范围。");
        out.blocks.clear();
        return false;
    }
    if (out.blocks.isEmpty() || start - out.blocks.back().end > maxGap ||
        end - out.blocks.back().start > blockSize || out.blocks.back().bytes.size() >= blockSize) {
        if (!out.blocks.isEmpty()) out.blocks.back().bytes.squeeze();
        out.blocks.push_back({start, start, {}});
    }
    auto& block = out.blocks.back();
    block.bytes.append(req.haystack.constData() + (block.end - req.scopeStartOffset), start - block.end);
    block.bytes.append(*req.replacement);
    block.end = end;
    return true;
}

} // namespace

AsyncMatchCounter::AsyncMatchCounter(QObject* parent) : QObject(parent) {
    initializeLiteralMatching();
    qRegisterMetaType<litetext::MatchCountResult>("litetext::MatchCountResult");
}

AsyncMatchCounter::~AsyncMatchCounter() { cancel(); }

uint64_t AsyncMatchCounter::startCount(MatchCountRequest request) {
    cancel();
    const uint64_t id = m_nextJobId++;
    request.jobId = id;
    // 工作线程只接收正在运行的一份快照，其余请求仅保留最新一份。
    m_pending = std::move(request);
    launchPending();
    return id;
}

void AsyncMatchCounter::launchPending() {
    if (m_running || !m_pending) return;
    auto request = std::move(*m_pending);
    m_pending.reset();
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_cancelCurrent = cancelled;
    auto result = std::make_shared<MatchCountResult>();
    result->jobId = request.jobId;
    result->docId = request.docId;
    result->docVersion = request.docVersion;
    m_running = true;
    m_tasks.submit([request = std::move(request), cancelled, result]() {
        if (!cancelled->load(std::memory_order_relaxed)) *result = executeCount(request, *cancelled);
    }, [this, cancelled, result](bool ok) {
        m_running = false;
        const bool deliver = !cancelled->load(std::memory_order_relaxed) && !result->cancelled;
        if (!ok) result->error = tr("后台统计失败，正文未更改。");
        launchPending();
        if (deliver) emit countFinished(*result);
    });
}

void AsyncMatchCounter::cancel() {
    if (m_cancelCurrent) m_cancelCurrent->store(true, std::memory_order_relaxed);
    m_pending.reset();
}

MatchCountResult AsyncMatchCounter::executeCount(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag) {
    MatchCountResult out;
    out.jobId = req.jobId;
    out.docId = req.docId;
    out.docVersion = req.docVersion;
    const QByteArray query = req.query.toUtf8();
    scanLiteralMatches(req.haystack, query, req.matchCase, [&](int64_t start, int64_t end) {
        ++out.totalMatches;
        const auto absStart = req.scopeStartOffset + start;
        const auto absEnd = req.scopeStartOffset + end;
        if (!appendReplacement(req, out, absStart, absEnd)) return false;
        if (absStart == req.currentSelStart && absEnd == req.currentSelEnd) out.currentIndex = out.totalMatches;
        return true;
    }, &cancelFlag);
    out.cancelled = cancelFlag.load(std::memory_order_relaxed);
    return out;
}

} // namespace litetext
