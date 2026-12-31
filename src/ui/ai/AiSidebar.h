#pragma once

#include "ai/AiTypes.h"

#include <QVector>
#include <QWidget>
#include <optional>

class QLabel;
class QPushButton;
class QTabWidget;

namespace litetext {

class AiChatPane;
class AiProposalPane;
class AiService;
class IDocument;

// Collapsible right-hand AI sidebar shell composing AiProposalPane & AiChatPane.
class AiSidebar : public QWidget {
    Q_OBJECT
public:
    explicit AiSidebar(AiService* service, QWidget* parent = nullptr);

    void updateSettingsSummary(const AiSettings& settings);
    void setActiveDocument(const IDocument* doc);
    void refreshTargetStaleness();

    void startSelectionProposal(const AiRequestSnapshot& snapshot, const AiSettings& settings);
    void focusChat(bool attachSelection);
    void sendChatMessage(const QString& question, bool attachSelection);
    void stopCurrentRequest();
    bool isBusy() const;

    // Inspection accessors (used by tests and status synchronization)
    bool hasProposal() const;
    bool isReplaceSelectionEnabled() const;
    bool isInsertAtCaretEnabled() const;
    bool isProposalRetryEnabled() const;
    bool isChatRetryEnabled() const;
    const std::optional<AiDiffProposal>& currentProposal() const;
    const QVector<ChatMessage>& chatHistory() const;
    QString lastRequestPreviewText() const;

signals:
    void openSettingsRequested();
    void applyReplaceSelectionRequested(uint64_t docId, uint64_t expectedVersion,
                                        int64_t startByte, int64_t endByte, const QString& newText);
    void insertAtCaretRequested(const QString& text);
    void openInNewTabRequested(const QString& title, const QString& text);
    void statusTextChanged(const QString& text);

private:
    void updateServiceLabel();
    void applyTheme();
    void onPaneBusyChanged(bool busy, const QString& status);

    AiSettings m_settings;
    QLabel* m_serviceLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QPushButton* m_stopBtn = nullptr;
    QPushButton* m_settingsBtn = nullptr;
    QTabWidget* m_tabs = nullptr;

    AiProposalPane* m_proposalPane = nullptr;
    AiChatPane* m_chatPane = nullptr;
};

} // namespace litetext
