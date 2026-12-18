#pragma once

#include "core/document/FileMetadata.h"
#include <QObject>
#include <QQueue>
#include <atomic>
#include <thread>

namespace litetext {

class DocumentManager;

// 每个窗口只预读一份文件，避免多选打开时同时分配多个大文档。
class FileOpenQueue final : public QObject {
    Q_OBJECT
public:
    explicit FileOpenQueue(DocumentManager* docs, QObject* parent = nullptr);
    ~FileOpenQueue() override;
    void enqueue(const QString& path, bool interactive, const FileLimits& limits);
    void cancel();
    bool busy() const { return m_worker.joinable() || !m_queue.isEmpty(); }

signals:
    void progress(const QString& label);
    void finished(const QString& path, bool opened);

private:
    struct Request {
        QString path;
        bool interactive;
        FileLimits limits;
    };
    void startNext();
    DocumentManager* m_docs;
    QQueue<Request> m_queue;
    std::thread m_worker;
    std::atomic<bool> m_cancelled{false};
};
} // namespace litetext
