#include "AiChatPane.h"
#include "ai/AiRequestBuilder.h"
#include "ai/client/AiRequestSession.h"
#include "ai/client/AiService.h"
#include "core/document/IDocument.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextCursor>
#include <QVBoxLayout>
#include <algorithm>

namespace litetext {

namespace {
constexpr qsizetype kMaxPreviewChars = 16 * 1024;
constexpr qsizetype kVisibleMessages = 24;
qsizetype previewEnd(const QString& s) {
    auto end = std::min(s.size(), kMaxPreviewChars);
    if (end > 0 && s.at(end - 1).isHighSurrogate()) --end;
    return end;
}

QString escapePlainToHtml(const QString& s) {
    const auto end = previewEnd(s);
    auto text = s.left(end).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>"));
    if (end < s.size()) text += QStringLiteral("<br/>…（仅显示部分正文）");
    return text;
}
} // namespace

AiChatPane::AiChatPane(AiService* service, QWidget* parent)
    : QWidget(parent), m_service(service) {
    auto* chatLayout = new QVBoxLayout(this);
    chatLayout->setContentsMargins(4, 6, 4, 4);
    chatLayout->setSpacing(6);

    auto* chatTopRow = new QHBoxLayout();
    m_newChatBtn = new QPushButton(AppIcons::get(IconId::NewFile), QStringLiteral("新建"), this);
    m_copyReplyBtn = new QPushButton(AppIcons::get(IconId::Copy), QStringLiteral("复制"), this);
    m_insertReplyBtn = new QPushButton(AppIcons::get(IconId::InsertCaret), QStringLiteral("插入"), this);
    m_insertReplyBtn->setObjectName("chatInsertReply");
    m_newTabReplyBtn = new QPushButton(AppIcons::get(IconId::NewTab), QStringLiteral("新标签"), this);
    chatTopRow->addWidget(m_newChatBtn);
    auto* history=new QPushButton(tr("会话"),this);
    history->setToolTip(tr("切换、检索、清理、导入导出与模型参数"));
    history->setObjectName("manageChats");
    connect(history,&QPushButton::clicked,this,&AiChatPane::manageChats);
    chatTopRow->addWidget(history);
    chatTopRow->addStretch();
    chatTopRow->addWidget(m_copyReplyBtn);
    chatTopRow->addWidget(m_insertReplyBtn);
    chatTopRow->addWidget(m_newTabReplyBtn);
    chatLayout->addLayout(chatTopRow);

    m_chatView = new QTextBrowser(this);
    chatLayout->addWidget(m_chatView, 1);

    m_attachSelectionCheck = new QCheckBox(QStringLiteral("附带当前编辑器选区"), this);
    chatLayout->addWidget(m_attachSelectionCheck);

    m_chatInput = new QPlainTextEdit(this);
    m_chatInput->setMaximumHeight(90);
    m_chatInput->setPlaceholderText(QStringLiteral("输入问题（仅保存在内存中，随时可清空）..."));
    chatLayout->addWidget(m_chatInput);

    auto* chatSendRow = new QHBoxLayout();
    m_previewBtn = new QPushButton(AppIcons::get(IconId::PreviewEye), QStringLiteral("预览发送内容"), this);
    m_retryBtn = new QPushButton(AppIcons::get(IconId::Retry), QStringLiteral("重试"), this);
    m_retryBtn->setEnabled(false);
    m_sendBtn = new QPushButton(AppIcons::get(IconId::AiSparkle), QStringLiteral("发送"), this);
    m_sendBtn->setToolTip(tr("直接发送问题、对话历史和勾选的选区。如需核对，请先点“预览发送内容”。"));
    chatSendRow->addWidget(m_previewBtn);
    chatSendRow->addWidget(m_retryBtn);
    chatSendRow->addStretch();
    chatSendRow->addWidget(m_sendBtn);
    chatLayout->addLayout(chatSendRow);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        applyTheme();
        renderChatHistory();
    });

    connect(m_sendBtn, &QPushButton::clicked, this, &AiChatPane::onSendClicked);
    connect(m_previewBtn, &QPushButton::clicked, this, &AiChatPane::onPreviewClicked);
    connect(m_newChatBtn, &QPushButton::clicked, this, &AiChatPane::onNewChatClicked);
    connect(m_retryBtn, &QPushButton::clicked, this, &AiChatPane::onRetryClicked);
    connect(m_attachSelectionCheck, &QCheckBox::toggled, this, &AiChatPane::updateActionButtons);

    connect(m_copyReplyBtn, &QPushButton::clicked, this, [this]() {
        const QString s = latestAssistantReply();
        if (!s.isEmpty()) QApplication::clipboard()->setText(s);
    });
    connect(m_insertReplyBtn, &QPushButton::clicked, this, [this]() {
        if (!m_activeDoc || m_activeDoc->isReadOnly() || m_activeDoc->isApplyingReplacement()) return;
        const QString s = latestAssistantReply();
        if (!s.isEmpty()) emit insertAtCaretRequested(s);
    });
    connect(m_newTabReplyBtn, &QPushButton::clicked, this, [this]() {
        const QString s = latestAssistantReply();
        if (!s.isEmpty()) emit openInNewTabRequested(QStringLiteral("AI 对话结果"), s);
    });

    m_streamRenderTimer.setSingleShot(true);
    m_streamRenderTimer.setInterval(60);
    connect(&m_streamRenderTimer, &QTimer::timeout, this, [this]() {
        if (m_dirty) {
            m_dirty = false;
            appendStreamText();
        }
    });

    updateActionButtons();
}

AiChatPane::~AiChatPane() {
    stopRequest();
}

void AiChatPane::applyTheme() {
    const auto& tm = ThemeManager::instance();
    m_chatView->setStyleSheet(tm.textPaneStyle());
    m_sendBtn->setStyleSheet(tm.primaryAccentButtonStyle());
}

void AiChatPane::setSettings(const AiSettings& settings) {
    const QString newEp = AiSettings::normalizeEndpointKey(settings.endpointUrl);
    const bool endpointChanged = newEp != m_activeEndpointKey;
    if (endpointChanged) {
        // Isolate chat history & cancel any in-flight old-service request when switching endpoints
        stopRequest();
        m_attachSelectionCheck->setChecked(false);
        if (!m_activeEndpointKey.isEmpty()) m_historyByEndpoint.insert(m_activeEndpointKey, conversation());
        restoreConversation(m_historyByEndpoint.take(newEp));
        m_streamingReply.clear();
        m_lastError.clear();
        m_lastSnapshot.reset();
        m_lastSnapshotPreview.clear();
        renderChatHistory();
    } else if (!settings.enabled) {
        stopRequest();
    }
    if (newEp != m_activeEndpointKey) ++m_endpointRevision;
    m_activeEndpointKey = newEp;
    m_settings = settings;
    updateActionButtons();
}

void AiChatPane::setActiveDocument(const IDocument* doc) {
    m_activeDoc = doc;
    updateActionButtons();
}

void AiChatPane::focusInput(bool attachSelection) {
    m_attachSelectionCheck->setChecked(attachSelection);
    m_chatInput->setFocus();
}

void AiChatPane::sendChatMessage(const QString& question, bool attachSelection) {
    m_attachSelectionCheck->setChecked(attachSelection);
    m_chatInput->setPlainText(question);
    onSendClicked();
}

bool AiChatPane::isBusy() const {
    return m_session && m_session->isActive();
}

bool AiChatPane::isRetryEnabled() const {
    return m_retryBtn->isEnabled();
}

bool AiChatPane::canRetryLastSnapshot() const {
    if (!m_lastSnapshot || m_lastError.isEmpty() || !m_service || !m_settings.enabled || isBusy()) return false;
    if (!m_lastSnapshot->originalSelectionText.isEmpty() && !m_attachSelectionCheck->isChecked()) return false;
    return AiRequestBuilder::isSnapshotValidForSend(*m_lastSnapshot, chatSettings(), m_activeDoc);
}

void AiChatPane::stopRequest() {
    m_streamRenderTimer.stop();
    m_dirty = false;
    if (m_session && m_session->isActive()) {
        m_session->cancel();
    }
}

QString AiChatPane::latestAssistantReply() const {
    if (isBusy() || !m_lastError.isEmpty() || m_chatHistory.isEmpty() ||
        m_chatHistory.constLast().role != QStringLiteral("assistant")) return {};
    return m_chatHistory.constLast().content;
}

void AiChatPane::dispatchSnapshot(const AiRequestSnapshot& snap, const QString& statusMsg) {
    stopRequest();
    m_streamingReply.clear();
    m_lastError.clear();

    m_session = m_service->createSession(snap, chatSettings(), true, this);
    connect(m_session, &AiRequestSession::deltaReceived, this, &AiChatPane::onDeltaReceived);
    connect(m_session, &AiRequestSession::finished, this, &AiChatPane::onFinished);
    connect(m_session, &AiRequestSession::failed, this, &AiChatPane::onFailed);
    connect(m_session, &AiRequestSession::cancelled, this, &AiChatPane::onCancelled);
    connect(m_session, &AiRequestSession::completed, m_session, &QObject::deleteLater);

    if (m_session->start()) {
        emit busyChanged(true, statusMsg);
        renderChatHistory();
    }
    updateActionButtons();
}

void AiChatPane::onSendClicked() {
    if (isBusy()) return;
    if (!m_settings.enabled || !m_service) {
        QMessageBox::information(this, QStringLiteral("AI 已关闭"), QStringLiteral("请先启用并配置 AI 服务。"));
        return;
    }
    const QString question = m_chatInput->toPlainText().trimmed();
    if (question.isEmpty()) return;

    auto snap = AiRequestBuilder::buildChatSnapshot(
        chatSettings(), m_chatHistory, question, m_activeDoc, m_attachSelectionCheck->isChecked());
    if (!snap.validationError.isEmpty()) {
        QMessageBox::warning(this, tr("无法发送"), snap.validationError);
        return;
    }
    snap.temperature=m_temperature;
    m_lastSnapshot = snap;
    m_lastSnapshotPreview = snap.buildHumanPreview();
    m_sentInput = m_chatInput->toPlainText();
    dispatchSnapshot(snap, QStringLiteral("对话生成中..."));
}

void AiChatPane::onPreviewClicked() {
    const QString question = m_chatInput->toPlainText().trimmed();
    auto snap = AiRequestBuilder::buildChatSnapshot(
        chatSettings(),
        m_chatHistory,
        question.isEmpty() ? QStringLiteral("(空问题)") : question,
        m_activeDoc,
        m_attachSelectionCheck->isChecked());
    if (!snap.validationError.isEmpty()) {
        QMessageBox::warning(this, tr("无法发送"), snap.validationError);
        return;
    }
    snap.temperature=m_temperature;
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("发送内容预览（凭据已隐藏）"));
    dlg.resize(680, 480);
    QVBoxLayout layout(&dlg);
    QPlainTextEdit viewer(&dlg);
    viewer.setReadOnly(true);
    viewer.setPlainText(snap.buildHumanPreview());
    layout.addWidget(&viewer, 1);
    QDialogButtonBox buttons(QDialogButtonBox::Close, &dlg);
    buttons.button(QDialogButtonBox::Close)->setText(tr("关闭"));
    connect(&buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout.addWidget(&buttons);
    dlg.exec();
}

void AiChatPane::onNewChatClicked() {
    stopRequest();
    if (!m_chatHistory.isEmpty()) {
        auto archived = m_archive.value(m_activeEndpointKey);
        archived.prepend(conversation());
        if (!fitsArchive(archived)) {
            QMessageBox::warning(this, tr("会话空间不足"), tr("请先在会话管理中导出并清理旧会话。"));
            return;
        }
        m_archive[m_activeEndpointKey] = archived;
    }
    restoreConversation({});
    m_chatInput->clear();
    if (!m_activeEndpointKey.isEmpty()) {
        m_historyByEndpoint.remove(m_activeEndpointKey);
    }
    m_streamingReply.clear();
    m_lastError.clear();
    m_lastSnapshot.reset();
    m_sentInput.clear();
    renderChatHistory();
    updateActionButtons();
}

void AiChatPane::onRetryClicked() {
    if (!canRetryLastSnapshot()) return;
    // Retry uses EXACT original endpoint stored in snapshot and only while active settings still match it
    dispatchSnapshot(*m_lastSnapshot, QStringLiteral("正在使用原服务重试..."));
}

void AiChatPane::onDeltaReceived(uint64_t requestId, const QString& delta) {
    if (!m_session || m_session->requestId() != requestId) return;
    m_streamingReply += delta;
    m_dirty = true;
    if (!m_streamRenderTimer.isActive()) m_streamRenderTimer.start();
}

void AiChatPane::onFinished(uint64_t requestId, const QString& fullText) {
    if (!m_session || m_session->requestId() != requestId) return;
    m_streamRenderTimer.stop();
    m_dirty = false;
    m_session.clear();

    if (m_lastSnapshot && !m_lastSnapshot->messages.isEmpty()) {
        m_chatHistory.push_back(m_lastSnapshot->messages.last());
    }
    m_chatHistory.push_back({QStringLiteral("assistant"), fullText});
    m_streamingReply.clear();
    if (m_chatInput->toPlainText() == m_sentInput) m_chatInput->clear();
    m_sentInput.clear();
    emit busyChanged(false, QStringLiteral("回复完成"));
    renderChatHistory();
    updateActionButtons();
}

void AiChatPane::onFailed(uint64_t requestId, AiErrorKind /*kind*/, const QString& message, const QString& partialText) {
    if (!m_session || m_session->requestId() != requestId) return;
    m_streamRenderTimer.stop();
    m_dirty = false;
    m_session.clear();

    m_streamingReply = partialText;
    m_lastError = message;
    emit busyChanged(false, QStringLiteral("请求失败"));
    renderChatHistory();
    updateActionButtons();
}

void AiChatPane::onCancelled(uint64_t requestId) {
    if (!m_session || m_session->requestId() != requestId) return;
    m_streamRenderTimer.stop();
    m_dirty = false;
    m_session.clear();

    m_lastError = QStringLiteral("已停止生成，可编辑输入或重试。");
    emit busyChanged(false, QStringLiteral("已停止"));
    renderChatHistory();
    updateActionButtons();
}

void AiChatPane::appendStreamText() {
    const auto end = previewEnd(m_streamingReply);
    if (m_renderedChars >= end) return;
    auto* bar = m_chatView->verticalScrollBar();
    const auto pos = bar->value();
    const bool atEnd = pos >= bar->maximum() - 1;
    QTextCursor cursor(m_chatView->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(m_streamingReply.mid(m_renderedChars, end - m_renderedChars));
    m_renderedChars = end;
    bar->setValue(atEnd ? bar->maximum() : pos);
}

void AiChatPane::renderChatHistory() {
    auto* bar = m_chatView->verticalScrollBar();
    const auto pos = bar->value();
    const bool atEnd = pos >= bar->maximum() - 1;
    const auto& p = ThemeManager::instance().palette();
    QString html;
    html += QStringLiteral(
        "<div style='font-family:\"Microsoft YaHei UI\",sans-serif;font-size:12px;line-height:1.5;color:%1;'>")
        .arg(p.textPrimary.name());

    const qsizetype start = std::max<qsizetype>(0, m_chatHistory.size() - kVisibleMessages);
    if (start) html += tr("仅显示最近 %1 条消息，完整历史仍会随请求发送。").arg(kVisibleMessages);
    for (qsizetype i = start; i < m_chatHistory.size(); ++i) {
        const auto& m = m_chatHistory.at(i);
        const bool isUser = (m.role == QStringLiteral("user"));
        const QString bg = isUser ? p.accentTint.name() : p.surfaceBg.name();
        const QString label = isUser ? QStringLiteral("用户") : QStringLiteral("AI");
        html += QStringLiteral(
            "<div style='margin-bottom:8px;padding:6px 8px;background:%1;border-radius:6px;'>"
            "<b>%2</b><br/>%3</div>")
            .arg(bg, label, escapePlainToHtml(m.content));
    }

    if (isBusy() && m_lastSnapshot && !m_lastSnapshot->messages.isEmpty()) {
        html += QStringLiteral(
            "<div style='margin-bottom:8px;padding:6px 8px;background:%1;border-radius:6px;'>"
            "<b>用户</b><br/>%2</div>")
            .arg(p.accentTint.name(), escapePlainToHtml(m_lastSnapshot->messages.last().content));
        html += QStringLiteral(
            "<div style='margin-bottom:8px;padding:6px 8px;background:%1;border-radius:6px;'>"
            "<b>AI（生成中...）</b><br/>%2</div>")
            .arg(p.surfaceBg.name(), escapePlainToHtml(m_streamingReply));
    } else if (!m_lastError.isEmpty()) {
        if (!m_streamingReply.isEmpty()) {
            html += QStringLiteral(
                "<div style='margin-bottom:8px;padding:6px 8px;background:%1;border:1px dashed %2;border-radius:6px;'>"
                "<b>未完成片段</b><br/>%3</div>")
                .arg(p.surfaceBg.name(), p.danger.name(), escapePlainToHtml(m_streamingReply));
        }
        html += QStringLiteral(
            "<div style='margin-bottom:8px;padding:6px 8px;background:%1;color:%2;border-radius:6px;'>%3</div>")
            .arg(p.dangerTint.name(), p.danger.name(), escapePlainToHtml(m_lastError));
    }

    html += QStringLiteral("</div>");
    m_chatView->setHtml(html);
    m_renderedChars = previewEnd(m_streamingReply);
    bar->setValue(atEnd ? bar->maximum() : pos);
}

void AiChatPane::updateActionButtons() {
    const bool busy = isBusy();
    const bool ready = !latestAssistantReply().isEmpty();
    m_copyReplyBtn->setEnabled(ready);
    m_newTabReplyBtn->setEnabled(ready);
    m_insertReplyBtn->setEnabled(ready && m_activeDoc && !m_activeDoc->isReadOnly() &&
                                 !m_activeDoc->isApplyingReplacement());
    m_sendBtn->setEnabled(!busy && m_settings.enabled);
    const bool endpointChanged = m_lastSnapshot.has_value() &&
                                 AiSettings::normalizeEndpointKey(m_lastSnapshot->endpointUrl) !=
                                     AiSettings::normalizeEndpointKey(m_settings.endpointUrl);
    m_retryBtn->setEnabled(canRetryLastSnapshot());
    m_retryBtn->setToolTip(endpointChanged
                               ? QStringLiteral("AI 服务地址已变更，为防止凭据错发至旧服务已禁用重试，请重新发送问题")
                               : QStringLiteral("使用原服务重试上一次对话"));
}

} // namespace litetext
