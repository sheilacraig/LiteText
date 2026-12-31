#include "FileOpenQueue.h"
#include "ScintillaEditorView.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include "ILoader.h"

#include <QFileInfo>
#include <QPointer>
#include <QFontMetricsF>
#include <QStringDecoder>
#include <algorithm>
#include <memory>

namespace litetext {

FileOpenQueue::FileOpenQueue(DocumentManager* docs, QObject* parent)
    : QObject(parent), m_docs(docs) {}

FileOpenQueue::~FileOpenQueue() {
    cancel();
    if (m_worker.joinable()) m_worker.join();
}

void FileOpenQueue::enqueue(const QString& path, bool interactive, const FileLimits& limits, uint64_t reloadId,
                            uint64_t version, OnOpen onOpen, Prepare prepare) {
    if (path.isEmpty()) return;
    m_queue.enqueue({path, interactive, limits, reloadId, version, std::move(onOpen), std::move(prepare)});
    if (!m_completing && !m_worker.joinable()) startNext();
}

void FileOpenQueue::cancel() {
    m_cancelled = true;
    m_queue.clear();
}

void FileOpenQueue::startNext() {
    QPointer<FileOpenQueue> self(this);
    m_completing = true;
    while (!m_queue.isEmpty()) {
        const Request req = m_queue.dequeue();
        auto* activated = !req.prepare && !req.reloadId && req.limits.sliceLength <= 0 ? m_docs->activateIfOpen(req.path) : nullptr;
        if (!self) return;
        if (activated) {
            if (req.onOpen) req.onOpen(activated, true);
            if (!self) return;
            emit finished(req.path, true);
            if (!self) return;
            continue;
        }
        m_cancelled = false;
        const QString name = QFileInfo(req.path).fileName();
        emit progress(QStringLiteral("检查 %1").arg(name));
        if (!self) return;
        if (m_cancelled) continue;
        m_worker = std::thread([this, req, name]() {
            PreflightResult pre;
            std::shared_ptr<Scintilla::ILoader> loader;
            QString sample;
            try {
                auto limits = req.limits;
                if (req.prepare) req.prepare(limits, m_cancelled);
                pre = TextCodec::inspect(req.path, limits, &m_cancelled);
                if (pre.error == OpenError::None && !m_cancelled) {
                    loader = ScintillaDocument::createLoader(pre.payloadBytes + 64);
                }
                if (loader && !m_cancelled) {
                    QString error;
                    int64_t received = 0;
                    int nextPercent = 0;
                    const auto loadChunk =
                        [&](const char* bytes, int count) {
                            if (received == 0 && pre.maxLineBytes > ScintillaDocument::kLongLineThreshold) {
                                // 仅预热首块中的少量非 ASCII 字形，避免首次滚到稀有字符时同步查找回退字体。
                                QStringDecoder decoder(QStringDecoder::Utf8);
                                const QString prefix = decoder(QByteArrayView(bytes, std::min(count, 64 * 1024)));
                                for (QChar ch : prefix) {
                                    if (ch.unicode() >= 128) sample += ch;
                                    if (sample.size() >= 128 && !ch.isHighSurrogate()) break;
                                }
                            }
                            received += count;
                            if (received > pre.payloadBytes || loader->AddData(bytes, count) != SC_STATUS_OK) return false;
                            const int percent = static_cast<int>(100 * received / pre.payloadBytes);
                            if (percent >= nextPercent) {
                                nextPercent = percent + 10;
                                QMetaObject::invokeMethod(this, [this, name, percent]() {
                                    if (!m_cancelled) emit progress(QStringLiteral("打开 %1 %2%").arg(name).arg(percent));
                                }, Qt::QueuedConnection);
                            }
                            return !m_cancelled;
                        };
                    const bool ok = pre.prepared
                        ? (pre.initialUtf8.isEmpty() || loadChunk(pre.initialUtf8.constData(), int(pre.initialUtf8.size())))
                        : FileIO::streamReadPayload(req.path, pre.encoding.hasBom, loadChunk, &error, &m_cancelled);
                    if (!ok || received != pre.payloadBytes || FileIO::queryDiskMeta(req.path) != pre.diskMeta) {
                        pre.error = OpenError::CannotOpen;
                        pre.errorMessage = error.isEmpty()
                            ? QStringLiteral("文件在读取期间发生变化或无法完整载入，请重新打开。") : error;
                    }
                }
            } catch (const std::bad_alloc&) {
                pre.error = OpenError::CannotOpen;
                pre.errorMessage = QStringLiteral("内存不足，未打开文件。");
            } catch (...) {
                pre.error = OpenError::CannotOpen;
                pre.errorMessage = QStringLiteral("读取文件失败，未修改当前文档。");
            }
            if (!pre.paged) pre.initialUtf8=QByteArray();
            QMetaObject::invokeMethod(this, [this, req, loader=std::move(loader), pre=std::move(pre), sample=std::move(sample)]() {
                QPointer<FileOpenQueue> guard(this);
                m_worker.join();
                bool opened = false;
                if (!m_cancelled) {
                    if (!sample.isEmpty()) {
                        const auto& settings = m_docs->appSettings();
                        (void)QFontMetricsF(QFont(settings.fontFamily, settings.fontSizePt)).horizontalAdvance(sample);
                    }
                    bool attached = false;
                    const auto attach = [&](IEditorView* view) {
                        attached = true;
                        if (pre.error != OpenError::None) return pre;
                        auto* ed = dynamic_cast<ScintillaEditorView*>(view);
                        if (!ed || !loader || FileIO::queryDiskMeta(req.path) != pre.diskMeta) {
                            auto failed = pre;
                            failed.error = OpenError::CannotOpen;
                            failed.errorMessage = QStringLiteral("载入失败或文件已被修改，请重新打开。");
                            return failed;
                        }
                        return ed->scintillaDocument()->attachLoadedFile(req.path, pre,
                            reinterpret_cast<intptr_t>(loader->ConvertToDocument()));
                    };
                    if (req.reloadId) {
                        opened = m_docs->reloadPrepared(req.path, req.reloadId, req.version, attach);
                    } else {
                        auto* view = m_docs->openFile(req.path, req.interactive, req.limits, attach);
                        opened = view != nullptr;
                        if (guard && req.onOpen) req.onOpen(view, opened && !attached);
                    }
                }
                if (!guard) return;
                emit finished(req.path, opened);
                if (guard) startNext();
            }, Qt::QueuedConnection);
        });
        return;
    }
    m_completing = false;
    emit progress({});
}

} // namespace litetext
