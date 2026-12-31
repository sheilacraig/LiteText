#pragma once

#include "ai/AiTypes.h"

#include <QMap>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <optional>

class QCheckBox;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;

namespace litetext {

class AiRequestSession;
class AiService;
class IDocument;

// Multi-turn AI chat pane inside AiSidebar (runs on its own independent AiRequestSession).
class AiChatPane : public QWidget {
    Q_OBJECT
public:
    explicit AiChatPane(AiService* service, QWidget* parent = nullptr);
    ~AiChatPane() override;

    void setSettings(const AiSettings& settings);
    void setActiveDocument(const IDocument* doc);
    void focusInput(bool attachSelection);
    void sendChatMessage(const QString& question, bool attachSelection);

    void stopRequest();
    bool isBusy() const;
    bool isRetryEnabled() const;
    QString activeModel() const { return m_chatModel.isEmpty() ? m_settings.model : m_chatModel; }

    const QVector<ChatMessage>& chatHistory() const { return m_chatHistory; }
    const QString& lastSnapshotPreview() const { return m_lastSnapshotPreview; }

signals:
    void chatModelChanged();
    void busyChanged(bool busy, const QString& statusText);
    void insertAtCaretRequested(const QString& text);
    void openInNewTabRequested(const QString& title, const QString& text);

private slots:
    void onSendClicked();
    void onPreviewClicked();
    void onNewChatClicked();
    void onRetryClicked();

    void onDeltaReceived(uint64_t requestId, const QString& delta);
    void onFinished(uint64_t requestId, const QString& fullText);
    void onFailed(uint64_t requestId, AiErrorKind kind, const QString& message, const QString& partialText);
    void onCancelled(uint64_t requestId);

private:
    void applyTheme();
    void dispatchSnapshot(const AiRequestSnapshot& snap, const QString& statusMsg);
    void renderChatHistory();
    void appendStreamText();
    void updateActionButtons();
    bool canRetryLastSnapshot() const;
    QString latestAssistantReply() const;

    AiService* m_service = nullptr;
    const IDocument* m_activeDoc = nullptr;
    AiSettings m_settings;

    QTextBrowser* m_chatView = nullptr;
    QCheckBox* m_attachSelectionCheck = nullptr;
    QPlainTextEdit* m_chatInput = nullptr;
    QPushButton* m_sendBtn = nullptr;
    QPushButton* m_previewBtn = nullptr;
    QPushButton* m_retryBtn = nullptr;
    QPushButton* m_newChatBtn = nullptr;
    QPushButton* m_copyReplyBtn = nullptr;
    QPushButton* m_insertReplyBtn = nullptr;
    QPushButton* m_newTabReplyBtn = nullptr;

    QPointer<AiRequestSession> m_session;
    QString m_activeEndpointKey;
    quint64 m_endpointRevision = 0;
    struct Conversation {
        QVector<ChatMessage> messages;
        QString model;
        double temperature = -1;
    };
    Conversation conversation() const;
    static bool fitsArchive(const QList<Conversation>& chats);
    void restoreConversation(const Conversation& chat);
    AiSettings chatSettings() const;
    void manageChats();
    QString m_chatModel;
    double m_temperature = -1;
    QMap<QString, Conversation> m_historyByEndpoint;
    QMap<QString, QList<Conversation>> m_archive;
    QVector<ChatMessage> m_chatHistory;
    QString m_streamingReply;
    qsizetype m_renderedChars = 0;
    QString m_lastError;
    QString m_sentInput;
    std::optional<AiRequestSnapshot> m_lastSnapshot;
    QString m_lastSnapshotPreview;

    QTimer m_streamRenderTimer;
    bool m_dirty = false;
};

} // namespace litetext
