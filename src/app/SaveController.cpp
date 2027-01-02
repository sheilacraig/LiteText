#include "SaveController.h"
#include "core/document/IPagedDocument.h"
#include "core/io/FileIO.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"

#include <QElapsedTimer>
#include <algorithm>
#include <utility>

namespace litetext {

SaveController::SaveController(QObject* parent) : QObject(parent), m_writer(writeSnapshot) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &SaveController::advanceSnapshot);
}

bool SaveController::setWriter(Writer writer) {
    if (busy()) return false;
    m_writer = writer ? std::move(writer) : Writer(writeSnapshot);
    return true;
}

bool SaveController::start(SaveRequest request, DocumentProvider provider) {
    if (busy()) return false;
    m_snapshot = std::make_shared<SaveSnapshot>();
    m_snapshot->request = std::move(request);
    m_document = std::move(provider);
    m_timer.start(0);
    return true;
}

void SaveController::advanceSnapshot() {
    if (!m_snapshot) return;
    auto* doc = m_document ? m_document() : nullptr;
    const auto fail = [this](const QString& message) {
        const auto request = m_snapshot->request;
        m_snapshot.reset();
        m_document = {};
        emit finished(request, {SaveError::WriteFailed, message, {}});
    };
    if (!doc || doc->docId() != m_snapshot->request.docId || doc->isApplyingReplacement())
        return fail(tr("文档不可用，已取消保存。"));
    if (doc->isImeComposing())
        return fail(tr("请先完成或取消输入法组词后再保存。"));
    // 输入继续发生时重建尚未提交的快照，绝不把不同版本的分块混在一起。
    if (doc->contentVersion() != m_snapshot->request.version) {
        m_snapshot->request.version = doc->contentVersion();
        m_snapshot->chunks.clear();
        m_snapshot->capturedBytes = 0;
    }
    m_snapshot->request.encoding = doc->encoding().name;
    m_snapshot->request.writeBom = doc->encoding().hasBom;
    if (doc->isPaged()) {
        const auto* paged = dynamic_cast<const IPagedDocument*>(doc);
        m_snapshot->paged = paged ? paged->pagedSnapshot() : nullptr;
        if (!m_snapshot->paged || !m_snapshot->paged->valid() || m_snapshot->request.encoding != "UTF-8")
            return fail(tr("分页快照无效或编码不受支持，已取消保存。"));
    }
    QElapsedTimer slice;
    slice.start();
    const auto length = m_snapshot->paged ? 0 : doc->byteLength();
    try {
        while (m_snapshot->capturedBytes < length && slice.elapsed() < 3) {
            const auto count = std::min<int64_t>(256 * 1024, length - m_snapshot->capturedBytes);
            auto chunk = doc->readRange(m_snapshot->capturedBytes, count);
            if (chunk.size() != count) return fail(tr("无法读取完整正文，已取消保存。"));
            m_snapshot->chunks.push_back(std::move(chunk));
            m_snapshot->capturedBytes += count;
        }
    } catch (const std::bad_alloc&) {
        return fail(tr("内存不足，无法生成保存快照，已取消保存。"));
    }
    if (m_snapshot->capturedBytes < length) {
        m_timer.start(0);
        return;
    }
    doc->captureSaveMetadata();
    auto snapshot = std::exchange(m_snapshot, {});
    m_document = {};
    m_writing = true;
    auto result = std::make_shared<SaveResult>();
    const auto request = snapshot->request;
    m_tasks.submit([snapshot, result, writer = m_writer]() { *result = writer(*snapshot); },
        [this, request, result](bool ok) {
            m_writing = false;
            if (!ok) *result = {SaveError::WriteFailed, tr("后台保存失败，正文仍保留在编辑器中。"), {}};
            emit finished(request, *result);
        });
}

SaveResult SaveController::writeSnapshot(const SaveSnapshot& snapshot) {
    if (snapshot.paged && (!snapshot.paged->valid() || snapshot.request.encoding != "UTF-8"))
        return {SaveError::WriteFailed, tr("分页快照无效或编码不受支持，已取消保存。"), {}};
    if (snapshot.request.encoding != QStringLiteral("UTF-8"))
        return TextCodec::save(snapshot.request.targetPath, snapshot.request.encoding, snapshot.request.writeBom,
            snapshot.request.expectedDiskMeta ? &*snapshot.request.expectedDiskMeta : nullptr, snapshot.chunks, {},
            snapshot.request.allowHardLinkBreak);
    return FileIO::atomicSave(snapshot.request.targetPath, snapshot.request.writeBom,
        snapshot.request.expectedDiskMeta ? &*snapshot.request.expectedDiskMeta : nullptr,
        [&snapshot](const auto& write) {
            if (snapshot.paged) return snapshot.paged->stream(0, snapshot.paged->size, write);
            for (const auto& chunk : snapshot.chunks) {
                if (!write(chunk.constData(), static_cast<int>(chunk.size()))) return false;
            }
            return true;
        }, {}, snapshot.request.allowHardLinkBreak);
}

} // namespace litetext
