#pragma once

#include "core/document/EolStyle.h"
#include "core/io/PagedFile.h"
#include "core/document/FileMetadata.h"
#include "core/document/IDocument.h"
#include "core/document/IPagedDocument.h"
#include "core/document/ISearchableDocument.h"
#include "core/storage/DraftStore.h"
#include "core/storage/TextMarks.h"
#include "core/async/SerialTaskQueue.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

class ScintillaEditBase;
namespace Scintilla { class ILoader; }

namespace litetext {

// 文档缓冲区保留样式存储，语言切换无需重建正文或撤销历史。
// Separated from ScintillaEditorView so multiple views (Phase 2 Split View) can bind
// to the same std::shared_ptr<ScintillaDocument>, and consumers depend on IDocument / ISearchableDocument.
class ScintillaDocument : public QObject, public IDocument, public IPagedDocument, public ISearchableDocument {
    Q_OBJECT
public:
    explicit ScintillaDocument(QObject* parent = nullptr);
    ~ScintillaDocument() override;

    void attachPrimaryView(ScintillaEditBase* view);
    void setActiveView(ScintillaEditBase* view);
    void detachView(ScintillaEditBase* view);
    intptr_t nativeDocPointer() const;
    bool ensureStyleStorage();
    void applyMark(TextMarks::Attribute attribute,int color=-1);
    bool hasMark(TextMarks::Attribute attribute) const;
    const TextMarks::Spans& marks() const { return m_marks.spans(); }
    uint64_t markVersion() const { return m_markVersion; }
    void captureSaveMetadata() override;
    static std::shared_ptr<Scintilla::ILoader> createLoader(int64_t reserve);

    // IDocument
    uint64_t docId() const override { return m_docId; }
    uint64_t contentVersion() const override { return m_contentVersion; }
    uint64_t viewVersion() const override { return m_contentVersion + m_pageVersion; }
    TextLanguage languageSelection() const override { return m_languageSelection; }
    TextLanguage effectiveLanguage() const override {
        return m_languageSelection == TextLanguage::Automatic ? m_detectedLanguage : m_languageSelection;
    }
    void setLanguage(TextLanguage language) override;

    QString filePath() const override { return m_filePath; }
    QString displayName() const override;
    EncodingInfo encoding() const override { return m_encoding; }
    QString diskEncoding() const { return m_diskEncoding; }
    bool restoreEdits(intptr_t docPointer, const EncodingInfo& encoding);
    void restoreMarks(TextMarks::Spans spans);
    bool restorePage(qint64 offset);
    bool isModified() const override;
    bool isReadOnly() const override;
    bool isPagedSaving() const override { return m_pages && m_pages->saving; }
    bool isUserReadOnly() const override { return m_pages && m_pages->saving ? m_pages->readOnly : isReadOnly(); }
    bool isApplyingReplacement() const override { return m_replacing; }
    bool isImeComposing() const override;
    bool hasSingleLinearSelection() const override;
    bool usesLongLineMode() const override { return m_longLineMode; }
    bool isPaged() const override { return bool(m_pages); }
    void lockPagedSave(bool lock) override;
    std::shared_ptr<const PagedFile> pagedSnapshot() const override;
    qint64 pageStart() const { return m_pages ? m_pages->start : 0; }
    int64_t lineOffset() const override { return m_pages ? m_pages->lineOffset : 0; }
    bool startsMidLine() const { return m_pages && m_pages->startsMidLine; }
    bool endsMidLine() const;
    bool pageMoving() const { return m_pages && m_pages->moving; }
    qint64 totalBytes() const override;
    qint64 indexedLines() const override;
    enum class PageAction { Jump, Previous, Line, Scroll, Horizontal, NextMatch, PreviousMatch };
    void navigate(PageAction action, qint64 target, const QByteArray& needle = {},
                  bool matchCase = true, qint64 lineStart = 0, PagedFile::Match knownMatch = {});
    void cancelFileSearch();
    bool saveDiff(const QString& path);
    bool loadDiff(const QString& path);
    bool applyPagedFileEdit(PagedFile next);
    void cancelPageTask();
    bool changeFormat(const EncodingInfo& encoding);
    static constexpr int64_t kLongLineThreshold = 256 * 1024;

    int64_t byteLength() const override;
    int64_t lineCount() const override;

    QByteArray readRange(int64_t startByte, int64_t lengthBytes) const override;
    QByteArray lineBytes(int64_t lineIndex) const override;
    std::optional<QByteArray> boundedLineBytes(int64_t lineIndex, int64_t maxBytes) const override;
    bool streamAllBytes(const std::function<bool(const char* data, int len)>& writeChunk) const override;
    SelectionRange selection() const override;
    SelectionRange selectionGeometry() const;

    bool replaceRange(int64_t startByte,
                      int64_t endByte,
                      const QByteArray& utf8Text,
                      uint64_t expectedVersion) override;

    void beginUndoAction() override;
    void endUndoAction() override;
    bool canUndo() const override;
    bool canRedo() const override;
    void undo() override;
    void redo() override;

    // ISearchableDocument
    FindResult countMatches(const QString& query, const SearchOptions& options) const override;
    FindResult findNext(const QString& query, bool forward, const SearchOptions& options) override;
    // 只探测给定方向的字节区间，不回绕，也不改变未激活标签的选区。
    FindResult findInRange(const QByteArray& needle, bool matchCase, int64_t from, int64_t to) const;
    ReplaceOneResult replaceCurrentSelection(const QString& query,
                                             const QString& replacement,
                                             const SearchOptions& options) override;
    bool beginReplacement(uint64_t expectedVersion) override;
    bool applyReplacementBlock(int64_t start, int64_t end, const QByteArray& text) override;
    bool rollbackReplacementSlice() override;
    void finishReplacement(bool commit, const SearchScope& scope) override;
    void finishTextChange(bool commit, const SearchScope& scope, const EncodingInfo* format);
    ReplaceAllResult replaceAll(const QString& query, const QString& replacement, const SearchOptions& options) override;

    // Document lifecycle & persistence
    void resetBackingDocument(int64_t preallocateBytes);
    void setUntitledName(const QString& name);
    void setDefaultEolStyle(EolStyle eol);
    void setReadOnlyMode(bool readOnly);

    PreflightResult loadFromFile(const QString& path, const FileLimits& limits = FileLimits{});
    PreflightResult attachLoadedFile(const QString& path, const PreflightResult& pre, intptr_t docPointer);
    SaveResult saveToFile(const QString& targetPath, bool checkExternalModification);
    bool acceptSavedSnapshot(const QString& path, const FileDiskMeta& meta, uint64_t savedVersion);
    void loadDraftContent(const QByteArray& utf8, const DraftEntry& entry);
    void setInitialContent(const QByteArray& utf8, bool markClean);

    const FileDiskMeta& diskMeta() const { return m_diskMeta; }
    void refreshDiskMeta();
    bool hasExternalModification() const;

    // Draft identity tracking
    const QString& draftId() const { return m_draftId; }
    void setDraftId(const QString& id) {
        if (m_draftId != id) {
            m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
            if (!m_marks.spans().isEmpty()) m_markDirty = true;
            m_lastSavedDraftVersion = 0;
        }
        m_draftId = id;
    }
    uint64_t lastSavedDraftVersion() const { return m_lastSavedDraftVersion; }
    void markDraftPersisted(uint64_t version);
    void flushDraftMarks(std::function<void(bool)> done);
    bool isDraftSynced() const {
        return isUntitled() && !m_draftId.isEmpty() && m_lastSavedDraftVersion == m_contentVersion;
    }
    void clearDraftIdentity() {
        m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
        m_draftId.clear();
        m_lastSavedDraftVersion = 0;
        m_draftHash.clear();
        m_draftHashVersion = 0;
    }

    // Editing helpers coordinated with view
    void setByteSelection(int64_t startByte, int64_t endByte);
    void insertUtf8AtCaret(const QByteArray& utf8Text);
    bool isBatchEditing() const { return m_batchEditing; }
    void notifyExternalTextModified(int64_t position = -1, int64_t inserted = 0);

signals:
    void pageLayoutChanged();
    void pageScrollRequested(qint64 row,qint64 x);
    void pageEndRequested(qint64 position);
    void pageLineOffsetChanged();
    void pageStatus(const QString& message);
    void pageNavigationCancelled();
    void fileMatchReady(qint64 start, qint64 end);
    void horizontalReady(qint64 position);
    void backingDocumentReset();
    void beforeContentMutated();
    void stateChanged();
    void selectionChanged();
    void languageChanged();
    void longLineModeChanged();
    void markLayoutChanged(bool prepareFonts);
    void draftMarksSettled(bool ok);

private:
    friend class ScintillaEditorView;
    bool m_processingImeEvent = false;
    bool m_imeTextChanged = false;
    struct Pages {
        PagedFile file;
        PagedFile::Index index;
        QByteArray loaded;
        qint64 start = 0;
        qint64 lineOffset = 0, loadedLines = 1;
        bool moving = false;
        bool searching = false;
        bool startsMidLine = false;
        bool dirty = false, saving = false, readOnly = false;
        struct Snapshot { PagedFile file; TextMarks::Spans marks; };
        QVector<Snapshot> undo, redo;
        TextMarks::Spans previousMarks;
        bool capturedMarks=false;
        std::shared_ptr<std::atomic<bool>> stopIndex, stopTask;
        ~Pages() {
            if (stopIndex) *stopIndex = true;
            if (stopTask) *stopTask = true;
        }
    };
    TextMarks m_marks;
    struct MarkBatch {
        TextMarks original;
        TextMarks::Spans previousMarks;
        int first;
        bool dirty, captured;
    };
    std::optional<MarkBatch> m_markBatch;
    void beginMarkBatch();
    void finishMarkBatch(bool commit);
    TextMarks::Spans m_savingMarks;
    QString m_savingEncoding;
    TextMarks::Spans m_lastFontSpans;
    uint64_t m_markVersion = 0;
    std::shared_ptr<std::atomic<uint64_t>> m_markWriteGen = std::make_shared<std::atomic<uint64_t>>(0);
    bool m_markWritePending = false;
    bool m_markDirty=false, m_markFonts=false, m_marksRendered=false;
    bool m_resettingText=false;
    QString m_draftHash;
    uint64_t m_draftHashVersion=0;
    QTimer m_markTimer;
    SerialTaskQueue m_markTasks;
    QVector<TextMarks::Range> markSelection() const;
    int undoStep() const;
    QString draftRevision();
    void loadMarks();
    void renderMarks();
    void persistMarks(bool detaching = false);
    void writeMarks(const TextMarks::Spans& spans, bool isCurrent=true);
    void marksEdited();
    void trackSplice(int type,qint64 pos,qint64 length);
    std::unique_ptr<Pages> m_pages;
    std::shared_ptr<const PagedFile> snapshotPage(bool& changed) const;
    SerialTaskQueue m_indexTasks, m_pageTasks;
    void buildIndex();
    void setPageLineOffset(qint64 offset);
    void updatePageLineOffset();
    void resetVisibleText(const QByteArray& utf8, bool markClean);
    void showPage(const PagedFile::Page& page, bool navigation = false);
    void pageUndo(bool redo);
    void recordFormat(const EncodingInfo& format);
    QVector<QPair<EncodingInfo, EncodingInfo>> m_formats;
    struct MetricsRequest {
        uint64_t version = 0;
        SelectionRange selection;
        int64_t lineStart = 0;
        QByteArray selectedBytes;
        QByteArray columnBytes;
        QByteArray columnLookahead;
    };
    void advanceMetricsSnapshot();
    bool metricsAreCurrent(const MetricsRequest& request) const;
    void applyEolModeToView(EolStyle eol);
    bool resolveSearchRange(const SearchScope& scope, int64_t& outStart, int64_t& outEnd) const;
    void detectLanguage();
    void scheduleLanguageDetection();
    void setLongLineMode(bool enabled);
    void refreshLongLineMode(int64_t position = -1, int64_t inserted = 0);

    QPointer<ScintillaEditBase> m_primaryView;
    QPointer<ScintillaEditBase> m_view;
    QTimer m_metricsTimer;
    SerialTaskQueue m_metricsTasks;
    std::shared_ptr<MetricsRequest> m_metricsWanted;
    std::shared_ptr<std::atomic<bool>> m_metricsCancel;
    bool m_metricsRunning = false;
    mutable uint64_t m_metricsCacheVersion = 0;
    mutable SelectionRange m_metricsCache;
    QTimer m_languageTimer;
    TextLanguage m_languageSelection = TextLanguage::Automatic;
    TextLanguage m_detectedLanguage = TextLanguage::PlainText;
    uint64_t m_detectionVersion = 0;
    QString m_detectionFileName;

    uint64_t m_docId = 0;
    uint64_t m_contentVersion = 1;
    uint64_t m_pageVersion = 0;
    QString m_filePath;
    QString m_untitledName;
    QString m_draftId;
    uint64_t m_lastSavedDraftVersion = 0;
    EncodingInfo m_encoding;
    QString m_diskEncoding;
    FileDiskMeta m_diskMeta;
    bool m_batchEditing = false;
    bool m_longLineMode = false;
    bool m_replacing = false;
    bool m_hasReplacement = false;
    QPointer<ScintillaEditBase> m_previousView;
    int64_t m_previousAnchor = 0;
    int64_t m_previousCaret = 0;
};

} // namespace litetext
