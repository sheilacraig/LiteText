#include "SerialTaskQueue.h"

#include <QDebug>
#include <QPointer>
#include <QThread>
#include <exception>
#include <utility>

namespace litetext {

class TaskWorker final : public QObject {
    Q_OBJECT
public:
    void execute(quint64 id, SerialTaskQueue::Task task) {
        bool ok = true;
        try {
            task();
        } catch (const std::exception& error) {
            qWarning() << "后台任务失败：" << error.what();
            ok = false;
        } catch (...) {
            qWarning() << "后台任务发生未知异常";
            ok = false;
        }
        task = {};
        emit completed(id, ok);
    }

signals:
    void completed(quint64 id, bool ok);
};

SerialTaskQueue::SerialTaskQueue(QObject* parent) : QObject(parent) {}

SerialTaskQueue::~SerialTaskQueue() {
    if (!m_worker) return;
    // 停止指令排在所有任务之后，工作线程不引用控制器或编辑器。
    QMetaObject::invokeMethod(m_worker, []() { QThread::currentThread()->quit(); }, Qt::QueuedConnection);
}

void SerialTaskQueue::ensureWorker() {
    if (m_worker) return;
    m_thread = new QThread;
    auto* worker = new TaskWorker;
    m_worker = worker;
    worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    connect(worker, &TaskWorker::completed, this, [this](quint64 id, bool ok) {
        auto completion = m_completions.take(id);
        QPointer<SerialTaskQueue> self(this);
        if (completion) completion(ok);
        if (self) emit taskFinished(id, ok);
    }, Qt::QueuedConnection);
    m_thread->start();
}

quint64 SerialTaskQueue::submit(Task task, Completion completion) {
    Q_ASSERT(QThread::currentThread() == thread());
    ensureWorker();
    const auto id = m_nextId++;
    m_completions.insert(id, std::move(completion));
    auto* worker = static_cast<TaskWorker*>(m_worker);
    QMetaObject::invokeMethod(worker, [worker, id, task = std::move(task)]() mutable {
        worker->execute(id, std::move(task));
    }, Qt::QueuedConnection);
    return id;
}

} // namespace litetext

#include "SerialTaskQueue.moc"
