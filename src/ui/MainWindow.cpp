#include "MainWindow.h"
#include "core/io/FileIO.h"
#include "WorkspaceController.h"
#include "ui/ai/AiSidebar.h"
#include "app/AiController.h"
#include "app/DocumentManager.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/widgets/FindReplaceBar.h"
#include "ui/editor/EditorTools.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/widgets/ExternalChangeBanner.h"
#include "ui/widgets/StatusBarController.h"
#include "data/DataTools.h"
#include "ui/theme/ThemeManager.h"
#include "ui/icons/AppIcons.h"
#include "ui/widgets/QtUserInteraction.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QDir>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

namespace litetext {

MainWindow::MainWindow(bool loadPersistedSettings, QWidget* parent, DraftSessionController::DraftWriter draftWriter)
    : QMainWindow(parent) {
    setWindowTitle(QStringLiteral("LiteText"));
    setWindowIcon(AppIcons::appIcon());
    resize(1180, 760);
    setAcceptDrops(true);

    if (loadPersistedSettings) {
        m_appSettings = AppSettingsStore::load({}, &m_settingsLoadStatus);
    } else {
        m_appSettings = AppSettings{};
    }
    ThemeManager::instance().setThemeById(m_appSettings.themeId);

    m_userInteraction = std::make_unique<QtUserInteraction>(this, [this]() { openAiSettingsDialog(); });
    m_activeUserInteraction = m_userInteraction.get();
    m_docs = new DocumentManager(this, m_activeUserInteraction, this);
    m_drafts = new DraftSessionController(this, m_docs, this, std::move(draftWriter));
    m_ai = new AiController(this, m_userInteraction.get(), loadPersistedSettings, this);
    m_commands = new CommandRegistry(this);

    buildWorkspace();
    connectDocumentSignals();
    connectAiSignals();
    m_workspace = new WorkspaceController(this, loadPersistedSettings);
    m_commands->syncAiSettingsState(m_ai->settings());

    int restored = 0;
    if (loadPersistedSettings && m_appSettings.draftAutoSaveEnabled) {
        m_drafts->enable(m_appSettings.effectiveDraftDir());
        restored = m_drafts->restoreSession();
    }
    if (restored == 0) {
        createNewTab();
    }
    m_workspace->restore();
    if (m_settingsLoadStatus.corrupt) {
        if (m_settingsLoadStatus.backupCreated) {
            statusBar()->showMessage(
                tr("设置文件损坏，已恢复默认设置；原文件已备份到 %1")
                    .arg(QDir::toNativeSeparators(m_settingsLoadStatus.backupPath)),
                15000);
        } else {
            statusBar()->showMessage(
                tr("设置文件损坏，已恢复默认设置；但未能备份原文件，请检查配置目录权限。"), 15000);
        }
    }

    QTimer::singleShot(0, this, &MainWindow::firstPaintReady);
}

MainWindow::~MainWindow() {
    if (m_fileOpen) m_fileOpen->cancel();
    if (m_workspace) m_workspace->cancelRestore(true);
    disconnect(m_tabs, nullptr, m_workspace, nullptr);
    disconnect(m_tabs, nullptr, m_tools, nullptr);
    disconnect(m_tabs, nullptr, this, nullptr);
    data::cancelBackgroundTasks(this);
    m_tools->cancelTextJob();
    m_tools->unsplit();
    m_findBar->cancelReplacement();
    m_drafts->detachHost();
    m_ai->cancelAllRequests();
    delete m_aiSidebar;
    m_aiSidebar = nullptr;
    m_findBar->setTargetView(nullptr);
    // 先在控制器仍存活时析构视图，末次标注写入可能同步发出状态信号。
    while (m_tabs->count()) {
        auto* page = m_tabs->widget(0);
        m_tabs->removeTab(0);
        delete page;
    }
    delete m_fileOpen;
    m_fileOpen = nullptr;
    delete m_workspace;
    m_workspace = nullptr;
    delete m_tools;
    m_tools = nullptr;
    delete m_ai;
    m_ai = nullptr;
    delete m_drafts;
    m_drafts = nullptr;
    delete m_docs;
    m_docs = nullptr;
}

void MainWindow::buildWorkspace() {
    m_mainSplitter = new QSplitter(Qt::Horizontal, this);
    auto* leftContainer = new QWidget(m_mainSplitter);
    auto* leftLayout = new QVBoxLayout(leftContainer);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(0);

    m_extChangeBanner = new ExternalChangeBanner(leftContainer);
    m_findBar = new FindReplaceBar(leftContainer, this);
    m_tabs = new QTabWidget(leftContainer);
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);

    leftLayout->addWidget(m_extChangeBanner);
    leftLayout->addWidget(m_findBar);
    leftLayout->addWidget(m_tabs, 1);
    setCentralWidget(m_mainSplitter);

    m_docs->setAppSettings(m_appSettings);
    buildToolBars();
    buildStatusBar();
    m_tools = new EditorTools(this, leftLayout, m_tabs, m_styleToolBar);
    data::install(this);
    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &MainWindow::applyTheme);
    connect(&ThemeManager::instance(), &ThemeManager::themePreferenceChanged, this, [this](const QString& themeId) {
        m_appSettings.themeId = themeId;
        m_commands->syncThemeState(themeId);
    });
}

void MainWindow::buildStatusBar() {
    m_statusBar = new StatusBarController(statusBar(), this);
    connect(m_statusBar, &StatusBarController::languageSelected, this, [this](TextLanguage language) {
        if (m_closePhase != ClosePhase::Idle) return;
        if (auto* view = currentView()) view->document()->setLanguage(language);
    });
    connect(m_statusBar, &StatusBarController::largeFileModeRequested, this, [this]() {
        if (m_closePhase != ClosePhase::Idle) return;
        data::showLargeFileController(this);
    });
    m_fileOpen = new FileOpenQueue(m_docs, this);
    auto* stopOpen = new QPushButton(this);
    statusBar()->addWidget(stopOpen);
    stopOpen->hide();
    connect(stopOpen, &QPushButton::clicked, this, &MainWindow::cancelFileOpen);
    connect(m_fileOpen, &FileOpenQueue::progress, stopOpen, [stopOpen](const QString& label) {
        stopOpen->setText(QStringLiteral("%1 · 取消").arg(label));
        stopOpen->setVisible(!label.isEmpty());
    });
    m_statusBar->updateAiStatus(m_ai->formattedStatusText());
}

void MainWindow::connectDocumentSignals() {
    connect(m_findBar, &FindReplaceBar::tabReplacementInterrupted, this, [this](const QString& summary) {
        statusBar()->showMessage(summary, 8000);
    });
    connect(m_extChangeBanner, &ExternalChangeBanner::reloadRequested, this, [this]() {
        m_extChangeBanner->hide();
        m_findBar->cancelReplacement();
        m_tools->cancelTextJob();
        m_docs->reloadCurrentFromDisk(true);
    });
    connect(m_extChangeBanner, &ExternalChangeBanner::ignoreRequested, this, [this]() {
        if (const auto* active = currentView(); active && active->document()) {
            auto* doc = active->document();
            m_ignoredChanges.insert(doc->docId(), FileIO::queryDiskMeta(doc->filePath()));
        }
        m_extChangeBanner->hide();
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int idx) {
        closeTab(idx, true);
    });
    connect(m_tabs->tabBar(), &QTabBar::tabMoved, this, [this](int, int) {
        m_findBar->onTabsChanged();
    });
    connect(m_tabs->tabBar(), &QTabBar::tabBarClicked, this, [this](int idx) {
        if (idx >= 0 && m_tools && m_tools->activeSplit()) {
            m_tools->activateSplit(false);
        }
    });
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
        m_findBar->cancelReplacement();
        m_drafts->flushIfPending();
        m_ai->onActiveTabChanged();
        syncAllUiState();
    });

    m_docs->setReloadHandler([this](const QString& path, const FileLimits& limits, uint64_t id, uint64_t version) {
        m_fileOpen->enqueue(path, true, limits, id, version);
    });
    m_docs->setDraftSaveDeferrer([this](std::function<void()> operation) {
        return m_drafts->deferUntilIdle(std::move(operation));
    });
    connect(m_docs, &DocumentManager::saveDeferred, this, [this]() {
        statusBar()->showMessage(tr("正在等待草稿保存，完成后继续另存为"));
    });
    connect(m_docs, &DocumentManager::saveStatusChanged, this, [this](const QString& message) {
        statusBar()->showMessage(message, 5000);
    });
    connect(m_docs, &DocumentManager::saveFinished, this, [this](uint64_t, bool ok) {
        if (m_closePhase != ClosePhase::WaitingForSave && m_closePhase != ClosePhase::Saving) return;
        if (!ok) {
            resetClose(tr("文件保存未完成，窗口保持打开。"));
        } else if (m_closePhase == ClosePhase::WaitingForSave) {
            beginCloseFlush();
        } else {
            confirmClose(m_closeDraftsFlushedOk);
        }
    });
    m_cancelClose = new QPushButton(tr("取消关闭"), this);
    statusBar()->addPermanentWidget(m_cancelClose);
    m_cancelClose->hide();
    connect(m_cancelClose, &QPushButton::clicked, this, [this]() { resetClose(tr("已取消关闭")); });
    connect(m_drafts, &DraftSessionController::flushFinished, this, &MainWindow::handleCloseFlush);
    connect(m_docs, &DocumentManager::documentSaved, this, [this](IEditorView* view, const QString& oldDraftId) {
        const QString savedPath = (view && view->document()) ? view->document()->filePath() : QString();
        m_drafts->onDocumentSaved(oldDraftId, savedPath);
    });
    connect(m_docs, &DocumentManager::documentClosed, this, [this](uint64_t docId, const QString& draftId) {
        m_ignoredChanges.remove(docId);
        m_ai->onDocumentClosed(docId);
        m_drafts->onDocumentClosed(draftId);
    });
    connect(m_docs, &DocumentManager::externalFileModified, this, [this](const QString&) {
        updateExternalBanner();
    });
    connect(m_docs, &DocumentManager::uiSyncRequested, this, &MainWindow::syncAllUiState);
    connect(m_drafts, &DraftSessionController::draftsFlushed, this, &MainWindow::syncAllUiState);
    connect(m_drafts, &DraftSessionController::cleanupFailed, this, [this] {
        statusBar()->showMessage(tr("正式文件已保存，旧草稿清理失败，稍后将重试。"), 10000);
    });
    connect(m_drafts, &DraftSessionController::directorySwitchFinished, this, [this](bool ok) {
        if (!ok) statusBar()->showMessage(tr("新草稿目录写入失败，继续使用原目录。"), 10000);
    });
    connect(m_drafts, &DraftSessionController::manifestBackedUp, this, [this](const QString& path) {
        statusBar()->showMessage(tr("旧草稿清单损坏或版本不兼容，正文已保留。清单备份在 %1").arg(path), 15000);
    });
    auto* retryDrafts = new QPushButton(QStringLiteral("部分草稿未能恢复，点击重试"), this);
    statusBar()->addPermanentWidget(retryDrafts);
    retryDrafts->hide();
    connect(m_drafts, &DraftSessionController::recoveryPending, retryDrafts, &QWidget::setVisible);
    connect(retryDrafts, &QPushButton::clicked, m_drafts, &DraftSessionController::restoreSession);
}

void MainWindow::applyTheme() {
    const auto& tm = ThemeManager::instance();
    m_tabs->setStyleSheet(tm.tabWidgetStyle());
    if (m_mainToolBar) {
        m_mainToolBar->setStyleSheet(tm.mainToolBarStyle());
        m_styleToolBar->setStyleSheet(tm.mainToolBarStyle());
    }
}

void MainWindow::setAppSettings(const AppSettings& settings, bool persist) {
    m_findBar->cancelReplacement();
    const AppSettings previous = m_appSettings;
    m_appSettings = settings;
    m_appSettings.themeId = AppSettings::normalizeThemeId(m_appSettings.themeId);

    ThemeManager::instance().setThemeById(m_appSettings.themeId);
    m_commands->syncThemeState(m_appSettings.themeId);

    if (m_mainToolBar) {
        m_mainToolBar->setToolButtonStyle(
            m_appSettings.showToolbarLabels ? Qt::ToolButtonTextUnderIcon : Qt::ToolButtonIconOnly);
    }
    m_commands->syncToolbarLabelsState(m_appSettings.showToolbarLabels);
    m_drafts->reconfigure(previous, m_appSettings);
    if (m_drafts->switchingDirectory()) {
        const auto destination = m_appSettings.customDraftDir;
        m_appSettings.customDraftDir = previous.customDraftDir;
        m_drafts->setDirectoryCommitter([this, destination, persist] {
            auto updated = m_appSettings;
            updated.customDraftDir = destination;
            if (persist && !AppSettingsStore::save(updated)) return false;
            m_appSettings = updated;
            m_docs->setAppSettings(updated);
            return true;
        });
    }
    m_docs->setAppSettings(m_appSettings);
    if (auto* split = m_tools->secondView()) split->applyEditorPreferences(m_appSettings);
    m_workspace->schedule();

    if (persist && !AppSettingsStore::save(m_appSettings)) {
        statusBar()->showMessage(tr("设置已应用，但未能保存到磁盘。"), 5000);
    }
    syncAllUiState();
}

void MainWindow::enableDraftAutoSave(const QString& customDraftDir) { m_drafts->enable(customDraftDir); }
void MainWindow::disableDraftAutoSave() { m_drafts->disable(); }
int MainWindow::restoreDraftSession() { return m_drafts->restoreSession(); }
quint64 MainWindow::flushAllDrafts(int timeoutMs) { return m_drafts->requestFlush(timeoutMs); }
QString MainWindow::draftDirectory() const { return m_drafts->draftDirectory(); }

void MainWindow::setUserInteraction(IUserInteraction* customUi) {
    IUserInteraction* effective = customUi ? customUi : m_userInteraction.get();
    m_activeUserInteraction = effective;
    m_docs->setUserInteraction(effective);
    m_ai->setUserInteraction(dynamic_cast<IAiUserInteraction*>(effective));
}

} // namespace litetext
