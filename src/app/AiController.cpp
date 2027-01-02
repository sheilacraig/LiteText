#include "AiController.h"
#include "ai/AiRequestBuilder.h"
#include "ai/AiSettings.h"
#include "ai/AiTemplates.h"

namespace litetext {

AiController::AiController(IEditorHost* host,
                           IAiUserInteraction* ui,
                           bool loadPersisted,
                           QObject* parent)
    : QObject(parent), m_host(host), m_ui(ui) {
    if (loadPersisted) {
        m_settings = AiSettingsStore::load();
        m_templates = AiTemplateStore::load();
    } else {
        m_settings = AiSettings{};
        m_templates = AiTemplateStore::defaultTemplates();
    }
}

AiController::~AiController() {
    cancelAllRequests();
}

IAiUserInteraction* AiController::interaction(bool interactive) const {
    return (interactive && m_ui) ? m_ui : &m_nullUi;
}

AiService* AiController::ensureAiService() {
    if (!m_aiService) {
        m_aiService = std::make_unique<AiService>(this);
        connect(m_aiService.get(), &AiService::busyStateChanged, this, [this](bool) {
            emit statusTextChanged(formattedStatusText());
        });
    }
    return m_aiService.get();
}

QString AiController::formattedStatusText() const {
    if (!m_settings.enabled) {
        return QStringLiteral("AI 已关闭");
    }
    if (m_inlineSession && m_inlineSession->isActive()) {
        return QStringLiteral("行内补全请求中...");
    }
    if (m_aiService && m_aiService->hasActiveRequests()) {
        return QStringLiteral("AI 生成中...");
    }
    return QStringLiteral("AI 就绪 (%1)").arg(m_settings.model);
}

void AiController::setSettings(const AiSettings& settings, bool persist) {
    const QString oldEp = AiSettings::normalizeEndpointKey(m_settings.endpointUrl);
    const QString newEp = AiSettings::normalizeEndpointKey(settings.endpointUrl);
    const bool endpointChanged = newEp != oldEp;
    const bool modelChanged = settings.model.trimmed() != m_settings.model.trimmed();
    if (settings.enabled && (newEp.isEmpty() || settings.model.trimmed().isEmpty())) {
        emit settingsChanged(m_settings);
        interaction(true)->showWarning(tr("无法启用 AI"), tr("请先在 AI 设置中填写有效的服务地址和模型名称。"));
        return;
    }

    AiSettings next = settings;
    // 清空服务地址时保留对话框提交的完整密钥表，不能把用户删除的条目合并回来。
    if (newEp.isEmpty()) {
        next.apiKey.clear();
        next.apiKeyBoundEndpoint.clear();
    } else if (next.apiKeyBoundEndpoint.isEmpty()) {
        for (auto it = m_settings.endpointApiKeys.cbegin(); it != m_settings.endpointApiKeys.cend(); ++it) {
            if (!next.endpointApiKeys.contains(it.key())) next.endpointApiKeys.insert(it.key(), it.value());
        }
    }

    if (endpointChanged) {
        const QString incomingBound = AiSettings::normalizeEndpointKey(next.apiKeyBoundEndpoint);
        const bool callerProvidedKeyForNewEndpoint = !next.apiKey.trimmed().isEmpty() &&
            (incomingBound == newEp || (incomingBound.isEmpty() && next.apiKey.trimmed() != m_settings.apiKey.trimmed()));
        if (callerProvidedKeyForNewEndpoint) {
            next.setApiKeyForEndpoint(next.endpointUrl, next.apiKey);
        } else {
            // Caller only changed endpointUrl while leaving old service's key -> strip old key to prevent leakage!
            next.apiKey = next.endpointApiKeys.value(newEp);
            next.apiKeyBoundEndpoint = newEp;
        }
    } else {
        next.setApiKeyForEndpoint(next.endpointUrl, next.apiKey);
    }

    if (!next.isInlineContextAuthorizationValid()) next.revokeInlineContextAuthorization();
    if (endpointChanged || modelChanged || next.automaticModel != next.model.trimmed() ||
        next.inlineContextBeforeChars>next.automaticBefore || next.inlineContextAfterChars>next.automaticAfter)
        next.autoInline=false;
    cancelInlineCompletion();
    m_settings = std::move(next);
    ++m_settingsRevision;
    if (!m_settings.enabled || endpointChanged) {
        cancelAllRequests();
    }
    const bool saved = !persist || AiSettingsStore::save(m_settings);
    emit settingsChanged(m_settings);
    emit statusTextChanged(formattedStatusText());
    if (!saved) interaction(true)->showWarning(tr("AI 设置未保存"),
        tr("更改仅在本次运行中生效。请检查配置目录写入权限和密钥加密设置后重试。"));
}

void AiController::setEnabled(bool enabled, bool persist) {
    if (m_settings.enabled == enabled) return;
    AiSettings updated = m_settings;
    updated.enabled = enabled;
    setSettings(updated, persist);
}

void AiController::setTemplates(const QVector<AiTemplate>& templates, bool persist) {
    m_templates = templates;
    ++m_templatesRevision;
    const bool saved = !persist || AiTemplateStore::save(m_templates);
    emit templatesChanged(m_templates);
    if (!saved) interaction(true)->showWarning(tr("AI 模板未保存"),
        tr("更改仅在本次运行中生效。请检查配置目录写入权限后重试。"));
}

const AiTemplate* AiController::findTemplateById(const QString& tplId) const {
    for (const auto& t : m_templates) {
        if (t.id == tplId) return &t;
    }
    return nullptr;
}

bool AiController::invokeTemplateById(const QString& tplId, bool interactive) {
    if (const auto* tpl = findTemplateById(tplId)) {
        return invokeSelectionTemplate(*tpl, interactive);
    }
    if (interactive) interaction(true)->showWarning(tr("模板不存在"), tr("请在模板管理中恢复预置模板。"));
    return false;
}

bool AiController::invokeSelectionTemplate(const AiTemplate& tpl,
                                           bool interactive,
                                           ExtraFieldFlags preAuthorizedExtras,
                                           const AiRequestSnapshot* prebuiltSnapshot) {
    if (!m_settings.enabled) {
        QPointer<AiController> self(this);
        if (interactive && interaction(true)->askEnableAiSettings(
                QStringLiteral("AI 功能已关闭"),
                QStringLiteral("当前 AI 功能处于关闭状态。是否打开 AI 设置以启用并配置模型？"))) {
            if (self) interaction(true)->openAiSettings();
        }
        return false;
    }

    auto* view = m_host ? m_host->currentView() : nullptr;
    auto* doc = view ? view->document() : nullptr;
    if (!doc) return false;

    if (!doc->hasSingleLinearSelection()) {
        interaction(interactive)->showInfo(
            tr("不支持矩形或多光标选区"),
            tr("AI 选区命令仅支持单个连续选区，请改用普通连续选区后再试。"));
        return false;
    }
    const SelectionRange sel = doc->selection();
    if (sel.isEmpty()) {
        interaction(interactive)->showInfo(
            QStringLiteral("请先选择文本"),
            QStringLiteral("选区命令「%1」需要先选中一段文字，不会自动发送整篇文档。").arg(tpl.name));
        return false;
    }

    AiRequestSnapshot snap;
    if (sel.selectedBytes() > AiRequestSnapshot::maxSelectionBytes) {
        interaction(interactive)->showInfo(tr("选区过大"), tr("请将选区缩小到 4 MiB 以内。"));
        return false;
    }
    if (prebuiltSnapshot != nullptr) {
        if (prebuiltSnapshot->kind != AiRequestKind::SelectionTemplate ||
            prebuiltSnapshot->templateId != tpl.id ||
            !AiRequestBuilder::isSnapshotValidForSend(*prebuiltSnapshot, m_settings, doc)) {
            interaction(interactive)->showWarning(
                QStringLiteral("请求快照已过期"),
                QStringLiteral("选区、文档内容或服务地址已发生变化，原授权已失效，请重新预览并确认。"));
            return false;
        }
        snap = *prebuiltSnapshot;
    } else {
        const ExtraFieldFlags requestedExtras = AiTemplateStore::detectExtraFields(tpl);
        if (interactive && (requestedExtras != ExtraField::None || m_settings.alwaysPreviewBeforeSend)) {
            const auto settings = m_settings;
            const auto selectedTemplate = tpl;
            const auto settingsRevision = m_settingsRevision;
            const auto templatesRevision = m_templatesRevision;
            const auto id = doc->docId();
            const auto version = doc->viewVersion();
            QPointer<AiController> self(this);
            const auto confirmed = interaction(true)->askSelectionRequestPreview(settings, selectedTemplate, *doc);
            if (!self || !confirmed) return false;
            snap = *confirmed;
            view = m_host ? m_host->currentView() : nullptr;
            doc = view ? view->document() : nullptr;
            if (!doc || doc->docId() != id || doc->viewVersion() != version ||
                settingsRevision != m_settingsRevision || templatesRevision != m_templatesRevision ||
                snap.kind != AiRequestKind::SelectionTemplate || snap.templateId != selectedTemplate.id ||
                !AiRequestBuilder::isSnapshotValidForSend(snap, m_settings, doc)) {
                interaction(true)->showWarning(
                    QStringLiteral("请求快照已过期"),
                    QStringLiteral("确认期间文档、选区或服务配置发生变化，请重新发起请求。"));
                return false;
            }
        } else {
            snap = AiRequestBuilder::buildSelectionSnapshot(m_settings, tpl, *doc, preAuthorizedExtras);
        }
    }

    if (!snap.validationError.isEmpty()) {
        interaction(interactive)->showWarning(tr("无法发送"), snap.validationError);
        return false;
    }
    emit selectionProposalReady(snap, m_settings);
    return true;
}

bool AiController::triggerManualInlineCompletion(bool interactive, bool retry) {
    if (!m_settings.enabled) {
        if (interactive) {
            emit transientMessage(QStringLiteral("AI 功能已关闭，请先在 AI 设置中启用。"), 3000);
        }
        return false;
    }

    auto* view = m_host ? m_host->currentView() : nullptr;
    auto* doc = view ? view->document() : nullptr;
    if (!view || !doc || doc->isReadOnly() || view->isImeComposing() || !doc->hasSingleLinearSelection()) {
        return false;
    }

    const auto id = doc->docId();
    const auto version = doc->viewVersion();
    const auto originalSelection = doc->selection();
    if (!originalSelection.isEmpty() || doc->isApplyingReplacement()) return false;
    auto revision = m_settingsRevision;
    QPointer<AiController> self(this);
    auto refreshTarget = [&]() {
        if (!self || revision != m_settingsRevision || !m_settings.enabled) return false;
        view = m_host ? m_host->currentView() : nullptr;
        doc = view ? view->document() : nullptr;
        if (!doc || doc->docId() != id || doc->viewVersion() != version || doc->isReadOnly() ||
            doc->isApplyingReplacement() || view->isImeComposing() || !doc->hasSingleLinearSelection()) return false;
        const auto sel = doc->selection();
        return sel.caretByte == originalSelection.caretByte && sel.startByte == originalSelection.startByte &&
               sel.endByte == originalSelection.endByte;
    };
    if (!m_settings.isInlineContextAuthorizationValid()) {
        if (!interactive) return false;
        const bool approved = interaction(true)->askConfirm(
            QStringLiteral("授权行内补全发送光标上下文"),
            QStringLiteral(
                "手动行内补全将向以下服务发送光标附近的有限文本：\n\n"
                "• 目标服务：%1\n"
                "• 模型名称：%2\n"
                "• 截取范围：光标前 %3 字 / 光标后 %4 字\n\n"
                "该权限独立于选区命令。变更服务、模型或扩大范围时需重新确认。是否授权？")
                .arg(m_settings.endpointUrl, m_settings.model, QString::number(m_settings.inlineContextBeforeChars),
                     QString::number(m_settings.inlineContextAfterChars)),
            false);
        if (!approved || !refreshTarget()) return false;

        m_settings.grantInlineContextAuthorization();
        revision = ++m_settingsRevision;
        emit settingsChanged(m_settings);
        if (!AiSettingsStore::save(m_settings))
            interaction(true)->showWarning(tr("行内补全授权未保存"),
                tr("授权仅在本次运行中生效。下次启动时需要重新确认。"));
    }

    if (!refreshTarget()) return false;
    cancelInlineCompletion();
    if (!refreshTarget()) return false;
    const SelectionRange sel = doc->selection();
    auto snap = AiRequestBuilder::buildInlineCompletionSnapshot(m_settings, *doc);
    snap.confidenceThreshold=m_settings.inlineConfidence;
    if (retry) snap.temperature=1.1;

    m_inlineDocId = doc->docId();
    m_inlineDocVersion = doc->viewVersion();
    m_inlineCaretByte = sel.caretByte;

    m_inlineSession = ensureAiService()->createSession(snap, m_settings, true, this);
    connect(m_inlineSession, &AiRequestSession::finished, this, &AiController::onInlineFinished);
    connect(m_inlineSession, &AiRequestSession::failed, this, &AiController::onInlineFailed);
    connect(m_inlineSession, &AiRequestSession::cancelled, this, &AiController::onInlineCancelled);
    connect(m_inlineSession, &AiRequestSession::completed, m_inlineSession, &QObject::deleteLater);

    if (m_inlineSession->start()) {
        emit statusTextChanged(formattedStatusText());
        return true;
    }
    return false;
}

void AiController::cancelInlineCompletion() {
    m_inlineDocId = 0;
    m_inlineDocVersion = 0;
    m_inlineCaretByte = -1;
    if (m_inlineSession) {
        QPointer<AiRequestSession> sess = m_inlineSession;
        m_inlineSession.clear();
        if (sess->isActive()) {
            sess->cancel();
        }
    }
    emit statusTextChanged(formattedStatusText());
}

void AiController::cancelAllRequests() {
    cancelInlineCompletion();
    if (m_aiService) {
        m_aiService->cancelAll();
    }
}

void AiController::onDocumentVersionChanged(uint64_t docId, uint64_t newVersion) {
    if (docId == m_inlineDocId && newVersion != m_inlineDocVersion) {
        cancelInlineCompletion();
    }
}

void AiController::onCaretPositionChanged(uint64_t docId, int64_t caretByte) {
    if (docId == m_inlineDocId && caretByte != m_inlineCaretByte) {
        cancelInlineCompletion();
    }
}

void AiController::onGhostDismissed(uint64_t docId) {
    if (docId == m_inlineDocId) {
        cancelInlineCompletion();
    }
}

void AiController::onDocumentClosed(uint64_t docId) {
    if (docId == m_inlineDocId) {
        cancelInlineCompletion();
    }
}

void AiController::onActiveTabChanged() {
    cancelInlineCompletion();
}

void AiController::onInlineFinished(uint64_t reqId, const QString& fullText) {
    if (!m_inlineSession || m_inlineSession->requestId() != reqId) return;
    const bool accepted=m_inlineSession->confidenceAccepted();
    m_inlineSession.clear();
    emit statusTextChanged(formattedStatusText());

    auto* active = m_host ? m_host->currentView() : nullptr;
    auto* doc = active ? active->document() : nullptr;
    if (!active || !doc || doc->docId() != m_inlineDocId || doc->viewVersion() != m_inlineDocVersion) {
        return;
    }
    const auto selection = doc->selection();
    if (doc->isReadOnly() || !doc->hasSingleLinearSelection() || !selection.isEmpty() ||
        selection.caretByte != m_inlineCaretByte || active->isImeComposing()) {
        return;
    }

    if (!accepted) {
        emit transientMessage(QStringLiteral("候选置信度不足，或服务未返回词元概率"),3000);
        return;
    }
    if (!fullText.contains(QChar::Null) && !fullText.trimmed().isEmpty()) {
        active->setGhostSuggestion(fullText, m_inlineDocVersion, m_inlineCaretByte);
    }
}

void AiController::onInlineFailed(uint64_t reqId, AiErrorKind /*kind*/, const QString& msg, const QString& /*partial*/) {
    if (!m_inlineSession || m_inlineSession->requestId() != reqId) return;
    m_inlineSession.clear();
    emit statusTextChanged(formattedStatusText());
    emit transientMessage(QStringLiteral("行内补全失败：%1").arg(msg), 4000);
}

void AiController::onInlineCancelled(uint64_t reqId) {
    if (m_inlineSession && m_inlineSession->requestId() == reqId) {
        m_inlineSession.clear();
    }
    emit statusTextChanged(formattedStatusText());
}

bool AiController::applyReplaceSelection(uint64_t docId, uint64_t expectedVersion,
                                         int64_t startByte, int64_t endByte, const QString& newText) {
    auto* active = m_host ? m_host->currentView() : nullptr;
    auto* doc = active ? active->document() : nullptr;
    if (!doc || doc->docId() != docId || doc->viewVersion() != expectedVersion || doc->isApplyingReplacement() ||
        doc->isReadOnly() || !doc->hasSingleLinearSelection() || newText.contains(QChar::Null)) {
        return false;
    }
    const QByteArray bytes = normalizeEolUtf8(newText, doc->encoding().eol);
    return doc->replaceRange(startByte, endByte, bytes, doc->contentVersion());
}

} // namespace litetext
