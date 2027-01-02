#include "MainWindow.h"
#include "WorkspaceController.h"
#include "app/AiController.h"
#include "app/DocumentManager.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/widgets/FindReplaceBar.h"
#include "litetext/PluginApi.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/theme/ThemeManager.h"
#include <QAction>
#include <QApplication>
#include "ui/ai/AiSidebar.h"
#include "ui/editor/EditorTools.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QFileDialog>
#include <QFileInfo>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QStatusBar>
#include <QTextEdit>
#include <QToolBar>

namespace litetext {

void MainWindow::buildToolBars() {
    registerAllCommands();
    m_commands->populateMenuBar(menuBar());
    m_mainToolBar = addToolBar(QStringLiteral("主工具栏"));
    m_commands->populateMainToolBar(m_mainToolBar, m_appSettings.showToolbarLabels);
    addToolBarBreak();
    m_styleToolBar = addToolBar(tr("文本样式"));
    m_styleToolBar->setObjectName("textStylesToolBar");
    m_styleToolBar->setMovable(false);
    m_styleToolBar->setIconSize(m_mainToolBar->iconSize());
    m_styleToolBar->setToolButtonStyle(m_mainToolBar->toolButtonStyle());
    connect(m_mainToolBar, &QToolBar::toolButtonStyleChanged, m_styleToolBar, &QToolBar::setToolButtonStyle);
    m_commands->rebuildAiTemplateMenus(m_ai->templates(), [this](const AiTemplate& tpl) {
        m_ai->invokeSelectionTemplate(tpl, true);
    });
    m_commands->syncToolbarLabelsState(m_appSettings.showToolbarLabels);
    m_commands->syncThemeState(m_appSettings.themeId);
}

void MainWindow::registerAllCommands() {
    auto reg = [this](CommandId id, const char* key, const QString& text, IconId icon, bool hasIcon,
                      const QKeySequence& ks, const QString& tip, bool checkable,
                      std::function<void(bool)> fn) {
        if (id == CommandId::EditUndo || id == CommandId::EditRedo || id == CommandId::EditCut ||
            id == CommandId::EditCopy || id == CommandId::EditPaste || id == CommandId::EditSelectAll) {
            fn = [this, id, edit = std::move(fn)](bool checked) {
                auto* focus = QApplication::focusWidget();
                if (m_aiSidebar && focus && (focus == m_aiSidebar || m_aiSidebar->isAncestorOf(focus))) {
                    auto dispatchTextWidget = [&](auto* w) {
                        if (id == CommandId::EditUndo) { if (!w->isReadOnly()) w->undo(); }
                        else if (id == CommandId::EditRedo) { if (!w->isReadOnly()) w->redo(); }
                        else if (id == CommandId::EditCut) { if (!w->isReadOnly()) w->cut(); }
                        else if (id == CommandId::EditCopy) { w->copy(); }
                        else if (id == CommandId::EditPaste) { if (!w->isReadOnly()) w->paste(); }
                        else if (id == CommandId::EditSelectAll) { w->selectAll(); }
                    };
                    if (auto* le = qobject_cast<QLineEdit*>(focus)) { dispatchTextWidget(le); return; }
                    if (auto* pte = qobject_cast<QPlainTextEdit*>(focus)) { dispatchTextWidget(pte); return; }
                    if (auto* te = qobject_cast<QTextEdit*>(focus)) { dispatchTextWidget(te); return; }
                }
                edit(checked);
            };
        }
        m_commands->registerCommand(id, QString::fromLatin1(key), text, icon, hasIcon, ks, tip, checkable, std::move(fn));
    };

    // 文件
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

    // 编辑操作通过视图和文档接口分发。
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

    // 查找与替换
    reg(CommandId::SearchFind, "search.find", QStringLiteral("查找(&F)..."), IconId::Find, true, QKeySequence::Find,
        QStringLiteral("查找文本 (Ctrl+F)"), false, [this](bool) { openFindOrReplace(false); });
    reg(CommandId::SearchReplace, "search.replace", QStringLiteral("替换(&H)..."), IconId::Replace, true,
        QKeySequence(QStringLiteral("Ctrl+H")), QStringLiteral("查找并替换 (Ctrl+H)"), false,
        [this](bool) { openFindOrReplace(true); });
    reg(CommandId::SearchFindNext, "search.find_next", QStringLiteral("查找下一个"), IconId::FindNext, true,
        QKeySequence(QStringLiteral("F3")), {}, false, [this](bool) { m_findBar->findNextAction(); });
    reg(CommandId::SearchFindPrev, "search.find_prev", QStringLiteral("查找上一个"), IconId::FindPrev, true,
        QKeySequence(QStringLiteral("Shift+F3")), {}, false, [this](bool) { m_findBar->findPreviousAction(); });

    // 视图
    reg(CommandId::ViewWordWrap, "view.word_wrap", QStringLiteral("自动换行(&W)"), IconId::WordWrap, true, {},
        QStringLiteral("切换自动换行显示（不修改实际换行符）"), true, [this](bool checked) {
            if (auto* v = currentView()) {
                v->setWordWrap(checked);
                if (m_tools && v == m_tools->secondView() && m_tools->splitSource()) {
                    m_tools->splitSource()->setWordWrap(checked);
                } else if (m_tools && v == m_tools->splitSource() && m_tools->secondView()) {
                    m_tools->secondView()->setWordWrap(checked);
                }
                m_workspace->schedule();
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
            if (!AppSettingsStore::save(m_appSettings))
                statusBar()->showMessage(tr("工具栏已更新，但未能保存设置。"), 5000);
        });
    const auto chooseTheme = [this](const QString& themeId, bool checked) {
        if (!checked) return;
        m_appSettings.themeId = themeId;
        ThemeManager::instance().setThemeById(themeId);
        m_commands->syncThemeState(themeId);
        if (!AppSettingsStore::save(m_appSettings)) {
            statusBar()->showMessage(tr("主题已切换，但设置保存失败，下次启动可能无法恢复。"), 5000);
        }
    };
    const auto registerTheme = [this, &reg, chooseTheme](CommandId id, const char* key,
                                                        const QString& label, const QString& themeId) {
        reg(id, key, label, IconId::AppLogo, false, {}, {}, true, {});
        // 用户触发时才保存；设置页同步勾选时仍须通知 QActionGroup，但不执行命令。
        connect(m_commands->action(id), &QAction::triggered, this,
            [chooseTheme, themeId](bool checked) { chooseTheme(themeId, checked); });
    };
    registerTheme(CommandId::ViewThemeSystem, "view.theme.system", tr("跟随系统"), QStringLiteral("system"));
    registerTheme(CommandId::ViewThemeLight, "view.theme.light", tr("浅色"), QStringLiteral("light"));
    registerTheme(CommandId::ViewThemeDark, "view.theme.dark", tr("深色"), QStringLiteral("dark"));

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

    // 设置与帮助
    reg(CommandId::SettingsPreferences, "settings.preferences", QStringLiteral("配置(&C)..."), IconId::Preferences, true,
        QKeySequence(QStringLiteral("Ctrl+,")),
        QStringLiteral("配置默认保存路径、字体、缩进、草稿目录等选项 (Ctrl+,)"), false,
        [this](bool) { openPreferencesDialog(); });
    reg(CommandId::HelpAbout, "help.about", QStringLiteral("关于 LiteText"), IconId::AppLogo, true, {}, {}, false,
        [this](bool) { showAboutDialog(); });
}

void MainWindow::openFindOrReplace(bool replaceMode) {
    if (m_findBar->isReplacing()) return;
    auto* v = currentView();
    m_findBar->setTargetView(v);
    QString initQuery;
    if (v && v->document()) {
        const SelectionRange sel = v->document()->selection();
        if (!sel.isEmpty() && sel.selectedBytes() <= 256) {
            initQuery = QString::fromUtf8(v->document()->readRange(sel.startByte, sel.selectedBytes()));
        }
    }
    if (auto* editor = currentScintillaView(); editor && editor->document()) {
        const auto sel = editor->document()->selection();
        const bool multiLine = !sel.isEmpty() && editor->send(SCI_LINEFROMPOSITION, sel.startByte) !=
                                                 editor->send(SCI_LINEFROMPOSITION, sel.endByte);
        if (multiLine) m_findBar->setSelectionOnly(true);
        else if (!m_findBar->isVisible()) m_findBar->setSelectionOnly(false);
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

void MainWindow::showAboutDialog() {
    QMessageBox::about(
        this,
        QStringLiteral("关于 LiteText"),
        QStringLiteral(
            "<b>LiteText 桌面文本编辑器 v%1</b><br/><br/>"
            "• 技术栈：C++20 / Qt 6 / Scintilla 5.7.0<br/>"
            "• 能力：多标签可靠读写、普通查找替换、受控 AI 侧栏与选区差异对照、手动行内补全<br/>"
            "• 插件接口声明：ABI v%2.%3（仅声明接口，不加载外部插件）")
            .arg(QCoreApplication::applicationVersion().toHtmlEscaped())
            .arg(LITETEXT_PLUGIN_API_VERSION_MAJOR)
            .arg(LITETEXT_PLUGIN_API_VERSION_MINOR));
}

} // namespace litetext
