#include "FileOpenQueue.h"
#include "ScintillaEditorView.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include "ILoader.h"

#include <QFileInfo>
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

void FileOpenQueue::enqueue(const QString& path, bool interactive, const FileLimits& limits) {
    if (path.isEmpty()) return;
    m_queue.enqueue({path, interactive, limits});
    if (!m_worker.joinable()) startNext();
}

void FileOpenQueue::cancel() {
    m_cancelled = true;
    m_queue.clear();
}

void FileOpenQueue::startNext() {
    while (!m_queue.isEmpty()) {
        const Request req = m_queue.dequeue();
        if (m_docs->activateIfOpen(req.path)) {
            emit finished(req.path, true);
            continue;
        }
        m_cancelled = false;
        const QString name = QFileInfo(req.path).fileName();
        emit progress(QStringLiteral("检查 %1").arg(name));
        const QFont font(m_docs->appSettings().fontFamily, m_docs->appSettings().fontSizePt);
        m_worker = std::thread([this, req, name, font]() {
            PreflightResult pre;
            std::shared_ptr<Scintilla::ILoader> loader;
            try {
                pre = TextCodec::inspect(req.path, req.limits, &m_cancelled);
                if (pre.error == OpenError::None && !m_cancelled) {
                    loader = ScintillaDocument::createLoader(pre.payloadBytes + 64);
                }
            } catch (const std::bad_alloc&) {
                pre.error = OpenError::CannotOpen;
                pre.errorMessage = QStringLiteral("内存不足，未打开文件。");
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
                            QString sample;
                            for (QChar ch : prefix) {
                                if (ch.unicode() >= 128) sample += ch;
                                if (sample.size() >= 128 && !ch.isHighSurrogate()) break;
                            }
                            if (!sample.isEmpty()) (void)QFontMetricsF(font).horizontalAdvance(sample);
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
            QMetaObject::invokeMethod(this, [this, req, loader, pre]() {
                m_worker.join();
                bool opened = false;
                if (!m_cancelled) {
                    opened = m_docs->openFile(req.path, req.interactive, req.limits, [&](IEditorView* view) {
                        if (pre.error != OpenError::None) return pre;
                        auto* ed = dynamic_cast<ScintillaEditorView*>(view);
                        const auto doc = reinterpret_cast<intptr_t>(loader->ConvertToDocument());
                        if (!ed || !doc || FileIO::queryDiskMeta(req.path) != pre.diskMeta) {
                            auto failed = pre;
                            failed.error = OpenError::CannotOpen;
                            failed.errorMessage = QStringLiteral("载入失败或文件已被修改，请重新打开。");
                            return failed;
                        }
                        return ed->scintillaDocument()->attachLoadedFile(req.path, pre, doc);
                    }) != nullptr;
                }
                emit finished(req.path, opened);
                if (!m_worker.joinable()) startNext();
            }, Qt::QueuedConnection);
        });
        return;
    }
    emit progress({});
}

} // namespace litetext
