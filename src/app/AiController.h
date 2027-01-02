#pragma once

#include "IEditorHost.h"
#include "IAiUserInteraction.h"
#include "ai/AiTypes.h"
#include "ai/client/AiRequestSession.h"
#include "ai/client/AiService.h"

#include <QObject>
#include <QPointer>
#include <QVector>
#include <memory>

namespace litetext {

// Coordinates AI settings, templates, shared lazy AiService, selection-template authorization flow,
// and the manual inline completion state machine cleanly outside MainWindow.
class AiController : public QObject {
    Q_OBJECT
public:
    AiController(IEditorHost* host,
                 IAiUserInteraction* ui,
                 bool loadPersisted,
                 QObject* parent = nullptr);
    ~AiController() override;

    void setUserInteraction(IAiUserInteraction* ui) { m_ui = ui; }
    const AiSettings& settings() const { return m_settings; }
    uint64_t settingsRevision() const { return m_settingsRevision; }
    uint64_t templatesRevision() const { return m_templatesRevision; }
    void setSettings(const AiSettings& settings, bool persist = false);
    void setEnabled(bool enabled, bool persist = true);

    const QVector<AiTemplate>& templates() const { return m_templates; }
    void setTemplates(const QVector<AiTemplate>& templates, bool persist = false);
    const AiTemplate* findTemplateById(const QString& tplId) const;

    AiService* ensureAiService();
    QString formattedStatusText() const;

    bool invokeSelectionTemplate(const AiTemplate& tpl,
                                 bool interactive = true,
                                 ExtraFieldFlags preAuthorizedExtras = ExtraField::None,
                                 const AiRequestSnapshot* prebuiltSnapshot = nullptr);
    bool invokeTemplateById(const QString& tplId, bool interactive = true);

    bool triggerManualInlineCompletion(bool interactive = true, bool retry = false);
    bool hasActiveInlineCompletion() const { return !m_inlineSession.isNull(); }
    void cancelInlineCompletion();
    void cancelAllRequests();

    // Editor event hooks for automatic stale inline completion cancellation
    void onDocumentVersionChanged(uint64_t docId, uint64_t newVersion);
    void onCaretPositionChanged(uint64_t docId, int64_t caretByte);
    void onGhostDismissed(uint64_t docId);
    void onDocumentClosed(uint64_t docId);
    void onActiveTabChanged();

    bool applyReplaceSelection(uint64_t docId, uint64_t expectedVersion,
                               int64_t startByte, int64_t endByte, const QString& newText);

signals:
    void settingsChanged(const AiSettings& settings);
    void templatesChanged(const QVector<AiTemplate>& templates);
    void selectionProposalReady(const AiRequestSnapshot& snapshot, const AiSettings& settings);
    void statusTextChanged(const QString& statusText);
    void transientMessage(const QString& message, int timeoutMs);

private slots:
    void onInlineFinished(uint64_t reqId, const QString& fullText);
    void onInlineFailed(uint64_t reqId, AiErrorKind kind, const QString& msg, const QString& partial);
    void onInlineCancelled(uint64_t reqId);

private:
    IAiUserInteraction* interaction(bool interactive) const;

    IEditorHost* m_host = nullptr;
    IAiUserInteraction* m_ui = nullptr;
    mutable NullAiUserInteraction m_nullUi;

    AiSettings m_settings;
    uint64_t m_settingsRevision = 0;
    uint64_t m_templatesRevision = 0;
    QVector<AiTemplate> m_templates;

    // Lazily created shared AI network/provider service (zero overhead when AI is OFF)
    std::unique_ptr<AiService> m_aiService;

    // In-flight inline completion tracking
    QPointer<AiRequestSession> m_inlineSession;
    uint64_t m_inlineDocId = 0;
    uint64_t m_inlineDocVersion = 0;
    int64_t m_inlineCaretByte = -1;
};

} // namespace litetext
