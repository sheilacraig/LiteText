#include "MainWindow.h"
#include "app/AiController.h"
#include "app/DocumentManager.h"
#include "app/DraftSessionController.h"
#include "litetext/PluginApi.h"
#include "ui/ai/AiSidebar.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/dialogs/AiSettingsDialog.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/dialogs/TemplateManagerDialog.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"
#include "ui/widgets/ExternalChangeBanner.h"
#include "ui/widgets/FindReplaceBar.h"
#include "ui/widgets/QtUserInteraction.h"
#include "ui/widgets/StatusBarController.h"

#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QMimeData>
#include <QSplitter>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>

namespace litetext {

MainWindow::MainWindow(bool loadPersistedSettings, QWidget* parent)
    : QMainWindow(parent) {
    setWindowTitle(QStringLiteral("LiteText"));
    setWindowIcon(AppIcons::appIcon());
    resize(1180, 760);
    setAcceptDrops(true);

    m_appSettings = loadPersistedSettings ? AppSettingsStore::load() : AppSettings{};
    ThemeManager::instance().setThemeById(m_appSettings.themeId);

    // Core controllers
    m_userInteraction = std::make_unique<QtUserInteraction>(this, [this]() { openAiSettingsDialog(); });
    m_docs = new DocumentManager(this, m_userInteraction.get(), this);
    m_drafts = new DraftSessionController(this, m_docs, this);
    m_ai = new AiController(this, m_userInteraction.get(), loadPersistedSettings, this);
    m_commands = new CommandRegistry(this);

    // Central layout: Splitter(Left Editor Area | Right Lazy Collapsible AI Sidebar)
    m_mainSplitter = new QSplitter(Qt::Horizontal, this);
    auto* leftContainer = new QWidget(m_mainSplitter);
    auto* leftLayout = new QVBoxLayout(leftContainer);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(0);

    m_extChangeBanner = new ExternalChangeBanner(leftContainer);
    m_findBar = new FindReplaceBar(leftContainer);
    m_tabs = new QTabWidget(leftContainer);
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);

    leftLayout->addWidget(m_extChangeBanner);
    leftLayout->addWidget(m_findBar);
    leftLayout->addWidget(m_tabs, 1);
    setCentralWidget(m_mainSplitter);

    m_docs->setAppSettings(m_appSettings);

    // Menus, Toolbar, StatusBar
    registerAllCommands();
    m_commands->populateMenuBar(menuBar());
    m_mainToolBar = addToolBar(QStringLiteral("主工具栏"));
    m_commands->populateMainToolBar(m_mainToolBar, m_appSettings.showToolbarLabels);
    m_commands->rebuildAiTemplateMenus(m_ai->templates(), [this](const AiTemplate& tpl) {
        m_ai->invokeSelectionTemplate(tpl, true);
    });
    m_commands->syncAiSettingsState(m_ai->settings());
    m_commands->syncToolbarLabelsState(m_appSettings.showToolbarLabels);

    m_statusBar = new StatusBarController(statusBar(), this);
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

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &MainWindow::applyTheme);

    // Wire controller <-> UI signals
    connect(m_extChangeBanner, &ExternalChangeBanner::reloadRequested, this, [this]() {
        m_findBar->cancelReplacement();
        m_docs->reloadCurrentFromDisk(true);
    });
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, [this](int idx) {
        closeTab(idx, true);
    });
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) {
        m_findBar->cancelReplacement();
        m_drafts->flushIfPending();
        m_ai->onActiveTabChanged();
        syncAllUiState();
    });

    connect(m_docs, &DocumentManager::aboutToSaveDraft, m_drafts, &DraftSessionController::waitForBackgroundWorker);
    connect(m_docs, &DocumentManager::documentSaved, this, [this](IEditorView* view, const QString& oldDraftId) {
        const QString savedPath = (view && view->document()) ? view->document()->filePath() : QString();
        m_drafts->onDocumentSaved(oldDraftId, savedPath);
    });
    connect(m_docs, &DocumentManager::documentClosed, this, [this](uint64_t docId, const QString& draftId) {
        m_ai->onDocumentClosed(docId);
        m_drafts->onDocumentClosed(draftId);
    });
    connect(m_docs, &DocumentManager::externalFileModified, this, [this](const QString&) {
        updateExternalBanner();
    });
    connect(m_docs, &DocumentManager::uiSyncRequested, this, &MainWindow::syncAllUiState);
    connect(m_drafts, &DraftSessionController::draftsFlushed, this, &MainWindow::syncAllUiState);
    auto* retryDrafts = new QPushButton(QStringLiteral("部分草稿未能恢复，点击重试"), this);
    statusBar()->addPermanentWidget(retryDrafts);
    retryDrafts->hide();
    connect(m_drafts, &DraftSessionController::recoveryPending, retryDrafts, &QWidget::setVisible);
    connect(retryDrafts, &QPushButton::clicked, m_drafts, &DraftSessionController::restoreSession);

    connect(m_ai, &AiController::settingsChanged, this, [this](const AiSettings& s) {
        m_commands->syncAiSettingsState(s);
        if (m_aiSidebar) m_aiSidebar->updateSettingsSummary(s);
    });
    connect(m_ai, &AiController::templatesChanged, this, [this](const QVector<AiTemplate>& tpls) {
        m_commands->rebuildAiTemplateMenus(tpls, [this](const AiTemplate& tpl) {
            m_ai->invokeSelectionTemplate(tpl, true);
        });
    });
    connect(m_ai, &AiController::selectionProposalReady, this,
            [this](const AiRequestSnapshot& snap, const AiSettings& settings) {
                auto* sb = ensureAiSidebar();
                sb->show();
                m_commands->syncAiSidebarChecked(true);
                auto* v = currentView();
                sb->setActiveDocument(v ? v->document() : nullptr);
                sb->startSelectionProposal(snap, settings);
            });
    connect(m_ai, &AiController::statusTextChanged, m_statusBar, &StatusBarController::updateAiStatus);
    connect(m_ai, &AiController::transientMessage, m_statusBar, &StatusBarController::showTransientMessage);

    // Startup draft recovery or initial blank tab
    int restored = 0;
    if (loadPersistedSettings && m_appSettings.draftAutoSaveEnabled) {
        m_drafts->enable(m_appSettings.effectiveDraftDir());
        restored = m_drafts->restoreSession();
    }
    if (restored == 0) {
        createNewTab();
    }

    QTimer::singleShot(0, this, &MainWindow::firstPaintReady);
}

MainWindow::~MainWindow() {
    m_findBar->cancelReplacement();
    m_drafts->flushIfPending();
    m_ai->cancelAllRequests();
}

void MainWindow::applyTheme() {
    const auto& tm = ThemeManager::instance();
    m_tabs->setStyleSheet(tm.tabWidgetStyle());
    if (m_mainToolBar) {
        m_mainToolBar->setStyleSheet(tm.mainToolBarStyle());
    }
}

void MainWindow::registerAllCommands() {
    auto reg = [this](CommandId id, const char* key, const QString& text, IconId icon, bool hasIcon,
                      const QKeySequence& ks, const QString& tip, bool checkable,
                      std::function<void(bool)> fn) {
        m_commands->registerCommand(id, QString::fromLatin1(key), text, icon, hasIcon, ks, tip, checkable, std::move(fn));
    };

    // File
    reg(CommandId::FileNew, "file.new", QStringLiteral("新建(&N)"), IconId::NewFile, true, QKeySequence::New,
        QStringLiteral("新建空白标签 (Ctrl+N)"), false, [this](bool) { createNewTab(); });
    reg(CommandId::FileOpen, "file.open", QStringLiteral("打开(&O)..."), IconId::OpenFile, true, QKeySequence::Open,
        QStringLiteral("打开本地文件 (Ctrl+O)"), false, [this](bool) { openFileDialog(); });
    reg(CommandId::FileSave, "file.save", QStringLiteral("保存(&S)"), IconId::Save, true, QKeySequence::Save,
        QStringLiteral("安全保存当前文件 (Ctrl+S)"), false, [this](bool) { saveCurrentDocument(true); });
    reg(CommandId::FileSaveAs, "file.save_as", QStringLiteral("另存为(&A)..."), IconId::SaveAs, true,
        QKeySequence(QStringLiteral("Ctrl+Shift+S")), QStringLiteral("另存为新文件 (Ctrl+Shift+S)"), false,
        [this](bool) { saveDocumentAs(currentView(), {}, true); });
    reg(CommandId::FileCloseTab, "file.close_tab", QStringLiteral("关闭标签(&W)"), IconId::CloseTab, true,
        QKeySequence(QStringLiteral("Ctrl+W")), {}, false, [this](bool) {
            const int idx = currentTabIndex();
            if (idx >= 0) closeTab(idx, true);
        });
    reg(CommandId::FileExit, "file.exit", QStringLiteral("退出(&X)"), IconId::AppLogo, false,
        QKeySequence::Quit, {}, false, [this](bool) { close(); });

    // Edit (routed cleanly via IEditorView / IDocument — ZERO SCI_* calls!)
    reg(CommandId::EditUndo, "edit.undo", QStringLiteral("撤销(&U)"), IconId::Undo, true, QKeySequence::Undo,
        QStringLiteral("撤销上一步修改 (Ctrl+Z)"), false, [this](bool) {
            if (auto* v = currentView(); v && v->document()) v->document()->undo();
        });
    reg(CommandId::EditRedo, "edit.redo", QStringLiteral("重做(&R)"), IconId::Redo, true,
        QKeySequence(QStringLiteral("Ctrl+Y")), QStringLiteral("重做 (Ctrl+Y)"), false, [this](bool) {
            if (auto* v = currentView(); v && v->document()) v->document()->redo();
        });
    reg(CommandId::EditCut, "edit.cut", QStringLiteral("剪切(&T)"), IconId::Cut, true, QKeySequence::Cut,
        QStringLiteral("剪切选区 (Ctrl+X)"), false, [this](bool) {
            if (auto* v = currentView()) v->cut();
        });
    reg(CommandId::EditCopy, "edit.copy", QStringLiteral("复制(&C)"), IconId::Copy, true, QKeySequence::Copy,
        QStringLiteral("复制选区 (Ctrl+C)"), false, [this](bool) {
            if (auto* v = currentView()) v->copy();
        });
    reg(CommandId::EditPaste, "edit.paste", QStringLiteral("粘贴(&P)"), IconId::Paste, true, QKeySequence::Paste,
        QStringLiteral("粘贴 (Ctrl+V)"), false, [this](bool) {
            if (auto* v = currentView()) v->paste();
        });
    reg(CommandId::EditSelectAll, "edit.select_all", QStringLiteral("全选(&A)"), IconId::SelectAll, true,
        QKeySequence::SelectAll, {}, false, [this](bool) {
            if (auto* v = currentView()) v->selectAll();
        });

    // Search
    reg(CommandId::SearchFind, "search.find", QStringLiteral("查找(&F)..."), IconId::Find, true, QKeySequence::Find,
        QStringLiteral("查找文本 (Ctrl+F)"), false, [this](bool) { openFindOrReplace(false); });
    reg(CommandId::SearchReplace, "search.replace", QStringLiteral("替换(&H)..."), IconId::Replace, true,
        QKeySequence(QStringLiteral("Ctrl+H")), QStringLiteral("查找并替换 (Ctrl+H)"), false,
        [this](bool) { openFindOrReplace(true); });
    reg(CommandId::SearchFindNext, "search.find_next", QStringLiteral("查找下一个"), IconId::FindNext, true,
        QKeySequence(QStringLiteral("F3")), {}, false, [this](bool) { m_findBar->findNextAction(); });
    reg(CommandId::SearchFindPrev, "search.find_prev", QStringLiteral("查找上一个"), IconId::FindPrev, true,
        QKeySequence(QStringLiteral("Shift+F3")), {}, false, [this](bool) { m_findBar->findPreviousAction(); });

    // View
    reg(CommandId::ViewWordWrap, "view.word_wrap", QStringLiteral("自动换行(&W)"), IconId::WordWrap, true, {},
        QStringLiteral("切换自动换行显示（不修改实际换行符）"), true, [this](bool checked) {
            if (auto* v = currentView()) {
                v->setWordWrap(checked);
                if (v->document() && v->document()->isUntitled() && m_drafts->isEnabled() && v->document()->byteLength() > 0) {
                    m_drafts->scheduleFlush();
                }
            }
        });
    reg(CommandId::ViewReadOnly, "view.read_only", QStringLiteral("只读模式(&R)"), IconId::ReadOnly, true, {},
        QStringLiteral("切换当前文档只读保护"), true, [this](bool checked) {
            if (auto* v = currentView()) {
                v->setReadOnlyMode(checked);
                syncAllUiState();
            }
        });
    reg(CommandId::ViewAiSidebar, "view.ai_sidebar", QStringLiteral("AI 侧栏(&A)"), IconId::AiSidebar, true, {},
        QStringLiteral("展开或收起右侧 AI 侧栏"), true, [this](bool) { toggleAiSidebar(); });
    reg(CommandId::ViewToolbarLabels, "view.toolbar_labels", QStringLiteral("工具栏显示文字标签"),
        IconId::AppLogo, false, {}, {}, true, [this](bool showText) {
            m_appSettings.showToolbarLabels = showText;
            if (m_mainToolBar) {
                m_mainToolBar->setToolButtonStyle(showText ? Qt::ToolButtonTextUnderIcon : Qt::ToolButtonIconOnly);
            }
            AppSettingsStore::save(m_appSettings);
        });

    // AI
    reg(CommandId::AiToggleEnabled, "ai.toggle", QStringLiteral("启用 AI 模块"), IconId::AiSparkle, true, {}, {}, true,
        [this](bool checked) { m_ai->setEnabled(checked, true); });
    reg(CommandId::AiOpenChat, "ai.open_chat", QStringLiteral("打开 AI 对话侧栏"), IconId::AiChat, true, {}, {}, false,
        [this](bool) { openAiChat(false); });
    reg(CommandId::AiInlineComplete, "ai.inline_complete", QStringLiteral("手动行内补全"), IconId::AiInlineComplete, true,
        QKeySequence(m_ai->settings().inlineShortcut),
        QStringLiteral("在光标处请求 AI 行内灰字补全（Tab 接受 / Esc 取消）"), false,
        [this](bool) { triggerManualInlineCompletion(true); });
    reg(CommandId::AiQuickProofread, "ai.proofread", QStringLiteral("AI 校对"), IconId::AiProofread, true, {},
        QStringLiteral("AI 校对：修正选区错别字与语病，保留注音与例句"), false,
        [this](bool) { m_ai->invokeTemplateById(QStringLiteral("proofread"), true); });
    reg(CommandId::AiQuickRewrite, "ai.rewrite", QStringLiteral("AI 改写"), IconId::AiRewrite, true, {},
        QStringLiteral("AI 改写：润色当前选区表达"), false,
        [this](bool) { m_ai->invokeTemplateById(QStringLiteral("rewrite"), true); });
    reg(CommandId::AiQuickTranslate, "ai.translate", QStringLiteral("AI 翻译"), IconId::AiTranslate, true, {},
        QStringLiteral("AI 翻译：中英互译当前选区"), false,
        [this](bool) { m_ai->invokeTemplateById(QStringLiteral("translate"), true); });
    reg(CommandId::AiOpenSettings, "ai.settings", QStringLiteral("AI 模型与权限设置..."), IconId::AiSettings, true, {},
        QStringLiteral("配置模型服务地址、API Key、补全快捷键与权限"), false,
        [this](bool) { openAiSettingsDialog(); });
    reg(CommandId::AiOpenTemplates, "ai.templates", QStringLiteral("管理提示词模板..."), IconId::AiTemplates, true, {}, {},
        false, [this](bool) { openTemplateManagerDialog(); });

    // Settings & Help
    reg(CommandId::SettingsPreferences, "settings.preferences", QStringLiteral("配置(&C)..."), IconId::Preferences, true,
        QKeySequence(QStringLiteral("Ctrl+,")),
        QStringLiteral("配置默认保存路径、字体、缩进、草稿目录等选项 (Ctrl+,)"), false,
        [this](bool) { openPreferencesDialog(); });
    reg(CommandId::HelpAbout, "help.about", QStringLiteral("关于 LiteText"), IconId::AppLogo, true, {}, {}, false,
        [this](bool) { showAboutDialog(); });
}

// ============================================================================
// IEditorHost implementation
// ============================================================================

IEditorView* MainWindow::createEditorView() {
    auto* view = new ScintillaEditorView(m_tabs);
    connect(view, &ScintillaEditorView::textSpliced, this, [this, view](int64_t pos, int64_t removed, int64_t inserted) {
        m_findBar->onTextSpliced(view, pos, removed, inserted);
    });
    connect(view, &ScintillaEditorView::documentStateChanged, this, [this, view]() {
        auto* doc = view->document();
        if (!doc) return;
        m_findBar->onDocumentChanged(view);
        m_ai->onDocumentVersionChanged(doc->docId(), doc->contentVersion());
        if (doc->isUntitled() && m_drafts->isEnabled()) {
            m_drafts->scheduleFlush();
        }
        const bool draftActive = m_drafts->isEnabled();
        m_docs->refreshAllTabTitles(draftActive, [this](const IEditorView* v) {
            return m_drafts->tooltipForDraft(v);
        });
        if (view == currentView()) {
            setWindowTitle(m_docs->formatWindowTitle(view, draftActive));
            const SelectionRange sel = doc->selection();
            m_statusBar->updateDocumentState(view, sel, draftActive);
            m_commands->syncEditorActionStates(view, sel);
            if (m_aiSidebar) m_aiSidebar->setActiveDocument(doc);
        }
    });
    connect(view, &ScintillaEditorView::selectionOrCaretChanged, this, [this, view]() {
        auto* doc = view->document();
        if (!doc) return;
        const SelectionRange sel = doc->selection();
        m_ai->onCaretPositionChanged(doc->docId(), sel.caretByte);
        if (view == currentView()) {
            m_statusBar->updateDocumentState(view, sel, m_drafts->isEnabled());
            m_commands->syncEditorActionStates(view, sel);
            if (m_aiSidebar) m_aiSidebar->setActiveDocument(doc);
        }
    });
    connect(view, &ScintillaEditorView::ghostSuggestionDismissed, this, [this, view]() {
        if (auto* doc = view->document()) {
            m_ai->onGhostDismissed(doc->docId());
        }
    });
    connect(view, &ScintillaEditorView::contextMenuRequested, this, [this, view](const QPoint& globalPos) {
        m_commands->execEditorContextMenu(
            globalPos,
            view,
            m_ai->settings(),
            m_ai->templates(),
            [this](const AiTemplate& tpl) { m_ai->invokeSelectionTemplate(tpl, true); },
            [this]() { openAiChat(true); },
            this);
    });
    return view;
}

int MainWindow::addViewTab(IEditorView* view, const QString& label) {
    auto* widget = dynamic_cast<QWidget*>(view);
    return widget ? m_tabs->addTab(widget, label) : -1;
}

void MainWindow::removeAndDestroyTab(int index) {
    QWidget* w = m_tabs->widget(index);
    m_tabs->removeTab(index);
    delete w;
}

int MainWindow::tabCount() const { return m_tabs ? m_tabs->count() : 0; }
int MainWindow::currentTabIndex() const { return m_tabs ? m_tabs->currentIndex() : -1; }
void MainWindow::setCurrentTabIndex(int index) { if (m_tabs) m_tabs->setCurrentIndex(index); }

IEditorView* MainWindow::viewAt(int index) const {
    return m_tabs ? dynamic_cast<IEditorView*>(m_tabs->widget(index)) : nullptr;
}

IEditorView* MainWindow::currentView() const {
    return m_tabs ? dynamic_cast<IEditorView*>(m_tabs->currentWidget()) : nullptr;
}

int MainWindow::indexOfView(const IEditorView* view) const {
    if (!m_tabs) return -1;
    auto* w = dynamic_cast<QWidget*>(const_cast<IEditorView*>(view));
    return w ? m_tabs->indexOf(w) : -1;
}

void MainWindow::setTabTitleAndTooltip(int index, const QString& title, const QString& tooltip) {
    m_tabs->setTabText(index, title);
    m_tabs->setTabToolTip(index, tooltip);
}

ScintillaEditorView* MainWindow::currentScintillaView() const {
    return qobject_cast<ScintillaEditorView*>(m_tabs->currentWidget());
}

ScintillaEditorView* MainWindow::scintillaViewAt(int index) const {
    return qobject_cast<ScintillaEditorView*>(m_tabs->widget(index));
}

// ============================================================================
// UI Synchronization & Lazy AI Sidebar
// ============================================================================

void MainWindow::syncAllUiState() {
    const bool draftActive = m_drafts->isEnabled();
    m_docs->refreshAllTabTitles(draftActive, [this](const IEditorView* v) {
        return m_drafts->tooltipForDraft(v);
    });

    auto* active = currentView();
    const SelectionRange sel = (active && active->document()) ? active->document()->selection() : SelectionRange{};
    setWindowTitle(m_docs->formatWindowTitle(active, draftActive));
    m_findBar->setTargetView(active);
    m_commands->syncEditorActionStates(active, sel);
    m_statusBar->updateDocumentState(active, sel, draftActive);
    m_statusBar->updateAiStatus(m_ai->formattedStatusText());
    updateExternalBanner();

    if (m_aiSidebar) {
        m_aiSidebar->setActiveDocument(active ? active->document() : nullptr);
    }
}

void MainWindow::updateExternalBanner() {
    auto* active = currentView();
    if (active && active->document() && active->hasExternalModification()) {
        m_extChangeBanner->showForDocument(active->document()->displayName());
    } else {
        m_extChangeBanner->hide();
    }
}

bool MainWindow::isExternalBannerVisible() const {
    return m_extChangeBanner && m_extChangeBanner->isVisible();
}

AiService* MainWindow::ensureAiService() {
    return m_ai->ensureAiService();
}

AiSidebar* MainWindow::ensureAiSidebar() {
    if (!m_aiSidebar) {
        m_aiSidebar = new AiSidebar(m_ai->ensureAiService(), m_mainSplitter);
        m_aiSidebar->updateSettingsSummary(m_ai->settings());
        auto* active = currentView();
        m_aiSidebar->setActiveDocument(active ? active->document() : nullptr);
        m_mainSplitter->setSizes({820, 360});

        connect(m_aiSidebar, &AiSidebar::openSettingsRequested, this, &MainWindow::openAiSettingsDialog);
        connect(m_aiSidebar, &AiSidebar::applyReplaceSelectionRequested, this,
                [this](uint64_t docId, uint64_t ver, int64_t start, int64_t end, const QString& text) {
                    if (!m_ai->applyReplaceSelection(docId, ver, start, end, text) && m_aiSidebar) {
                        m_aiSidebar->refreshTargetStaleness();
                    }
                });
        connect(m_aiSidebar, &AiSidebar::insertAtCaretRequested, this, [this](const QString& text) {
            if (auto* v = currentView()) {
                v->insertUtf8AtCaret(text.toUtf8());
                v->focusEditor();
            }
        });
        connect(m_aiSidebar, &AiSidebar::openInNewTabRequested, this, [this](const QString& title, const QString& text) {
            createNewTab(title, text.toUtf8(), false);
        });
        connect(m_aiSidebar, &AiSidebar::statusTextChanged, m_statusBar, &StatusBarController::updateAiStatus);
    }
    return m_aiSidebar;
}

// ============================================================================
// Dialogs & Window Events
// ============================================================================

void MainWindow::openFindOrReplace(bool replaceMode) {
    auto* v = currentView();
    m_findBar->setTargetView(v);
    QString initQuery;
    if (v && v->document()) {
        const SelectionRange sel = v->document()->selection();
        if (!sel.isEmpty() && sel.selectedBytes() <= 256) {
            initQuery = QString::fromUtf8(v->document()->readRange(sel.startByte, sel.selectedBytes()));
        }
    }
    if (replaceMode) {
        m_findBar->openReplace(initQuery);
    } else {
        m_findBar->openFind(initQuery);
    }
}

void MainWindow::openFileDialog() {
    QString startDir = m_appSettings.effectiveDefaultSaveDir();
    if (auto* v = currentView(); v && v->document() && !v->document()->isUntitled()) {
        startDir = QFileInfo(v->document()->filePath()).absolutePath();
    }
    const QStringList paths = QFileDialog::getOpenFileNames(
        this,
        QStringLiteral("打开文件"),
        startDir,
        QStringLiteral("文本文件 (*.txt *.md *.csv *.tsv *.json *.xml *.log *.sql);;所有文件 (*.*)"));
    for (const QString& p : paths) {
        requestOpenFile(p);
    }
}

void MainWindow::openPreferencesDialog() {
    PreferencesDialog dlg(m_appSettings, this);
    connect(&dlg, &PreferencesDialog::applied, this, [this](const AppSettings& updated) {
        setAppSettings(updated, true);
    });
    connect(&dlg, &PreferencesDialog::openAiSettingsRequested, this, &MainWindow::openAiSettingsDialog);
    connect(&dlg, &PreferencesDialog::openTemplateManagerRequested, this, &MainWindow::openTemplateManagerDialog);
    dlg.exec();
}

void MainWindow::openAiSettingsDialog() {
    AiSettingsDialog dlg(m_ai->settings(), this);
    if (dlg.exec() == QDialog::Accepted) {
        m_ai->setSettings(dlg.resultSettings(), true);
    }
}

void MainWindow::openTemplateManagerDialog() {
    TemplateManagerDialog dlg(m_ai->templates(), this);
    if (dlg.exec() == QDialog::Accepted) {
        m_ai->setTemplates(dlg.resultTemplates(), true);
    }
}

void MainWindow::showAboutDialog() {
    QMessageBox::about(
        this,
        QStringLiteral("关于 LiteText"),
        QStringLiteral(
            "<b>LiteText 桌面文本编辑器（第一阶段 v0.1）</b><br/><br/>"
            "• 技术栈：C++20 / Qt 6 / Scintilla 5.7.0<br/>"
            "• 能力：多标签可靠读写、普通查找替换、受控 AI 侧栏与选区差异对照、手动行内补全<br/>"
            "• 插件接口声明：ABI v%1.%2（第一阶段仅声明接口，不加载外部插件）")
            .arg(LITETEXT_PLUGIN_API_VERSION_MAJOR)
            .arg(LITETEXT_PLUGIN_API_VERSION_MINOR));
}

void MainWindow::toggleAiSidebar() {
    auto* sb = ensureAiSidebar();
    const bool showNow = !sb->isVisible();
    sb->setVisible(showNow);
    m_commands->syncAiSidebarChecked(showNow);
}

void MainWindow::openAiChat(bool attachSelection) {
    auto* sb = ensureAiSidebar();
    sb->show();
    m_commands->syncAiSidebarChecked(true);
    sb->focusChat(attachSelection);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    m_findBar->cancelReplacement();
    bool draftsFlushedOk = true;
    if (m_drafts->isEnabled()) {
        draftsFlushedOk = m_drafts->flushAll();
    }
    if (!m_docs->confirmCloseAllDocuments(m_drafts->isEnabled(), draftsFlushedOk)) {
        event->ignore();
        return;
    }
    cancelFileOpen();
    m_drafts->discardPausedSession();
    m_ai->cancelAllRequests();
    event->accept();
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
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            requestOpenFile(url.toLocalFile());
        }
    }
}

// ============================================================================
// Facade Delegations
// ============================================================================

IEditorView* MainWindow::createNewTab(const QString& title, const QByteArray& initialUtf8, bool markClean) {
    return m_docs->createNewTab(title, initialUtf8, markClean);
}

void MainWindow::requestOpenFile(const QString& path, bool interactive, const FileLimits& limits) {
    m_fileOpen->enqueue(path, interactive, limits);
}

bool MainWindow::isOpeningFile() const { return m_fileOpen->busy(); }
void MainWindow::cancelFileOpen() { m_fileOpen->cancel(); }

IEditorView* MainWindow::openFile(const QString& path, bool interactive, const FileLimits& limits) {
    return m_docs->openFile(path, interactive, limits);
}

bool MainWindow::closeTab(int index, bool interactive) {
    if (index == currentTabIndex()) m_findBar->cancelReplacement();
    return m_docs->closeTab(index, interactive, m_drafts->isEnabled());
}

bool MainWindow::saveCurrentDocument(bool interactive) {
    if (m_findBar->isReplacing()) {
        statusBar()->showMessage(QStringLiteral("正在替换，请等替换完成或取消后再保存"), 3000);
        return false;
    }
    return m_docs->saveCurrentDocument(interactive);
}

bool MainWindow::saveDocumentAs(IEditorView* view, const QString& explicitPath, bool interactive) {
    if (view == currentView() && m_findBar->isReplacing()) {
        statusBar()->showMessage(QStringLiteral("正在替换，请等替换完成或取消后再保存"), 3000);
        return false;
    }
    return m_docs->saveDocumentAs(view, explicitPath, interactive);
}

QString MainWindow::resolveInitialSavePath(const IEditorView* view) const {
    return m_docs->resolveInitialSavePath(view);
}

void MainWindow::setAppSettings(const AppSettings& settings, bool persist) {
    m_findBar->cancelReplacement();
    const AppSettings previous = m_appSettings;
    m_appSettings = settings;

    ThemeManager::instance().setThemeById(m_appSettings.themeId);
    m_docs->setAppSettings(m_appSettings);

    if (m_mainToolBar) {
        m_mainToolBar->setToolButtonStyle(
            m_appSettings.showToolbarLabels ? Qt::ToolButtonTextUnderIcon : Qt::ToolButtonIconOnly);
    }
    m_commands->syncToolbarLabelsState(m_appSettings.showToolbarLabels);
    m_drafts->reconfigure(previous, m_appSettings);

    if (persist) {
        AppSettingsStore::save(m_appSettings);
    }
    syncAllUiState();
}

const AiSettings& MainWindow::aiSettings() const { return m_ai->settings(); }
void MainWindow::setAiSettings(const AiSettings& settings, bool persist) { m_ai->setSettings(settings, persist); }
const QVector<AiTemplate>& MainWindow::aiTemplates() const { return m_ai->templates(); }
void MainWindow::setAiTemplates(const QVector<AiTemplate>& templates, bool persist) { m_ai->setTemplates(templates, persist); }

bool MainWindow::invokeSelectionTemplate(const AiTemplate& tpl,
                                         bool interactive,
                                         ExtraFieldFlags preAuthorizedExtras,
                                         const AiRequestSnapshot* prebuiltSnapshot) {
    return m_ai->invokeSelectionTemplate(tpl, interactive, preAuthorizedExtras, prebuiltSnapshot);
}

bool MainWindow::triggerManualInlineCompletion(bool interactive) {
    return m_ai->triggerManualInlineCompletion(interactive);
}

void MainWindow::cancelInlineCompletion() { m_ai->cancelInlineCompletion(); }
void MainWindow::enableDraftAutoSave(const QString& customDraftDir) { m_drafts->enable(customDraftDir); }
void MainWindow::disableDraftAutoSave() { m_drafts->disable(); }
int MainWindow::restoreDraftSession() { return m_drafts->restoreSession(); }
bool MainWindow::flushAllDrafts() { return m_drafts->flushAll(); }
QString MainWindow::draftDirectory() const { return m_drafts->draftDirectory(); }

void MainWindow::setUserInteraction(IUserInteraction* customUi) {
    IUserInteraction* effective = customUi ? customUi : m_userInteraction.get();
    m_docs->setUserInteraction(effective);
    m_ai->setUserInteraction(effective);
}

} // namespace litetext
