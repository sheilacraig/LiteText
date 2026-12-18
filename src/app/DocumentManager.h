#pragma once

#include "IEditorHost.h"
#include "IUserInteraction.h"
#include "core/document/FileMetadata.h"
#include "core/storage/AppSettings.h"

#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <functional>

namespace litetext {

// Pure application controller owning document & tab lifecycle, file deduplication,
// external file watching, disambiguated tab title formatting, and save/reload workflows.
class DocumentManager : public QObject {
    Q_OBJECT
public:
    DocumentManager(IEditorHost* host,
                    IUserInteraction* ui,
                    QObject* parent = nullptr);

    void setUserInteraction(IUserInteraction* ui) { m_ui = ui; }
    void setAppSettings(const AppSettings& settings);
    const AppSettings& appSettings() const { return m_appSettings; }

    IEditorView* createNewTab(const QString& title = {},
                              const QByteArray& initialUtf8 = {},
                              bool markClean = true);
    IEditorView* activateIfOpen(const QString& path);
    using PreparedLoad = std::function<PreflightResult(IEditorView*)>;
    IEditorView* openFile(const QString& path,
                          bool interactive = true,
                          const FileLimits& limits = FileLimits{},
                          const PreparedLoad& prepared = {});
    bool saveCurrentDocument(bool interactive = true);
    bool saveDocumentAs(IEditorView* view,
                        const QString& explicitPath = {},
                        bool interactive = true);
    bool closeTab(int index, bool interactive = true, bool draftAutoSaveActive = false);
    bool reloadCurrentFromDisk(bool interactive = true);

    // Returns true if window close may proceed (all dirty named files & un-persisted untitled drafts handled)
    bool confirmCloseAllDocuments(bool draftAutoSaveActive, bool draftsFlushedOk = true);

    IEditorView* findViewByDocId(uint64_t docId) const;
    QString resolveInitialSavePath(const IEditorView* view) const;
    void updateUntitledCounterFromTitle(const QString& title);

    using DraftTooltipProvider = std::function<QString(const IEditorView*)>;
    void refreshAllTabTitles(bool draftAutoSaveActive, const DraftTooltipProvider& draftTooltipFn = {});
    QString formatWindowTitle(const IEditorView* view, bool draftAutoSaveActive) const;

signals:
    void documentOpened(IEditorView* view);
    void aboutToSaveDraft();
    void documentSaved(IEditorView* view, const QString& clearedDraftId);
    void documentClosed(uint64_t docId, const QString& closedDraftId);
    void documentReloaded(IEditorView* view);
    void externalFileModified(const QString& path);
    void uiSyncRequested();

private slots:
    void onWatchedFileChanged(const QString& path);

private:
    IUserInteraction* interaction(bool interactive) const;
    void watchFilePath(const QString& path);
    void unwatchFilePathIfUnused(const QString& path);
    bool confirmSaveBeforeClose(IEditorView* view, bool interactive);

    IEditorHost* m_host = nullptr;
    IUserInteraction* m_ui = nullptr;
    NullUserInteraction m_nullUi;
    AppSettings m_appSettings;
    QFileSystemWatcher m_fileWatcher;
    int m_untitledCounter = 1;
};

} // namespace litetext
