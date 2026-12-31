#pragma once

#include <QCloseEvent>
#include <QPushButton>
#include <QEventLoop>
#include <QProgressDialog>
#include <atomic>

namespace litetext::data {

// 取消只发送停止请求。工作线程退出写入区后才允许调用者继续或再次运行。
class TaskProgress final : public QProgressDialog {
public:
    TaskProgress(const QString& label, int maximum, QWidget* parent, std::atomic<bool>& stop)
        : QProgressDialog(label, QStringLiteral("取消"), 0, maximum, parent), m_stop(stop) {
        setWindowModality(Qt::ApplicationModal);
        setAutoClose(false);
        setAutoReset(false);
        connect(this, &QProgressDialog::canceled, this, &TaskProgress::requestStop);
    }

    bool waitForTask() {
        if (!m_finished) show();
        if (!m_finished) m_loop.exec();
        if (!m_finished) m_stop = true;
        return m_finished && !m_stop;
    }

    bool isFinished() const { return m_finished; }

    void complete() {
        m_finished = true;
        m_loop.quit();
        hide();
    }

    void reject() override { requestStop(); }

protected:
    void closeEvent(QCloseEvent* event) override {
        event->ignore();
        requestStop();
    }

private:
    void requestStop() {
        if (m_finished) return;
        m_stop = true;
        setLabelText(QStringLiteral("正在取消…"));
        if (auto* button = findChild<QPushButton*>()) button->setEnabled(false);
        show();
    }

    std::atomic<bool>& m_stop;
    QEventLoop m_loop;
    bool m_finished = false;
};

} // namespace litetext::data
