#pragma once

#include "ai/AiTypes.h"
#include "app/IEditorHost.h"
#include "core/document/FileMetadata.h"
#include "core/storage/AppSettings.h"

#include <QMainWindow>
#include <QVector>
#include <memory>

class QSplitter;
class QTabWidget;
class QToolBar;

namespace litetext {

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
    explicit MainWindow(bool loadPersistedSettings = true, QWidget* parent = nullptr);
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
    int indexOfView(const IEditorView* view) const override;
    void setTabTitleAndTooltip(int index, const QString& title, const QString& tooltip) override;

    // Concrete Scintilla view accessors (convenience for Qt event tests / benchmarks)
    ScintillaEditorView* currentScintillaView() const;
    ScintillaEditorView* scintillaViewAt(int index) const;

    // Facade accessors for controllers & components
    DocumentManager* documentManager() const { return m_docs; }
    DraftSessionController* draftController() const { return m_drafts; }
    AiController* aiController() const { return m_ai; }
    CommandRegistry* commandRegistry() const { return m_commands; }
    FindReplaceBar* findReplaceBar() const { return m_findBar; }
    AiSidebar* ensureAiSidebar();
    AiService* ensureAiService();

    // Convenience facade methods delegating to controllers
    IEditorView* createNewTab(const QString& title = {}, const QByteArray& initialUtf8 = {}, bool markClean = true);
    IEditorView* openFile(const QString& path, bool interactive = true, const FileLimits& limits = FileLimits{});
    void requestOpenFile(const QString& path, bool interactive = true, const FileLimits& limits = {});
    bool isOpeningFile() const;
    void cancelFileOpen();
    bool closeTab(int index, bool interactive = true);
    bool saveCurrentDocument(bool interactive = true);
    bool saveDocumentAs(IEditorView* view, const QString& explicitPath = {}, bool interactive = true);
    QString resolveInitialSavePath(const IEditorView* view) const;

    const AppSettings& appSettings() const { return m_appSettings; }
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
    bool flushAllDrafts();
    QString draftDirectory() const;

    // Optional override for injecting mock/headless user prompts in tests (nullptr restores default Qt dialogs)
    void setUserInteraction(IUserInteraction* customUi);

    bool isExternalBannerVisible() const;

signals:
    void firstPaintReady();

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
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

    AppSettings m_appSettings;

    // Controllers & services
    std::unique_ptr<QtUserInteraction> m_userInteraction;
    DocumentManager* m_docs = nullptr;
    FileOpenQueue* m_fileOpen = nullptr;
    DraftSessionController* m_drafts = nullptr;
    AiController* m_ai = nullptr;
    CommandRegistry* m_commands = nullptr;
    StatusBarController* m_statusBar = nullptr;

    // UI widgets
    QToolBar* m_mainToolBar = nullptr;
    QSplitter* m_mainSplitter = nullptr;
    ExternalChangeBanner* m_extChangeBanner = nullptr;
    FindReplaceBar* m_findBar = nullptr;
    QTabWidget* m_tabs = nullptr;
    AiSidebar* m_aiSidebar = nullptr;
};

} // namespace litetext
