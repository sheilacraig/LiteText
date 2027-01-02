#pragma once

#include "core/text/ReplaceOrchestrator.h"

#include <QWidget>
#include "core/async/SerialTaskQueue.h"
#include <QPointer>
#include <QTimer>
#include <atomic>
#include <memory>
#include <optional>
#include <cstdint>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace litetext {

class IEditorView;
class IEditorHost;
class ScintillaDocument;

// 查找高亮、导航和手动计数相互独立；通过可取消的后台任务统计全文匹配数。
class FindReplaceBar : public QWidget {
    Q_OBJECT
public:
    explicit FindReplaceBar(QWidget* parent = nullptr, IEditorHost* host = nullptr);
    ~FindReplaceBar() override;

    void setTargetView(IEditorView* view);
    void openFind(const QString& initialQuery = {});
    void openReplace(const QString& initialQuery = {});

    void findNextAction();
    void findPreviousAction();
    void countMatchesAction();
    void replaceOneAction();
    void replaceAllAction();
    bool isReplacing() const { return replacingTabs() || m_orchestrator.isReplacing() || bool(m_stopPagedReplace); }
    bool isReplacingAllTabs() const { return replacingTabs(); }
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
    bool allTabs() const;
    void setAllTabs(bool enabled);
    void onTabsChanged();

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

signals:
    void tabReplacementInterrupted(const QString& summary);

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
    struct TabTarget {
        QPointer<ScintillaDocument> doc;
        uint64_t version;
        bool readOnly;
        bool operator==(const TabTarget&) const = default;
    };
    struct MatchCacheKey {
        uint64_t docId = 0;
        uint64_t docVersion = 0;
        QString query;
        bool matchCase = true;
        bool selectionOnly = false;
        int64_t scopeStart = -1;
        int64_t scopeEnd = -1;
        QVector<TabTarget> tabs;

        bool operator==(const MatchCacheKey& other) const = default;
    };

    struct TabBatch {
        bool replacing;
        qsizetype index = 0;
        int64_t matches = 0;
        int changed = 0;
        int skipped = 0;
        bool cancelling = false;
    };
    bool replacingTabs() const { return m_tabBatch && m_tabBatch->replacing; }
    void startTabBatch(bool replacing);
    void advanceTabBatch();
    void completeTab(int64_t count, const QString& error = {});
    void finishTabBatch(const QString& error = {});
    void replacePaged(ScintillaDocument* doc);
    void cancelTabSearch();
    void navigateTabs(bool forward, bool writableOnly, int step = 0, int64_t resume = -1);
    void showTabMatch(int index, int64_t start, int64_t end);

    void applyTheme();
    void captureSelectionScope();
    void dispatchMatchCount(bool replacing = false);
    void requestCancellation();
    void setReplacing(bool active);
    void updateMatchLabels();
    void updatePreviewLabel();
    void navigate(bool forward, bool writableOnly = false);
    void setStatusMessage(const QString& message);
    MatchCacheKey buildCacheKey() const;

    IEditorHost* m_host = nullptr;
    IEditorView* m_view = nullptr;
    std::optional<TabBatch> m_tabBatch;
    SerialTaskQueue m_tabSearchQueue;
    std::shared_ptr<std::atomic<bool>> m_stopTabSearch;
    QPointer<ScintillaDocument> m_editor;
    QMetaObject::Connection m_matchConnection;
    SerialTaskQueue m_fileCounts;
    SerialTaskQueue m_pagedReplaceQueue;
    std::shared_ptr<std::atomic<bool>> m_stopCount;
    std::shared_ptr<std::atomic<bool>> m_stopPagedReplace;
    std::shared_ptr<std::atomic<int>> m_pagedReplacePct;
    QTimer m_pagedProgressTimer;

    QLineEdit* m_findEdit = nullptr;
    QLineEdit* m_replaceEdit = nullptr;
    QWidget* m_replaceRow = nullptr;

    QCheckBox* m_caseCheck = nullptr;
    QCheckBox* m_selectionOnlyCheck = nullptr;
    QCheckBox* m_allTabsCheck = nullptr;

    QPushButton* m_prevBtn = nullptr;
    QPushButton* m_nextBtn = nullptr;
    QPushButton* m_countBtn = nullptr;
    QPushButton* m_replaceBtn = nullptr;
    QPushButton* m_replaceAllBtn = nullptr;
    QPushButton* m_closeBtn = nullptr;

    QLabel* m_matchCountLabel = nullptr;
    QLabel* m_previewLabel = nullptr;

    int64_t m_scopeStart = -1;
    int64_t m_scopeEnd = -1;
    bool m_restoreReplaceSelectionOnly = false;

    // Cached match count & background async counting
    ReplaceOrchestrator m_orchestrator;
    uint64_t m_viewVersion = 0;
    uint64_t m_contentVersion = 0;
    bool m_hasSplice = false;
    bool m_editing = false;
    int64_t m_lastReplacementCount = 0;
    MatchCacheKey m_cacheKey;
    bool m_cacheValid = false;
    bool m_countingInBackground = false;
    int64_t m_cachedTotalMatches = -1;
    uint64_t m_scanDispatchCount = 0;
};

} // namespace litetext
