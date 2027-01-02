#pragma once

#include <QObject>
#include <QFile>

namespace litetext {

class PhaseFourTests : public QObject {
    Q_OBJECT

private:
    static bool writeBytes(const QString& path, const QByteArray& bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }

    static QByteArray readAll(const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
    }

private slots:
    void validateIdleAndLiteralFilenames();
    void readPortablePathsConcurrently();
    void dropRegularFilesAndRenderScaledIcons();
    void insertEmbeddedNullAndUndo();
    void invertBookmarksInBatches();
    void boundStyleHistoryAndDiscardInvalidRanges();
    void rejectInvalidCells();
    void countLocalTcpListener();
    void tolerateBusyFrequencyRun();
    void verifyEncodedInputAndBom();
    void retryDraftFlushAndClearStaleMarks();
    void guardPagedDataAndDraftPaths();
    void preserveGraphemesAndCompareLongText();
    void boundTableOperationsAndProtectCsv();
    void validateAiEndpointAndCredentials();
    void validateAiPayloadAndSelection();
    void preservePagedUndoAndSharedNotifications();
    void verifyPreparedReplacementAndOffsets();
    void rejectPartialSavesAndInvalidMergeInputs();
    void migrateAvailableDraftsAndRetryRelease();
    void migrateLongDraftPathsAndRemoveEmptyManifests();
    void restoreGroupedDeletionsInOrder();
    void pagedEndAndCancelledCount();
    void cancelWaitsForWorker();
    void replacementCompletionIsNotReentrant();
    void structuredOutputAndMixedContent();
    void windowsTargetAndReadOnlySave();
    void windowsSymbolicLinkSave();
    void pagedPreviewAcrossPages();
    void splitNeverOverwritesAndValidatesBoundaries();
    void splitLongLineWithoutBufferingIt();
    void pagedRegexPreservesEmbeddedBomAndRejectsErrors();
    void foldedKeysPreserveLeadingFeff();
    void exportConflictsAndLateCancellation();
    void frequencySpillCombinesCountsBeforeRanking();
    void firstPageMatchesPagedNavigation();
    void parallelIndexAndCache();
    void parallelSearchAndCancel();
    void sliceAndForcePagedOpen();
    void streamingQueryAndFilterToFile();
    void fullFileReplaceAllAndDiffRoundTrip();
    void sortMixedEndingsAndSplitEmptyInput();
    void externalSortAndDiskCheck();
    void externalSortRejectsTruncatedChunk();
    void externalDedupeRejectsFlushFailure();
    void externalOrderPreservingDedupe();
    void splitAndMergeLossless();
    void uiPagedReplaceUndoModeToggleAndSearchPanel();
    void reviewRegressionFixes();
    void auditUntitledCloseAndImeSaveGuard();
    void auditLargeFileCrLfAndPagedSafety();
    void auditAiSelectionEolAndEndpointBinding();
    void auditFindBarAndTableGridGuards();
    void issueExternalNumericSortPrecision();
    void issueUtf16NoBomDetection();
    void issueCliAndPortableDirFeedback();
    void issueTableApplyPreservesBytes();
    void issueSplitBomCountsTowardLimit();
    void issueCorruptSettingsBackup();
    void issueAiInsertEolAndSliceLimit();
    void issueHardLinkSaveProtection();
};

} // namespace litetext
