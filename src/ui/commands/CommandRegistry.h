#pragma once

#include "ai/AiTypes.h"
#include "ui/icons/IconId.h"

#include <QHash>
#include <QKeySequence>
#include <QObject>
#include <QString>
#include <QVector>
#include <functional>

class QAction;
class QMenu;
class QMenuBar;
class QPoint;
class QToolBar;

namespace litetext {

class IEditorView;
struct SelectionRange;

enum class CommandId {
    FileNew,
    FileOpen,
    FileSave,
    FileSaveAs,
    FileCloseTab,
    FileExit,

    EditUndo,
    EditRedo,
    EditCut,
    EditCopy,
    EditPaste,
    EditSelectAll,

    SearchFind,
    SearchReplace,
    SearchFindNext,
    SearchFindPrev,

    ViewWordWrap,
    ViewReadOnly,
    ViewAiSidebar,
    ViewToolbarLabels,
    ViewThemeSystem,
    ViewThemeLight,
    ViewThemeDark,

    AiToggleEnabled,
    AiOpenChat,
    AiInlineComplete,
    AiQuickProofread,
    AiQuickRewrite,
    AiQuickTranslate,
    AiOpenSettings,
    AiOpenTemplates,

    SettingsPreferences,
    HelpAbout
};

struct CommandDescriptor {
    CommandId id;
    QString stableKey; // e.g. "file.new" (ready for Phase 5 Quick Launch Command Palette & PluginApi)
    IconId icon = IconId::AppLogo;
    bool hasIcon = true;
    QAction* action = nullptr;
};

// Centralized Command & Action Registry.
// Single source of truth for MenuBar, Main ToolBar, Editor Context Menu, shortcuts, and dynamic action state.
class CommandRegistry : public QObject {
    Q_OBJECT
public:
    explicit CommandRegistry(QObject* parent = nullptr);

    QAction* registerCommand(CommandId id,
                             const QString& stableKey,
                             const QString& text,
                             IconId icon,
                             bool hasIcon,
                             const QKeySequence& shortcut,
                             const QString& tooltip,
                             bool checkable,
                             const std::function<void(bool)>& handler);

    QAction* action(CommandId id) const;
    const QVector<CommandDescriptor>& allCommands() const { return m_descriptors; }

    void populateMenuBar(QMenuBar* menuBar);
    void populateMainToolBar(QToolBar* toolBar, bool showLabels);
    void rebuildAiTemplateMenus(const QVector<AiTemplate>& templates,
                                const std::function<void(const AiTemplate&)>& onInvokeTemplate);

    void execEditorContextMenu(const QPoint& globalPos,
                               const IEditorView* view,
                               const AiSettings& aiSettings,
                               const QVector<AiTemplate>& templates,
                               const std::function<void(const AiTemplate&)>& onInvokeTemplate,
                               const std::function<void()>& onAskInSidebar,
                               QWidget* parentWidget);

    void syncEditorActionStates(const IEditorView* view);
    void syncEditorActionStates(const IEditorView* view, const SelectionRange& sel);
    void syncAiSettingsState(const AiSettings& settings);
    void syncToolbarLabelsState(bool showLabels);
    void syncThemeState(const QString& themeId);
    void syncAiSidebarChecked(bool visible);
    void refreshIcons();

private:
    QHash<int, QAction*> m_actions;
    QVector<CommandDescriptor> m_descriptors;
    QMenu* m_aiTemplatesMenu = nullptr;
};

} // namespace litetext
