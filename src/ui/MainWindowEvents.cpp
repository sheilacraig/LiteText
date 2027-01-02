#include "MainWindow.h"
#include "WorkspaceController.h"
#include "app/AiController.h"
#include "app/DocumentManager.h"
#include "app/IUserInteraction.h"
#include "data/DataTools.h"
#include "LocalFileDrop.h"
#include "ui/editor/EditorTools.h"
#include "ui/widgets/FindReplaceBar.h"
#include "ui/widgets/QtUserInteraction.h"
#include <QCloseEvent>
#include <QAbstractButton>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMenuBar>
#include <QPushButton>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <utility>

namespace litetext {

void MainWindow::setClosePending(bool pending) {
    centralWidget()->setEnabled(!pending);
    menuBar()->setEnabled(!pending);
    m_mainToolBar->setEnabled(!pending);
    m_styleToolBar->setEnabled(!pending);
    if (pending) {
        const auto disable = [this](QWidget* widget) {
            m_closeWidgetStates.append({widget, widget->isEnabled()});
            widget->setEnabled(false);
        };
        for (auto* dock : findChildren<QDockWidget*>()) disable(dock);
        for (auto* button : statusBar()->findChildren<QAbstractButton*>()) {
            if (button != m_cancelClose) disable(button);
        }
    } else {
        for (const auto& [widget, enabled] : std::as_const(m_closeWidgetStates)) {
            if (widget) widget->setEnabled(enabled);
        }
        m_closeWidgetStates.clear();
    }
    m_cancelClose->setVisible(pending);
    m_drafts->setAutomaticFlushEnabled(!pending);
}

void MainWindow::resetClose(const QString& message) {
    m_closeRequest = 0;
    m_closePhase = ClosePhase::Idle;
    m_docs->cancelCloseAll();
    m_workspace->cancelClose();
    setClosePending(false);
    if (!message.isEmpty()) statusBar()->showMessage(message, 5000);
    emit closeFinished(false);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (m_closePhase == ClosePhase::Ready) {
        event->accept();
        emit closeFinished(true);
        return;
    }
    event->ignore();
    if (m_closePhase != ClosePhase::Idle) return;
    if (data::hasActiveDiskWrite(this)) {
        statusBar()->showMessage(tr("目录批量写入正在进行，请等待完成或停止后再关闭窗口。"), 5000);
        return;
    }
    m_workspace->beginClose();
    cancelFileOpen();
    data::cancelBackgroundTasks(this);
    m_findBar->cancelReplacement();
    m_tools->cancelTextJob();
    m_docs->beginCloseAll();
    setClosePending(true);
    if (m_docs->isSaving()) {
        m_closePhase = ClosePhase::WaitingForSave;
        statusBar()->showMessage(tr("正在保存文件，完成后关闭窗口…"));
        return;
    }
    beginCloseFlush();
}

void MainWindow::beginCloseFlush() {
    if (m_drafts->isEnabled()) {
        m_closePhase = ClosePhase::Flushing;
        statusBar()->showMessage(tr("正在保存草稿，完成后关闭窗口…"));
        m_closeRequest = m_drafts->requestFlush();
    } else {
        confirmClose(true);
    }
}

void MainWindow::handleCloseFlush(quint64 requestId, bool ok) {
    if (requestId != m_closeRequest || !m_closeRequest) return;
    m_closeRequest = 0;
    if (!ok && m_drafts->isFlushing()) {
        resetClose(tr("草稿保存尚未完成，窗口保持打开，请稍后重试"));
        return;
    }
    if (m_closePhase == ClosePhase::Flushing) {
        confirmClose(ok);
    } else if (m_closePhase == ClosePhase::Draining) {
        if (!ok) {
            bool quit = false;
            if (m_activeUserInteraction &&
                (isVisible() || m_activeUserInteraction != static_cast<IUserInteraction*>(m_userInteraction.get()))) {
                QPointer<MainWindow> self(this);
                quit = m_activeUserInteraction->askConfirm(
                    tr("草稿或标注未能保存完成"),
                    tr("无法写入或清理临时草稿目录（目录可能只读、不可访问或磁盘已满）。\n所有正式文件已处理完毕，仍要退出吗？"),
                    false);
                if (!self || m_closePhase != ClosePhase::Draining) return;
            }
            if (!quit) {
                resetClose(tr("草稿或标注未能保存完成，窗口保持打开，请检查存储目录后重试"));
                if (m_drafts->isEnabled()) m_drafts->scheduleFlush();
                return;
            }
        }
        if (data::hasActiveDiskWrite(this)) {
            resetClose(tr("后台磁盘写入正在进行，请等待完成后再关闭窗口。"));
            if (m_drafts->isEnabled()) m_drafts->scheduleFlush();
            return;
        }
        m_closePhase = ClosePhase::Workspace;
        m_cancelClose->hide();
        m_workspace->finishClose([this](bool saved) {
            if (!saved) {
                QPointer<MainWindow> self(this);
                const bool quit = m_activeUserInteraction && m_activeUserInteraction->askConfirm(
                    tr("工作区未保存"),
                    tr("无法更新工作区，下次启动可能显示上一次的恢复记录。仍要退出吗？"),
                    false);
                if (!self || m_closePhase != ClosePhase::Workspace) return;
                if (!quit) {
                    resetClose();
                    if (m_drafts->isEnabled()) m_drafts->scheduleFlush();
                    return;
                }
            }
            m_closePhase = ClosePhase::Ready;
            m_ai->cancelAllRequests();
            QTimer::singleShot(0, this, [this]() { close(); });
        });
    }
}

void MainWindow::confirmClose(bool draftsFlushedOk) {
    m_closePhase = ClosePhase::Confirming;
    m_closeDraftsFlushedOk = draftsFlushedOk;
    QPointer<MainWindow> self(this);
    const bool confirmed = m_docs->confirmCloseAllDocuments(m_drafts->isEnabled(), draftsFlushedOk);
    if (!self || m_closePhase != ClosePhase::Confirming) return;
    if (!confirmed) {
        if (m_docs->isSaving()) {
            m_closePhase = ClosePhase::Saving;
            statusBar()->showMessage(tr("正在保存文件，完成后继续关闭…"));
        } else {
            resetClose();
        }
        return;
    }
    m_closePhase = ClosePhase::Draining;
    m_cancelClose->hide();
    // 提示期间的另存为可能产生清理任务，必须完成后才能退出。
    m_closeRequest = m_drafts->isEnabled() ? m_drafts->drain(m_docs->discardedDrafts()) : m_drafts->discardPausedSession();
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::ActivationChange) {
        if (isActiveWindow()) {
            updateExternalBanner();
        } else {
            m_drafts->flushIfPending();
        }
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (m_closePhase == ClosePhase::Idle && hasLocalFileUrls(event->mimeData())) {
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

void MainWindow::dragMoveEvent(QDragMoveEvent* event) {
    if (m_closePhase == ClosePhase::Idle && hasLocalFileUrls(event->mimeData())) {
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    if (m_closePhase != ClosePhase::Idle || !hasLocalFileUrls(event->mimeData())) {
        event->ignore();
        return;
    }
    for (const QUrl& url : event->mimeData()->urls()) {
        if (isLocalFileUrl(url)) {
            requestOpenFile(url.toLocalFile());
        }
    }
    event->acceptProposedAction();
}

} // namespace litetext
