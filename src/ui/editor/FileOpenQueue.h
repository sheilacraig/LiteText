#pragma once

#include "core/document/FileMetadata.h"
#include <QObject>
#include <QQueue>
#include <atomic>
#include <functional>
#include <thread>

namespace litetext {

class DocumentManager;
class IEditorView;

// 每个窗口只预读一份文件，避免多选打开时同时分配多个大文档。
class FileOpenQueue final : public QObject {
    Q_OBJECT
public:
    explicit FileOpenQueue(DocumentManager* docs, QObject* parent = nullptr);
    ~FileOpenQueue() override;
    using OnOpen = std::function<void(IEditorView*, bool alreadyOpen)>;
    using Prepare = std::function<void(FileLimits&, const std::atomic<bool>&)>;
    void enqueue(const QString& path, bool interactive, const FileLimits& limits, uint64_t reloadId = 0,
                 uint64_t version = 0, OnOpen onOpen = {}, Prepare prepare = {});
    void cancel();
    bool busy() const { return m_completing || m_worker.joinable() || !m_queue.isEmpty(); }

signals:
    void progress(const QString& label);
    void finished(const QString& path, bool opened);

private:
    struct Request {
        QString path;
        bool interactive;
        FileLimits limits;
        uint64_t reloadId;
        uint64_t version;
        OnOpen onOpen;
        Prepare prepare;
    };
    void startNext();
    DocumentManager* m_docs;
    QQueue<Request> m_queue;
    std::thread m_worker;
    bool m_completing = false;
    std::atomic<bool> m_cancelled{false};
};
} // namespace litetext
