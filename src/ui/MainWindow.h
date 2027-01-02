#pragma once

#include "ai/AiTypes.h"
#include "app/IEditorHost.h"
#include "app/DraftSessionController.h"
#include "core/document/FileMetadata.h"
#include "core/storage/AppSettings.h"

#include <QMainWindow>
#include <QPair>
#include <QPointer>
#include <QVector>
#include <memory>

class QDockWidget;
class QSplitter;
class QTabWidget;
class QToolBar;
class QPushButton;

namespace litetext {
class EditorTools;
class WorkspaceController;

class AiController;
class AiService;
class AiSidebar;
class CommandRegistry;
class DocumentManager;
class DraftSessionController;
class ExternalChangeBanner;
class FindReplaceBar;
class FileOpenQueue;
class IUserInteraction;
class QtUserInteraction;
class ScintillaEditorView;
class StatusBarController;

// Thin top-level application shell assembling pure controllers (DocumentManager,
// DraftSessionController, AiController) with modular UI components (CommandRegistry,
// FindReplaceBar, ExternalChangeBanner, StatusBarController, lazy AiSidebar).
class MainWindow : public QMainWindow, public IEditorHost {
    Q_OBJECT
public:
    explicit MainWindow(bool loadPersistedSettings = true, QWidget* parent = nullptr,
                        DraftSessionController::DraftWriter draftWriter = {});
    ~MainWindow() override;

    // IEditorHost
    IEditorView* createEditorView() override;
    int addViewTab(IEditorView* view, const QString& label) override;
    void removeAndDestroyTab(int index) override;
    int tabCount() const override;
    int currentTabIndex() const override;
    void setCurrentTabIndex(int index) override;
    IEditorView* viewAt(int index) const override;
    IEditorView* currentView() const override;
    bool isTabPinned(int index) const override;
    int indexOfView(const IEditorView* view) const override;
    void setTabTitleAndTooltip(int index, const QString& title, const QString& tooltip) override;

    // Concrete Scintilla view accessors (convenience for Qt event tests / benchmarks)
    ScintillaEditorView* currentScintillaView() const;
    ScintillaEditorView* scintillaViewAt(int index) const;

    // Facade accessors for controllers & components
    EditorTools* editorTools() const { return m_tools; }
    DocumentManager* documentManager() const { return m_docs; }
    DraftSessionController* draftController() const { return m_drafts; }
    AiController* aiController() const { return m_ai; }
    CommandRegistry* commandRegistry() const { return m_commands; }
    FindReplaceBar* findReplaceBar() const { return m_findBar; }
    AiSidebar* ensureAiSidebar();
    void showAiSidebar();
    AiService* ensureAiService();

    // Convenience facade methods delegating to controllers
    IEditorView* createNewTab(const QString& title = {}, const QByteArray& initialUtf8 = {}, bool markClean = true);
    IEditorView* openFile(const QString& path, bool interactive = true, const FileLimits& limits = FileLimits{});
    void requestOpenFile(const QString& path, bool interactive = true, const FileLimits& limits = {});
    bool isOpeningFile() const;
    void cancelFileOpen();
    bool requestModeChange(uint64_t id, uint64_t version, bool paged, const QString& encoding = {});
    bool closeTab(int index, bool interactive = true) override;
    // 异步保存入口，返回是否接受请求；完成状态见 DocumentManager::saveFinished。
    bool saveCurrentDocument(bool interactive = true);
    bool saveDocumentAs(IEditorView* view, const QString& explicitPath = {}, bool interactive = true);
    QString resolveInitialSavePath(const IEditorView* view) const;

    const AppSettings& appSettings() const { return m_appSettings; }
    const AppSettingsLoadStatus& settingsLoadStatus() const { return m_settingsLoadStatus; }
    void setAppSettings(const AppSettings& settings, bool persist = false);

    const AiSettings& aiSettings() const;
    void setAiSettings(const AiSettings& settings, bool persist = false);
    const QVector<AiTemplate>& aiTemplates() const;
    void setAiTemplates(const QVector<AiTemplate>& templates, bool persist = false);

    bool invokeSelectionTemplate(const AiTemplate& tpl,
                                 bool interactive = true,
                                 ExtraFieldFlags preAuthorizedExtras = ExtraField::None,
                                 const AiRequestSnapshot* prebuiltSnapshot = nullptr);
    bool triggerManualInlineCompletion(bool interactive = true);
    void cancelInlineCompletion();

    void enableDraftAutoSave(const QString& customDraftDir = {});
    void disableDraftAutoSave();
    int restoreDraftSession();
    quint64 flushAllDrafts(int timeoutMs = 10000);
    QString draftDirectory() const;

    // Optional override for injecting mock/headless user prompts in tests (nullptr restores default Qt dialogs)
    void setUserInteraction(IUserInteraction* customUi);

    bool isExternalBannerVisible() const;

signals:
    void firstPaintReady();
    void closeFinished(bool accepted);

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    friend class EditorTools;
    friend class WorkspaceController;
    void bindEditorView(ScintillaEditorView* view);
    void buildWorkspace();
    void buildToolBars();
    void buildStatusBar();
    void connectDocumentSignals();
    void connectAiSignals();
    void registerAllCommands();
    void applyTheme();
    void syncAllUiState();
    void updateExternalBanner();
    void openFindOrReplace(bool replaceMode);
    void openFileDialog();
    void openPreferencesDialog();
    void openAiSettingsDialog();
    void openTemplateManagerDialog();
    void showAboutDialog();
    void toggleAiSidebar();
    void openAiChat(bool attachSelection);
    void handleCloseFlush(quint64 requestId, bool ok);
    void confirmClose(bool draftsFlushedOk);
    void beginCloseFlush();
    void resetClose(const QString& message = {});
    void setClosePending(bool pending);

    enum class ClosePhase { Idle, WaitingForSave, Flushing, Confirming, Saving, Draining, Workspace, Ready };
    ClosePhase m_closePhase = ClosePhase::Idle;
    quint64 m_closeRequest = 0;
    bool m_closeDraftsFlushedOk = true;
    QVector<QPair<QPointer<QWidget>, bool>> m_closeWidgetStates;
    QPushButton* m_cancelClose = nullptr;

    AppSettings m_appSettings;
    AppSettingsLoadStatus m_settingsLoadStatus;

    // Controllers & services
    std::unique_ptr<QtUserInteraction> m_userInteraction;
    IUserInteraction* m_activeUserInteraction = nullptr;
    DocumentManager* m_docs = nullptr;
    FileOpenQueue* m_fileOpen = nullptr;
    WorkspaceController* m_workspace = nullptr;
    DraftSessionController* m_drafts = nullptr;
    AiController* m_ai = nullptr;
    CommandRegistry* m_commands = nullptr;
    StatusBarController* m_statusBar = nullptr;

    // UI widgets
    QToolBar* m_mainToolBar = nullptr;
    QToolBar* m_styleToolBar = nullptr;
    QSplitter* m_mainSplitter = nullptr;
    QHash<uint64_t, FileDiskMeta> m_ignoredChanges;
    ExternalChangeBanner* m_extChangeBanner = nullptr;
    FindReplaceBar* m_findBar = nullptr;
    EditorTools* m_tools = nullptr;
    QTabWidget* m_tabs = nullptr;
    AiSidebar* m_aiSidebar = nullptr;
};

} // namespace litetext
