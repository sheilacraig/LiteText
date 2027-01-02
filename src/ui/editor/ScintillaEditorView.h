#pragma once

#include "GhostOverlayRenderer.h"
#include "ScintillaDocument.h"
#include "core/document/IEditorView.h"
#include "core/storage/AppSettings.h"
#include "ui/theme/ThemePalette.h"

#include "ScintillaEditBase.h"

#include <QStringList>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <memory>

namespace litetext {

// Scintilla-backed editor viewport implementing IEditorView.
// Delegates document model & search to std::shared_ptr<ScintillaDocument>, focusing solely on
// visual rendering, theming, margins, preferences, IME handling, and inline ghost overlay.
class ScintillaEditorView : public ScintillaEditBase, public IEditorView {
    Q_OBJECT
public:
    explicit ScintillaEditorView(QWidget* parent = nullptr);
    explicit ScintillaEditorView(std::shared_ptr<ScintillaDocument> sharedDoc, QWidget* parent = nullptr);
    ~ScintillaEditorView() override;

    std::shared_ptr<ScintillaDocument> scintillaDocument() const { return m_doc; }

    void configureMarks(ScintillaEditBase& view) const;
    void refreshMarkLayout(bool prepareFonts);

    // IEditorView
    IDocument* document() const override { return m_doc.get(); }
    ISearchableDocument* searchableDocument() const override { return m_doc.get(); }

    void setUntitledName(const QString& name) override { m_doc->setUntitledName(name); }
    PreflightResult loadFromFile(const QString& path, const FileLimits& limits = FileLimits{}) override;
    SaveResult saveToFile(const QString& targetPath, bool checkExternalModification) override;
    bool acceptSavedSnapshot(const QString& path, const FileDiskMeta& meta, uint64_t savedVersion) override {
        return m_doc->acceptSavedSnapshot(path, meta, savedVersion);
    }
    void loadDraftContent(const QByteArray& utf8, const DraftEntry& entry) override;
    void setInitialContent(const QByteArray& utf8, bool markClean) override;
    void setDefaultEolStyle(EolStyle eol) override { m_doc->setDefaultEolStyle(eol); }
    void setReadOnlyMode(bool readOnly) override { m_doc->setReadOnlyMode(readOnly); }
    const FileDiskMeta& diskMeta() const override { return m_doc->diskMeta(); }
    void refreshDiskMeta() override { m_doc->refreshDiskMeta(); }
    bool hasExternalModification() const override { return m_doc->hasExternalModification(); }

    const QString& draftId() const override { return m_doc->draftId(); }
    void setDraftId(const QString& id) override { m_doc->setDraftId(id); }
    uint64_t lastSavedDraftVersion() const override { return m_doc->lastSavedDraftVersion(); }
    void markDraftPersisted(uint64_t version) override { m_doc->markDraftPersisted(version); }
    void flushDraftMarks(std::function<void(bool)> done) override { m_doc->flushDraftMarks(std::move(done)); }
    bool isDraftSynced() const override { return m_doc->isDraftSynced(); }
    void clearDraftIdentity() override { m_doc->clearDraftIdentity(); }

    void focusEditor() override { setFocus(); }
    void cut() override;
    void copy() override;
    void paste() override;
    void selectAll() override;
    void setByteSelection(int64_t startByte, int64_t endByte) override { m_doc->setByteSelection(startByte, endByte); }
    void insertUtf8AtCaret(const QByteArray& utf8Text) override { m_doc->insertUtf8AtCaret(utf8Text); }

    bool wordWrap() const override { return m_wordWrap && !m_doc->usesLongLineMode(); }
    void setWordWrap(bool enabled) override;
    void applyEditorPreferences(const AppSettings& settings) override;
    void applyTheme(const ThemePalette& palette);
    void setSearchHighlights(const QString& query, const SearchOptions& options) override;
    void setCurrentSearchMatch(int64_t startByte, int64_t endByte) override;
    static constexpr int kSearchMatchIndicator = 20;
    static constexpr int kCurrentSearchMatchIndicator = 21;
    QVector<QPair<int64_t,int64_t>> visibleRanges(int64_t scopeStart, int64_t scopeEnd, int64_t padding, bool multiline);
    int64_t lastHighlightScanBytes() const { return m_lastHighlightScanBytes; }

    void setGhostSuggestion(const QString& text, uint64_t expectedVersion, int64_t expectedCaret) override;
    void clearGhostSuggestion() override;
    bool hasGhostSuggestion() const override { return m_ghost.isActive(); }
    QString ghostSuggestion() const override { return m_ghost.text(); }
    bool acceptGhostSuggestion() override;
    bool isImeComposing() const override { return m_doc->isImeComposing(); }
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

signals:
    void documentStateChanged();
    void languageChanged();
    void textSpliced(int64_t position, int64_t removed, int64_t inserted);
    void selectionOrCaretChanged();
    void ghostSuggestionDismissed();
    void ghostSuggestionAccepted(const QString& acceptedText);
    void contextMenuRequested(const QPoint& globalPos);
    void localFilesDropped(const QStringList& paths);

protected:
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void initializeView(bool attachNewDocument);
    void applyVisualStyling();
    void applyLanguage(bool force = false);
    void applyIndentationAndCaretPrefs();
    void updateLineNumberMargin();
    void updateFileScroll();
    void scrollFile();
    QScrollBar* m_fileScroll = nullptr;
    QTimer m_scrollDelay;
    qint64 m_scrollLimit = 0;
    bool m_scrollLines = false;
    void updateLineScroll();
    void scrollLongLine();
    void alignLongLine(qint64 position);
    void hideLineScroll(bool preserveWidth=false);
    QScrollBar* m_lineScroll = nullptr;
    qint64 m_horizontalRemainder = 0;
    QTimer m_lineDelay;
    SerialTaskQueue m_lineTasks;
    std::shared_ptr<std::atomic<bool>> m_lineStop;
    qint64 m_lineScrollSpan = 0;
    qint64 m_lineStart = -1, m_lineEnd = -1, m_lineProbe = -1;
    uint64_t m_lineVersion = 0;
    bool m_adjustingLine = false;
    void scheduleSearchHighlight();
    void refreshSearchHighlights();
    void clearSearchIndicators();
    void refreshCurrentSearchMatch();

    void onScintillaModified(Scintilla::ModificationFlags type,
                             Scintilla::Position position,
                             Scintilla::Position length,
                             Scintilla::Position linesAdded,
                             const QByteArray& text,
                             Scintilla::Position line,
                             Scintilla::FoldLevel foldNow,
                             Scintilla::FoldLevel foldPrev);
    void onScintillaUpdateUi(Scintilla::Update updated);

    std::shared_ptr<ScintillaDocument> m_doc;
    AppSettings m_prefs;
    ThemePalette m_palette;

    bool m_wordWrap = false;
    int64_t m_lastMarginLineDigits = 0;
    int m_lastMarginZoom = 0;
    TextLanguage m_appliedLanguage = TextLanguage::Automatic;

    QByteArray m_searchQuery;
    SearchOptions m_searchOptions;
    QTimer m_highlightTimer;
    SerialTaskQueue m_highlightTasks;
    std::shared_ptr<std::atomic<bool>> m_highlightCancel;
    uint64_t m_highlightGeneration = 0;
    uint64_t m_highlightVersion = 0;
    QVector<QPair<int64_t, int64_t>> m_highlightWindows;
    QPair<int64_t, int64_t> m_currentSearchMatch{-1, -1};
    int64_t m_lastHighlightScanBytes = 0;

    GhostOverlayRenderer m_ghost;
    bool m_primary = false;
};

} // namespace litetext
