#pragma once

#include "core/async/SerialTaskQueue.h"
#include "core/document/IDocument.h"

#include <QTimer>
#include <QVector>
#include <functional>
#include <memory>
#include <optional>

namespace litetext {

class PagedFile;

struct SaveRequest {
    uint64_t docId = 0;
    uint64_t version = 0;
    QString targetPath;
    QString oldPath;
    bool interactive = false;
    bool saveAs = false;
    bool writeBom = false;
    bool allowHardLinkBreak = false;
    QString encoding = QStringLiteral("UTF-8");
    std::optional<FileDiskMeta> expectedDiskMeta;
};

struct SaveSnapshot {
    SaveRequest request;
    QVector<QByteArray> chunks;
    std::shared_ptr<const PagedFile> paged;
    int64_t capturedBytes = 0;
};

// 正文只在界面线程分片读取；工作线程独立持有快照并完成原子写盘。
class SaveController final : public QObject {
    Q_OBJECT
public:
    using DocumentProvider = std::function<IDocument*()>;
    using Writer = std::function<SaveResult(const SaveSnapshot&)>;

    explicit SaveController(QObject* parent = nullptr);
    bool start(SaveRequest request, DocumentProvider provider);
    bool busy() const { return m_snapshot || m_writing; }
    bool setWriter(Writer writer);
    static SaveResult writeSnapshot(const SaveSnapshot& snapshot);

signals:
    void finished(const litetext::SaveRequest& request, const litetext::SaveResult& result);

private:
    void advanceSnapshot();
    QTimer m_timer;
    SerialTaskQueue m_tasks;
    DocumentProvider m_document;
    Writer m_writer;
    std::shared_ptr<SaveSnapshot> m_snapshot;
    bool m_writing = false;
};

} // namespace litetext
