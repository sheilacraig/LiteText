#include "CommandRegistry.h"
#include "core/document/IEditorView.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QAction>
#include <QActionGroup>
#include <QMenu>
#include <QMenuBar>
#include <QSignalBlocker>
#include <QToolBar>

namespace litetext {

CommandRegistry::CommandRegistry(QObject* parent)
    : QObject(parent) {
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &CommandRegistry::refreshIcons);
}

QAction* CommandRegistry::registerCommand(CommandId id,
                                          const QString& stableKey,
                                          const QString& text,
                                          IconId icon,
                                          bool hasIcon,
                                          const QKeySequence& shortcut,
                                          const QString& tooltip,
                                          bool checkable,
                                          const std::function<void(bool)>& handler) {
    auto* act = new QAction(text, this);
    act->setObjectName(stableKey);
    if (hasIcon) {
        act->setIcon(icon == IconId::AppLogo ? AppIcons::appIcon() : AppIcons::get(icon));
    }
    if (!shortcut.isEmpty()) {
        act->setShortcut(shortcut);
    }
    if (!tooltip.isEmpty()) {
        act->setToolTip(tooltip);
    }
    act->setCheckable(checkable);

    if (handler) {
        if (checkable) {
            connect(act, &QAction::toggled, this, handler);
        } else {
            connect(act, &QAction::triggered, this, [handler]() { handler(false); });
        }
    }

    m_actions.insert(static_cast<int>(id), act);
    m_descriptors.push_back({id, stableKey, icon, hasIcon, act});
    return act;
}

QAction* CommandRegistry::action(CommandId id) const {
    return m_actions.value(static_cast<int>(id), nullptr);
}

void CommandRegistry::populateMenuBar(QMenuBar* menuBar) {
    auto* fileMenu = menuBar->addMenu(QStringLiteral("文件(&F)"));
    fileMenu->setObjectName("fileMenu");
    fileMenu->addAction(action(CommandId::FileNew));
    fileMenu->addAction(action(CommandId::FileOpen));
    fileMenu->addAction(action(CommandId::FileSave));
    fileMenu->addAction(action(CommandId::FileSaveAs));
    fileMenu->addSeparator();
    fileMenu->addAction(action(CommandId::FileCloseTab));
    fileMenu->addAction(action(CommandId::FileExit));

    auto* editMenu = menuBar->addMenu(QStringLiteral("编辑(&E)"));
    editMenu->setObjectName("editMenu");
    editMenu->addAction(action(CommandId::EditUndo));
    editMenu->addAction(action(CommandId::EditRedo));
    editMenu->addSeparator();
    editMenu->addAction(action(CommandId::EditCut));
    editMenu->addAction(action(CommandId::EditCopy));
    editMenu->addAction(action(CommandId::EditPaste));
    editMenu->addSeparator();
    editMenu->addAction(action(CommandId::EditSelectAll));

    auto* searchMenu = menuBar->addMenu(QStringLiteral("查找(&S)"));
    searchMenu->setObjectName("searchMenu");
    searchMenu->addAction(action(CommandId::SearchFind));
    searchMenu->addAction(action(CommandId::SearchReplace));
    searchMenu->addAction(action(CommandId::SearchFindNext));
    searchMenu->addAction(action(CommandId::SearchFindPrev));

    auto* viewMenu = menuBar->addMenu(QStringLiteral("视图(&V)"));
    viewMenu->setObjectName("viewMenu");
    viewMenu->addAction(action(CommandId::ViewWordWrap));
    viewMenu->addAction(action(CommandId::ViewReadOnly));
    viewMenu->addSeparator();
    viewMenu->addAction(action(CommandId::ViewAiSidebar));
    viewMenu->addAction(action(CommandId::ViewToolbarLabels));
    viewMenu->addSeparator();
    auto* themeMenu = viewMenu->addMenu(QStringLiteral("主题"));
    themeMenu->setObjectName(QStringLiteral("themeMenu"));
    auto* themes = new QActionGroup(this);
    themes->setExclusive(true);
    for (const auto id : {CommandId::ViewThemeSystem, CommandId::ViewThemeLight, CommandId::ViewThemeDark}) {
        themes->addAction(action(id));
        themeMenu->addAction(action(id));
    }

    auto* aiMenu = menuBar->addMenu(QStringLiteral("AI(&A)"));
    aiMenu->setObjectName("aiMenu");
    aiMenu->addAction(action(CommandId::AiToggleEnabled));
    aiMenu->addAction(action(CommandId::AiOpenChat));
    m_aiTemplatesMenu = aiMenu->addMenu(AppIcons::get(IconId::AiTemplates), QStringLiteral("选区命令"));
    aiMenu->addAction(action(CommandId::AiInlineComplete));
    aiMenu->addSeparator();
    aiMenu->addAction(action(CommandId::AiOpenSettings));
    aiMenu->addAction(action(CommandId::AiOpenTemplates));

    auto* settingsMenu = menuBar->addMenu(QStringLiteral("设置(&T)"));
    settingsMenu->setObjectName("settingsMenu");
    settingsMenu->addAction(action(CommandId::SettingsPreferences));
    settingsMenu->addSeparator();
    settingsMenu->addAction(action(CommandId::AiOpenSettings));
    settingsMenu->addAction(action(CommandId::AiOpenTemplates));

    auto* helpMenu = menuBar->addMenu(QStringLiteral("帮助(&H)"));
    helpMenu->setObjectName("helpMenu");
    helpMenu->addAction(action(CommandId::HelpAbout));
}

void CommandRegistry::syncThemeState(const QString& themeId) {
    const auto check = [this, &themeId](CommandId id, const QString& value) {
        if (auto* item = action(id)) {
            // 保留状态通知，让互斥组同步 checkedAction；这里只改变勾选，不触发菜单命令。
            item->setChecked(themeId == value);
        }
    };
    check(CommandId::ViewThemeSystem, QStringLiteral("system"));
    check(CommandId::ViewThemeLight, QStringLiteral("light"));
    check(CommandId::ViewThemeDark, QStringLiteral("dark"));
}

void CommandRegistry::populateMainToolBar(QToolBar* toolBar, bool showLabels) {
    toolBar->setMovable(false);
    toolBar->setIconSize(QSize(20, 20));
    toolBar->setToolButtonStyle(showLabels ? Qt::ToolButtonTextUnderIcon : Qt::ToolButtonIconOnly);

    toolBar->addAction(action(CommandId::FileNew));
    toolBar->addAction(action(CommandId::FileOpen));
    toolBar->addAction(action(CommandId::FileSave));
    toolBar->addAction(action(CommandId::FileSaveAs));
    toolBar->addSeparator();
    toolBar->addAction(action(CommandId::EditUndo));
    toolBar->addAction(action(CommandId::EditRedo));
    toolBar->addAction(action(CommandId::EditCut));
    toolBar->addAction(action(CommandId::EditCopy));
    toolBar->addAction(action(CommandId::EditPaste));
    toolBar->addSeparator();
    toolBar->addAction(action(CommandId::SearchFind));
    toolBar->addAction(action(CommandId::SearchReplace));
    toolBar->addAction(action(CommandId::ViewWordWrap));
    toolBar->addAction(action(CommandId::ViewReadOnly));
    toolBar->addSeparator();
    toolBar->addAction(action(CommandId::AiQuickProofread));
    toolBar->addAction(action(CommandId::AiQuickRewrite));
    toolBar->addAction(action(CommandId::AiQuickTranslate));
    toolBar->addAction(action(CommandId::AiInlineComplete));
    toolBar->addAction(action(CommandId::ViewAiSidebar));
    toolBar->addAction(action(CommandId::AiOpenSettings));
}

void CommandRegistry::rebuildAiTemplateMenus(const QVector<AiTemplate>& templates,
                                             const std::function<void(const AiTemplate&)>& onInvokeTemplate) {
    if (!m_aiTemplatesMenu) return;
    m_aiTemplatesMenu->clear();
    for (const auto& tpl : templates) {
        auto* item = m_aiTemplatesMenu->addAction(AppIcons::forTemplateId(tpl.id), QString(tpl.name).replace("&", "&&"), this, [onInvokeTemplate, tpl]() {
            if (onInvokeTemplate) onInvokeTemplate(tpl);
        });
        item->setData(tpl.id);
    }
}

void CommandRegistry::execEditorContextMenu(const QPoint& globalPos,
                                            const IEditorView* view,
                                            const AiSettings& aiSettings,
                                            const QVector<AiTemplate>& templates,
                                            const std::function<void(const AiTemplate&)>& onInvokeTemplate,
                                            const std::function<void()>& onAskInSidebar,
                                            QWidget* parentWidget) {
    if (!view || !view->document()) return;
    syncEditorActionStates(view);

    QMenu menu(parentWidget);
    menu.addAction(action(CommandId::EditUndo));
    menu.addAction(action(CommandId::EditRedo));
    menu.addSeparator();
    menu.addAction(action(CommandId::EditCut));
    menu.addAction(action(CommandId::EditCopy));
    menu.addAction(action(CommandId::EditPaste));
    menu.addAction(action(CommandId::EditSelectAll));
    if (parentWidget) {
        if (auto* styles=parentWidget->findChild<QMenu*>("textStylesMenu")) menu.addMenu(styles);
    }
    menu.addSeparator();

    const bool hasSel = !view->document()->selection().isEmpty();
    auto* aiSub = menu.addMenu(
        AppIcons::get(IconId::AiSparkle),
        aiSettings.enabled ? QStringLiteral("AI 选区命令") : QStringLiteral("AI 选区命令（已关闭）"));
    aiSub->setEnabled(aiSettings.enabled);
    for (const auto& tpl : templates) {
        auto* act = aiSub->addAction(AppIcons::forTemplateId(tpl.id), QString(tpl.name).replace("&", "&&"), [onInvokeTemplate, tpl]() {
            if (onInvokeTemplate) onInvokeTemplate(tpl);
        });
        act->setEnabled(hasSel);
    }
    aiSub->addSeparator();
    aiSub->addAction(AppIcons::get(IconId::AiChat), QStringLiteral("带选区在 AI 侧栏追问"), [onAskInSidebar]() {
        if (onAskInSidebar) onAskInSidebar();
    })->setEnabled(hasSel);

    menu.exec(globalPos);
}

void CommandRegistry::syncEditorActionStates(const IEditorView* view) {
    const SelectionRange sel = (view && view->document()) ? view->document()->selection() : SelectionRange{};
    syncEditorActionStates(view, sel);
}

void CommandRegistry::syncEditorActionStates(const IEditorView* view, const SelectionRange& sel) {
    const IDocument* doc = view ? view->document() : nullptr;
    const bool hasDoc = (doc != nullptr);
    const bool readOnly = hasDoc && doc->isReadOnly();
    const bool hasSel = hasDoc && !sel.isEmpty();

    if (auto* a = action(CommandId::EditUndo)) a->setEnabled(hasDoc && doc->canUndo());
    if (auto* a = action(CommandId::EditRedo)) a->setEnabled(hasDoc && doc->canRedo());
    if (auto* a = action(CommandId::EditCut))  a->setEnabled(hasSel && !readOnly);
    if (auto* a = action(CommandId::EditCopy)) a->setEnabled(hasSel);
    if (auto* a = action(CommandId::EditPaste)) a->setEnabled(hasDoc && !readOnly);
    if (auto* a = action(CommandId::EditSelectAll)) a->setEnabled(hasDoc);

    if (auto* a = action(CommandId::ViewWordWrap); a) {
        QSignalBlocker b(a);
        a->setEnabled(hasDoc && !doc->usesLongLineMode());
        a->setChecked(hasDoc && view->wordWrap());
    }
    if (auto* a = action(CommandId::ViewReadOnly); a) {
        QSignalBlocker b(a);
        a->setEnabled(hasDoc && !doc->isApplyingReplacement() && !doc->isPagedSaving());
        a->setChecked(hasDoc && doc->isUserReadOnly());
    }
}

void CommandRegistry::syncAiSettingsState(const AiSettings& settings) {
    if (auto* a = action(CommandId::AiToggleEnabled)) {
        QSignalBlocker b(a);
        a->setChecked(settings.enabled);
    }
    if (auto* a = action(CommandId::AiInlineComplete)) {
        const QKeySequence shortcut(settings.inlineShortcut);
        a->setShortcut({});
        const auto actions = (parent() ? parent() : this)->findChildren<QAction*>();
        for (const auto* item : actions) {
            if (item == a || shortcut.isEmpty()) continue;
            for (const auto& bound : item->shortcuts()) {
                if (bound.isEmpty()) continue;
                if (shortcut.matches(bound) != QKeySequence::NoMatch ||
                    bound.matches(shortcut) != QKeySequence::NoMatch) {
                    QString label = item->text();
                    label.remove(QLatin1Char('&'));
                    a->setStatusTip(tr("快捷键与“%1”冲突，请在 AI 设置中修改").arg(label));
                    return;
                }
            }
        }
        a->setStatusTip({});
        a->setShortcut(shortcut);
    }
}

void CommandRegistry::syncToolbarLabelsState(bool showLabels) {
    if (auto* a = action(CommandId::ViewToolbarLabels)) {
        QSignalBlocker b(a);
        a->setChecked(showLabels);
    }
}

void CommandRegistry::syncAiSidebarChecked(bool visible) {
    if (auto* a = action(CommandId::ViewAiSidebar)) {
        QSignalBlocker b(a);
        a->setChecked(visible);
    }
}

void CommandRegistry::refreshIcons() {
    if (m_aiTemplatesMenu)
        for (auto* item : m_aiTemplatesMenu->actions())
            item->setIcon(AppIcons::forTemplateId(item->data().toString()));
    for (const auto& d : m_descriptors) {
        if (d.hasIcon && d.action) {
            d.action->setIcon(d.icon == IconId::AppLogo ? AppIcons::appIcon() : AppIcons::get(d.icon));
        }
    }
    if (m_aiTemplatesMenu) {
        m_aiTemplatesMenu->setIcon(AppIcons::get(IconId::AiTemplates));
    }
}

} // namespace litetext
