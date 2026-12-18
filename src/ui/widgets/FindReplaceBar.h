#pragma once

#include "core/text/AsyncMatchCounter.h"

#include <QTimer>
#include <QWidget>
#include <cstdint>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace litetext {

class IEditorView;

// View-agnostic Find & Replace bar operating strictly against IEditorView + ISearchableDocument.
// Separates find criteria changes from replace-text edits, caches match counts per document version,
// and offloads large-document match counting to a cancellable background AsyncMatchCounter.
class FindReplaceBar : public QWidget {
    Q_OBJECT
public:
    explicit FindReplaceBar(QWidget* parent = nullptr);
    ~FindReplaceBar() override;

    void setTargetView(IEditorView* view);
    void openFind(const QString& initialQuery = {});
    void openReplace(const QString& initialQuery = {});

    void findNextAction();
    void findPreviousAction();
    void replaceOneAction();
    void replaceAllAction();
    bool isReplacing() const { return m_replacing; }
    void cancelReplacement();
    int64_t lastReplacementCount() const { return m_lastReplacementCount; }

    QString queryText() const;
    QString replaceText() const;
    void setQueryText(const QString& text);
    void setReplaceText(const QString& text);
    bool matchCase() const;
    void setMatchCase(bool enabled);
    bool selectionOnly() const;
    void setSelectionOnly(bool enabled);

    void onTextSpliced(IEditorView* view, int64_t pos, int64_t removed, int64_t inserted);
    void onDocumentChanged(IEditorView* view);
    void refreshMatchStatus();
    void invalidateCache();

    // Test & diagnostics accessors
    uint64_t matchScanDispatchCount() const { return m_scanDispatchCount; }
    int64_t cachedMatchCount() const { return m_cachedTotalMatches; }
    bool isCountingInBackground() const { return m_countingInBackground; }
    QString matchStatusText() const;
    QString previewStatusText() const;

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private slots:
    void onFindCriteriaChanged();
    void onReplaceTextChanged();
    void onSelectionOnlyToggled(bool checked);
    void onReplaceOneClicked();
    void onReplaceAllClicked();
    void onAsyncCountFinished(const litetext::MatchCountResult& result);

private:
    struct MatchCacheKey {
        uint64_t docId = 0;
        uint64_t docVersion = 0;
        QString query;
        bool matchCase = false;
        bool selectionOnly = false;
        int64_t scopeStart = -1;
        int64_t scopeEnd = -1;

        bool operator==(const MatchCacheKey& other) const = default;
    };

    void applyTheme();
    void captureSelectionScope();
    void dispatchMatchCount();
    void advanceTask();
    void requestCancellation();
    void setReplacing(bool active);
    void finishReplacement(bool commit, const QString& message);
    void updateMatchLabels();
    void updatePreviewLabel();
    MatchCacheKey buildCacheKey() const;

    IEditorView* m_view = nullptr;

    QLineEdit* m_findEdit = nullptr;
    QLineEdit* m_replaceEdit = nullptr;
    QWidget* m_replaceRow = nullptr;

    QCheckBox* m_caseCheck = nullptr;
    QCheckBox* m_selectionOnlyCheck = nullptr;

    QPushButton* m_prevBtn = nullptr;
    QPushButton* m_nextBtn = nullptr;
    QPushButton* m_replaceBtn = nullptr;
    QPushButton* m_replaceAllBtn = nullptr;
    QPushButton* m_closeBtn = nullptr;

    QLabel* m_matchCountLabel = nullptr;
    QLabel* m_previewLabel = nullptr;

    int64_t m_scopeStart = -1;
    int64_t m_scopeEnd = -1;

    // Cached match count & background async counting
    AsyncMatchCounter m_asyncCounter;
    QTimer m_debounceTimer;
    QTimer m_editTimer;
    uint64_t m_viewVersion = 0;
    bool m_hasSplice = false;
    bool m_applyingReplacement = false;
    bool m_rollingBack = false;
    bool m_replacing = false;
    int64_t m_lastReplacementCount = 0;
    QTimer m_sliceTimer;
    MatchCountRequest m_snapshot;
    int64_t m_snapshotEnd = 0;
    MatchCountResult m_plan;
    qsizetype m_nextBlock = 0;
    int64_t m_shift = 0;
    MatchCacheKey m_cacheKey;
    bool m_cacheValid = false;
    bool m_countingInBackground = false;
    uint64_t m_activeJobId = 0;
    int64_t m_cachedTotalMatches = 0;
    int64_t m_cachedCurrentIndex = 0;
    uint64_t m_scanDispatchCount = 0;
};

} // namespace litetext
