#include "WorkspaceController.h"
#include "MainWindow.h"
#include "app/DocumentManager.h"
#include "core/io/FileIO.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/editor/ScintillaEditorView.h"

#include <QDesktopServices>
#include <QDir>
#include <QUrl>
#include <QFileInfo>
#include <QMenuBar>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>

namespace litetext {

WorkspaceController::WorkspaceController(MainWindow* window, bool persistent)
    : QObject(window), m_window(window) {
    if (persistent) {
        m_store = std::make_shared<WorkspaceStore>();
        m_recent = m_store->recentFiles();
    }
    m_timer.setSingleShot(true);
    m_slice.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &WorkspaceController::checkpoint);
    connect(&m_slice, &QTimer::timeout, this, &WorkspaceController::advanceSnapshot);
    installMenu();
    connect(window->m_tabs, &QTabWidget::currentChanged, this, [this](int index) {
        m_pin->setChecked(pinned(m_window->scintillaViewAt(index)));
        schedule();
    });
    connect(window->m_tabs->tabBar(), &QTabBar::tabMoved, this, [this] {
        if (!m_arranging && !m_restoring) QTimer::singleShot(0, this, &WorkspaceController::arrangePins);
        schedule();
    });
    connect(window->m_docs, &DocumentManager::documentOpened, this, [this](IEditorView* view) {
        if (!m_restoring && !view->document()->isUntitled()) recordRecent(view->document()->filePath());
        schedule();
    });
    connect(window->m_docs, &DocumentManager::documentSaved, this, [this](IEditorView* view) {
        m_failedCopies.remove(view->document()->docId());
        const auto target = FileIO::canonicalPathKey(view->document()->filePath());
        for (qsizetype i = m_unresolved.size(); i-- > 0;) {
            const auto state = m_unresolved.at(i).toObject();
            if (FileIO::canonicalPathKey(state.value("path").toString()) != target) continue;
            if (state.contains("copy")) {
                m_quarantined.append(state);
                listIsolatedCopy(state);
            }
            m_unresolved.removeAt(i);
        }
        recordRecent(view->document()->filePath());
        schedule();
    });
    connect(window->m_docs, &DocumentManager::documentReloaded, this, [this](IEditorView* view) {
        m_failedCopies.remove(view->document()->docId());
        schedule();
    });
    connect(window->m_docs, &DocumentManager::documentClosed, this, [this](uint64_t id) {
        m_failedCopies.remove(id);
        schedule();
        if (m_timer.isActive()) m_timer.start(0);
    });
    connect(window->m_drafts, &DraftSessionController::draftsFlushed, this, [this] {
        schedule();
        if (m_timer.isActive() && hasSyncedHandoff()) m_timer.start(0);
    });
}

void WorkspaceController::watch(ScintillaEditorView* view) {
    if (!m_store) return;
    connect(view, &ScintillaEditorView::documentStateChanged, this, &WorkspaceController::schedule);
    connect(view, &ScintillaEditorView::languageChanged, this, &WorkspaceController::schedule);
    connect(view, &ScintillaEditorView::selectionOrCaretChanged, this, &WorkspaceController::schedule);
    connect(view, &ScintillaEditBase::updateUi, this, [this](auto flags) {
        if (int(flags) & (SC_UPDATE_V_SCROLL | SC_UPDATE_H_SCROLL)) schedule();
    });
}

void WorkspaceController::installMenu() {
    auto* file = m_window->menuBar()->findChild<QMenu*>("fileMenu");
    auto* commands = m_window->commandRegistry();
    m_recentMenu = new QMenu(tr("最近打开的文件"), file);
    m_recentMenu->setObjectName("recentFilesMenu");
    file->insertMenu(commands->action(CommandId::FileSave), m_recentMenu);
    connect(m_recentMenu, &QMenu::aboutToShow, this, [this] {
        m_recentMenu->clear();
        if (m_store && !m_tasks.isBusy()) m_recent = m_store->recentFiles();
        if (m_recent.isEmpty()) {
            m_recentMenu->addAction(tr("暂无最近文件"))->setEnabled(false);
            return;
        }
        for (const auto& path : std::as_const(m_recent)) {
            m_recentMenu->addAction(QDir::toNativeSeparators(path).replace("&", "&&"), this,
                [this, path] { m_window->requestOpenFile(path); });
        }
        m_recentMenu->addSeparator();
        m_recentMenu->addAction(tr("清空最近文件列表"), this, [this] { recordRecent({}); });
    });
    m_isolatedMenu = new QMenu(tr("已隔离的恢复副本"), file);
    m_isolatedMenu->setObjectName("isolatedCopiesMenu");
    file->insertMenu(commands->action(CommandId::FileSave), m_isolatedMenu);
    m_isolatedMenu->menuAction()->setVisible(false);
    m_isolatedMenu->addAction(tr("打开副本所在目录…"), this, [this] {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(m_store->directory())))
            warn(tr("无法打开副本目录 %1").arg(m_store->directory()));
    });
    m_isolatedMenu->addSeparator();
    auto* close = commands->action(CommandId::FileCloseTab);
    m_pin = new QAction(tr("固定当前标签"), this);
    m_pin->setObjectName("file.pin_tab");
    m_pin->setCheckable(true);
    connect(m_pin, &QAction::triggered, this, [this](bool checked) {
        setPinned(m_window->currentTabIndex(), checked);
    });
    file->insertAction(close, m_pin);
    m_reopen = new QAction(tr("重新打开关闭的标签"), this);
    m_reopen->setObjectName("file.reopen_closed");
    m_reopen->setShortcut(QKeySequence("Ctrl+Shift+T"));
    m_reopen->setEnabled(false);
    connect(m_reopen, &QAction::triggered, this, &WorkspaceController::reopen);
    file->insertAction(close, m_reopen);

    auto* bar = m_window->m_tabs->tabBar();
    bar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bar, &QTabBar::customContextMenuRequested, this, [this, bar](QPoint pos) {
        const int index = bar->tabAt(pos);
        QPointer<ScintillaEditorView> view = m_window->scintillaViewAt(index);
        if (!view) return;
        QMenu menu(bar);
        const bool locked = pinned(view);
        auto* pin = menu.addAction(locked ? tr("取消固定") : tr("固定标签"));
        auto* closeTab = menu.addAction(tr("关闭标签"));
        closeTab->setEnabled(!locked);
        menu.addAction(m_reopen);
        auto* action = menu.exec(bar->mapToGlobal(pos));
        if (!view) return;
        if (action == pin) setPinned(m_window->indexOfView(view), !locked);
        if (action == closeTab) m_window->closeTab(m_window->indexOfView(view));
    });
}

void WorkspaceController::listIsolatedCopy(const QJsonObject& state) {
    const auto name = state.value("copy").toString();
    const auto path = m_store->recoveryPath(name);
    if (path.isEmpty() || !QFileInfo(path).isFile()) return;
    auto source = QFileInfo(state.value("path").toString()).fileName();
    auto* item = m_isolatedMenu->addAction(source.isEmpty() ? name : source.replace("&", "&&") + "  ·  " + name);
    item->setEnabled(false);
    m_isolatedMenu->menuAction()->setVisible(true);
}

void WorkspaceController::recordRecent(const QString& path) {
    if (path.isEmpty()) m_recent.clear();
    else WorkspaceStore::promote(m_recent, QFileInfo(path).absoluteFilePath());
    if (!m_store) return;
    const auto absolute = path.isEmpty() ? QString() : m_recent.first();
    auto saved = std::make_shared<bool>(false);
    m_tasks.submit([store = m_store, absolute, saved] { *saved = store->updateRecent(absolute); },
        [this, saved](bool ok) {
            if (!ok || !*saved) warn(tr("最近文件列表写入失败。"));
        });
}

bool WorkspaceController::pinned(const ScintillaEditorView* view) {
    return view && view->property("pinned").toBool();
}

void WorkspaceController::setPinned(int index, bool value) {
    auto* view = m_window->scintillaViewAt(index);
    if (!view) return;
    view->setProperty("pinned", value);
    arrangePins();
    m_window->syncAllUiState();
    schedule();
}

void WorkspaceController::syncPinState() {
    if (m_pin) m_pin->setChecked(pinned(m_window->scintillaViewAt(m_window->currentTabIndex())));
}

void WorkspaceController::arrangePins() {
    QScopedValueRollback guard(m_arranging, true);
    auto* bar = m_window->m_tabs->tabBar();
    int firstFree = 0;
    for (int i = 0; i < bar->count(); ++i) {
        if (pinned(m_window->scintillaViewAt(i))) bar->moveTab(i, firstFree++);
    }
    for (int i = 0; i < bar->count(); ++i) {
        auto* button = bar->tabButton(i, QTabBar::RightSide);
        if (!button) button = bar->tabButton(i, QTabBar::LeftSide);
        if (button) button->setVisible(i >= firstFree);
    }
    syncPinState();
}

void WorkspaceController::rememberClosed(int index) {
    auto* view = m_window->scintillaViewAt(index);
    if (!view || view->document()->isUntitled()) return;
    // 只重新打开磁盘文件，明确丢弃的草稿和未保存修改不进入关闭历史。
    m_closed.append(describe(index));
    if (m_closed.size() > 20) m_closed.removeFirst();
    m_reopen->setEnabled(true);
}

void WorkspaceController::reopen() {
    if (m_closed.isEmpty() || m_closing) return;
    const auto state = m_closed.takeLast();
    m_reopen->setEnabled(!m_closed.isEmpty());
    const auto path = state.value("path").toString();
    if (m_window->m_docs->activateIfOpen(path)) return;
    FileLimits limits;
    limits.requestedEncoding = state.value("diskEncoding").toString();
    limits.forcePaged = state.value("paged").toBool();
    const auto stamp = state.value("stamp").toString();
    m_window->m_fileOpen->enqueue(path, true, limits, 0, 0,
        [this, state](IEditorView* target, bool existing) {
            if (!target || existing) return;
            auto* view = static_cast<ScintillaEditorView*>(target);
            applyView(view, state);
            auto* bar = m_window->m_tabs->tabBar();
            bar->moveTab(m_window->indexOfView(view), qBound(0, state.value("index").toInt(), bar->count()-1));
            arrangePins();
            m_window->syncAllUiState();
        },
        [path, stamp](FileLimits& options, const std::atomic<bool>&) {
            const auto disk = FileIO::queryDiskMeta(path);
            const auto current = QString::number(disk.fileSize) + "/" + QString::number(disk.mtime100ns) + "/" +
                QString::number(disk.mtimeMsUtc);
            if (current != stamp) {
                options.requestedEncoding.clear();
                options.forcePaged = false;
            }
        });
}

void WorkspaceController::warn(const QString& message) {
    m_window->statusBar()->showMessage(message, 15000);
}

} // namespace litetext
