#pragma once

#include "IEditorHost.h"
#include "IUserInteraction.h"
#include "SaveController.h"
#include "core/document/FileMetadata.h"
#include "core/storage/AppSettings.h"

#include <QFileSystemWatcher>
#include <QObject>
#include <QHash>
#include <QString>
#include <functional>
#include <utility>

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
    using DraftSaveDeferrer = std::function<bool(std::function<void()>)>;
    void setDraftSaveDeferrer(DraftSaveDeferrer deferrer) { m_draftSaveDeferrer = std::move(deferrer); }
    using ReloadHandler = std::function<void(const QString&, const FileLimits&, uint64_t, uint64_t)>;
    void setReloadHandler(ReloadHandler handler) { m_reloadHandler = std::move(handler); }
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
    // 返回是否已接受保存请求；写盘结果通过 saveFinished 返回。
    bool saveCurrentDocument(bool interactive = true);
    bool saveDocumentAs(IEditorView* view,
                        const QString& explicitPath = {},
                        bool interactive = true);
    bool isSaving() const { return m_saver.busy() || m_deferredSaveDocId != 0; }
    bool setSaveWriter(SaveController::Writer writer) { return m_saver.setWriter(std::move(writer)); }
    void beginCloseAll() { ++m_closeGeneration; m_closeAfterSave.reset(); m_closeDiscardedDocs.clear(); }
    QStringList discardedDrafts() const;
    void recordDraftWrite(uint64_t docId, const QString& path, const FileDiskMeta& meta);
    void cancelCloseAll() { m_closeDiscardedDocs.clear(); }
    bool closeTab(int index, bool interactive = true, bool draftAutoSaveActive = false);
    bool reloadCurrentFromDisk(bool interactive = true);
    bool reloadPrepared(const QString& path, uint64_t id, uint64_t version, const PreparedLoad& prepared);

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
    void saveDeferred();
    void saveFinished(uint64_t docId, bool ok);
    void saveStatusChanged(const QString& message);
    void documentSaved(IEditorView* view, const QString& clearedDraftId);
    void documentClosed(uint64_t docId, const QString& closedDraftId);
    void documentReloaded(IEditorView* view);
    void externalFileModified(const QString& path);
    void uiSyncRequested();

private slots:
    void onWatchedFileChanged(const QString& path);

private:
    IUserInteraction* interaction(bool interactive) const;
    void notifyReloaded(IEditorView* view);
    void watchFilePath(const QString& path);
    void unwatchFilePathIfUnused(const QString& path);
    bool savingDocument(uint64_t id) const { return m_savingDocId == id || m_deferredSaveDocId == id; }
    IEditorView* unchangedView(uint64_t id, uint64_t version) const;
    bool isCurrentDocument(uint64_t id) const;
    bool targetInUse(uint64_t id, const QString& path) const;
    bool saveView(IEditorView* view, bool interactive);
    bool requestSave(IEditorView* view, const QString& path, bool interactive, bool saveAs,
                     std::optional<FileDiskMeta> expectedMeta);
    void completeSave(const SaveRequest& request, const SaveResult& result);
    bool reloadFromDisk(bool interactive, bool confirmDiscard);
    void finishSave(uint64_t docId, bool ok);

    IEditorHost* m_host = nullptr;
    IUserInteraction* m_ui = nullptr;
    NullUserInteraction m_nullUi;
    AppSettings m_appSettings;
    QFileSystemWatcher m_fileWatcher;
    int m_untitledCounter = 1;
    DraftSaveDeferrer m_draftSaveDeferrer;
    ReloadHandler m_reloadHandler;
    SaveController m_saver;
    uint64_t m_savingDocId = 0;
    uint64_t m_deferredSaveDocId = 0;
    QString m_saveTargetKey;
    FileDiskMeta m_deferredExpected;
    uint64_t m_closeGeneration = 0;
    struct PendingClose {
        uint64_t docId;
        bool interactive;
        bool waitingForExistingSave = false;
    };
    std::optional<PendingClose> m_closeAfterSave;
    QHash<uint64_t, uint64_t> m_closeDiscardedDocs;
};

} // namespace litetext
