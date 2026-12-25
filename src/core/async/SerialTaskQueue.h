#pragma once

#include <QHash>
#include <QObject>
#include <functional>

class QThread;

namespace litetext {

// 工作按提交顺序执行；完成通知只在队列对象所属线程派发。
// 销毁队列不会等待 IO，已提交任务独立完成，未派发的回调自动失效。
class SerialTaskQueue final : public QObject {
    Q_OBJECT
public:
    using Task = std::function<void()>;
    using Completion = std::function<void(bool)>;

    explicit SerialTaskQueue(QObject* parent = nullptr);
    ~SerialTaskQueue() override;

    quint64 submit(Task task, Completion completion = {});
    bool isBusy() const { return !m_completions.isEmpty(); }
    // 在窗口及其队列销毁后、应用对象销毁前调用，不依赖主事件循环。
    static void waitForRetiredWorkers();

signals:
    void taskFinished(quint64 taskId, bool ok);

private:
    void ensureWorker();

    QThread* m_thread = nullptr;
    QObject* m_worker = nullptr;
    quint64 m_nextId = 1;
    QHash<quint64, Completion> m_completions;
};

} // namespace litetext
