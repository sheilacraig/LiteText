#pragma once

#include "ai/AiTypes.h"

#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;

namespace litetext {

class AiRequestSession;
class AiService;
class IDocument;

// Selection proposal & side-by-side diff pane inside AiSidebar.
// Depends strictly on IDocument* and AiService* (supports concurrent sessions independently of AiChatPane).
class AiProposalPane : public QWidget {
    Q_OBJECT
public:
    explicit AiProposalPane(AiService* service, QWidget* parent = nullptr);
    ~AiProposalPane() override;

    void setSettings(const AiSettings& settings);
    void setActiveDocument(const IDocument* doc);
    void refreshTargetStaleness();

    void startProposal(const AiRequestSnapshot& snapshot, const AiSettings& settings);
    void stopRequest();
    bool isBusy() const;

    bool hasProposal() const { return m_proposal.has_value(); }
    bool isReplaceSelectionEnabled() const;
    bool isInsertAtCaretEnabled() const;
    bool isRetryEnabled() const;
    const std::optional<AiDiffProposal>& currentProposal() const { return m_proposal; }
    const QString& lastSnapshotPreview() const { return m_lastSnapshotPreview; }

signals:
    void busyChanged(bool busy, const QString& statusText);
    void applyReplaceSelectionRequested(uint64_t docId, uint64_t expectedVersion,
                                        int64_t startByte, int64_t endByte, const QString& newText);
    void insertAtCaretRequested(const QString& text);
    void openInNewTabRequested(const QString& title, const QString& text);

private slots:
    void onRetryClicked();
    void onDeltaReceived(uint64_t requestId, const QString& delta);
    void onFinished(uint64_t requestId, const QString& fullText);
    void onFailed(uint64_t requestId, AiErrorKind kind, const QString& message, const QString& partialText);
    void onCancelled(uint64_t requestId);

private:
    void applyTheme();
    void renderDiff();
    void updateActionButtons();
    bool canRetryLastSnapshot() const;

    AiService* m_service = nullptr;
    const IDocument* m_activeDoc = nullptr;
    AiSettings m_settings;

    QLabel* m_titleLabel = nullptr;
    QLabel* m_stalenessBanner = nullptr;
    QTextBrowser* m_origView = nullptr;
    QTextBrowser* m_suggView = nullptr;
    QPlainTextEdit* m_snapshotPreviewBox = nullptr;
    QPushButton* m_togglePreviewBtn = nullptr;
    QPushButton* m_replaceSelBtn = nullptr;
    QPushButton* m_insertCaretBtn = nullptr;
    QPushButton* m_newTabBtn = nullptr;
    QPushButton* m_copySuggBtn = nullptr;
    QPushButton* m_retryBtn = nullptr;

    QPointer<AiRequestSession> m_session;
    std::optional<AiDiffProposal> m_proposal;
    std::optional<AiRequestSnapshot> m_lastSnapshot;
    QString m_lastSnapshotPreview;

    QTimer m_streamRenderTimer;
    bool m_dirty = false;
};

} // namespace litetext
