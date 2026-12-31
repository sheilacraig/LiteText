#include "AiSidebar.h"
#include "AiChatPane.h"
#include "AiProposalPane.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>

namespace litetext {

AiSidebar::AiSidebar(AiService* service, QWidget* parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("AiSidebar"));
    setMinimumWidth(340);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    auto* headerRow = new QHBoxLayout();
    m_serviceLabel = new QLabel(QStringLiteral("AI 已关闭"), this);
    m_serviceLabel->setTextFormat(Qt::PlainText);
    m_serviceLabel->setWordWrap(true);

    m_settingsBtn = new QPushButton(AppIcons::get(IconId::AiSettings), QStringLiteral("设置"), this);
    m_stopBtn = new QPushButton(AppIcons::get(IconId::Stop), QStringLiteral("停止"), this);
    m_stopBtn->setEnabled(false);

    headerRow->addWidget(m_serviceLabel, 1);
    headerRow->addWidget(m_stopBtn);
    headerRow->addWidget(m_settingsBtn);
    root->addLayout(headerRow);

    m_statusLabel = new QLabel(QStringLiteral("状态：空闲"), this);
    m_statusLabel->setTextFormat(Qt::PlainText);
    root->addWidget(m_statusLabel);

    m_tabs = new QTabWidget(this);
    m_proposalPane = new AiProposalPane(service, m_tabs);
    m_chatPane = new AiChatPane(service, m_tabs);

    m_tabs->addTab(m_proposalPane, AppIcons::get(IconId::AiProofread), QStringLiteral("选区建议"));
    m_tabs->addTab(m_chatPane, AppIcons::get(IconId::AiChat), QStringLiteral("AI 对话"));
    connect(m_tabs, &QTabWidget::currentChanged, this, &AiSidebar::updateServiceLabel);
    connect(m_chatPane, &AiChatPane::chatModelChanged, this, &AiSidebar::updateServiceLabel);
    root->addWidget(m_tabs, 1);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &AiSidebar::applyTheme);

    connect(m_settingsBtn, &QPushButton::clicked, this, &AiSidebar::openSettingsRequested);
    connect(m_stopBtn, &QPushButton::clicked, this, &AiSidebar::stopCurrentRequest);

    connect(m_proposalPane, &AiProposalPane::busyChanged, this, &AiSidebar::onPaneBusyChanged);
    connect(m_chatPane, &AiChatPane::busyChanged, this, &AiSidebar::onPaneBusyChanged);

    connect(m_proposalPane, &AiProposalPane::applyReplaceSelectionRequested,
            this, &AiSidebar::applyReplaceSelectionRequested);
    connect(m_proposalPane, &AiProposalPane::insertAtCaretRequested,
            this, &AiSidebar::insertAtCaretRequested);
    connect(m_proposalPane, &AiProposalPane::openInNewTabRequested,
            this, &AiSidebar::openInNewTabRequested);

    connect(m_chatPane, &AiChatPane::insertAtCaretRequested,
            this, &AiSidebar::insertAtCaretRequested);
    connect(m_chatPane, &AiChatPane::openInNewTabRequested,
            this, &AiSidebar::openInNewTabRequested);
}

void AiSidebar::applyTheme() {
    const auto& tm = ThemeManager::instance();
    setStyleSheet(tm.sidebarStyle());
    m_serviceLabel->setStyleSheet(
        QStringLiteral("font-weight: 600; color: %1;").arg(tm.palette().textPrimary.name()));
    m_statusLabel->setStyleSheet(tm.mutedHintStyle());
    m_stopBtn->setStyleSheet(tm.stopButtonStyle());
}

void AiSidebar::updateSettingsSummary(const AiSettings& settings) {
    m_settings = settings;
    m_proposalPane->setSettings(settings);
    m_chatPane->setSettings(settings);
    updateServiceLabel();
    m_stopBtn->setEnabled(isBusy());
}

void AiSidebar::updateServiceLabel() {
    const auto model = m_tabs->currentWidget() == m_chatPane ? m_chatPane->activeModel() : m_settings.model;
    m_serviceLabel->setText(m_settings.enabled ? QStringLiteral("模型：%1\n服务：%2").arg(model, m_settings.endpointUrl)
                                               : QStringLiteral("AI 已关闭"));
}

void AiSidebar::setActiveDocument(const IDocument* doc) {
    m_proposalPane->setActiveDocument(doc);
    m_chatPane->setActiveDocument(doc);
}

void AiSidebar::refreshTargetStaleness() {
    m_proposalPane->refreshTargetStaleness();
}

void AiSidebar::startSelectionProposal(const AiRequestSnapshot& snapshot, const AiSettings& settings) {
    updateSettingsSummary(settings);
    m_tabs->setCurrentIndex(0);
    m_proposalPane->startProposal(snapshot, settings);
}

void AiSidebar::focusChat(bool attachSelection) {
    m_tabs->setCurrentIndex(1);
    m_chatPane->focusInput(attachSelection);
}

void AiSidebar::sendChatMessage(const QString& question, bool attachSelection) {
    m_tabs->setCurrentIndex(1);
    m_chatPane->sendChatMessage(question, attachSelection);
}

void AiSidebar::stopCurrentRequest() {
    m_proposalPane->stopRequest();
    m_chatPane->stopRequest();
    m_stopBtn->setEnabled(isBusy());
}

bool AiSidebar::isBusy() const {
    return m_proposalPane->isBusy() || m_chatPane->isBusy();
}

bool AiSidebar::hasProposal() const {
    return m_proposalPane->hasProposal();
}

bool AiSidebar::isReplaceSelectionEnabled() const {
    return m_proposalPane->isReplaceSelectionEnabled();
}

bool AiSidebar::isInsertAtCaretEnabled() const {
    return m_proposalPane->isInsertAtCaretEnabled();
}

bool AiSidebar::isProposalRetryEnabled() const {
    return m_proposalPane->isRetryEnabled();
}

bool AiSidebar::isChatRetryEnabled() const {
    return m_chatPane->isRetryEnabled();
}

const std::optional<AiDiffProposal>& AiSidebar::currentProposal() const {
    return m_proposalPane->currentProposal();
}

const QVector<ChatMessage>& AiSidebar::chatHistory() const {
    return m_chatPane->chatHistory();
}

QString AiSidebar::lastRequestPreviewText() const {
    if (m_tabs->currentIndex() == 1 && !m_chatPane->lastSnapshotPreview().isEmpty()) {
        return m_chatPane->lastSnapshotPreview();
    }
    return m_proposalPane->lastSnapshotPreview();
}

void AiSidebar::onPaneBusyChanged(bool busy, const QString& message) {
    const bool anyBusy = isBusy();
    auto status = message;
    if (m_chatPane->isBusy() && m_proposalPane->isBusy())
        status = tr("正在生成选区建议和对话回复…");
    else if (anyBusy && !busy)
        status = m_chatPane->isBusy() ? tr("正在生成对话回复…") : tr("正在生成选区建议…");
    m_stopBtn->setEnabled(anyBusy);
    m_statusLabel->setText(QStringLiteral("状态：%1").arg(status));
    emit statusTextChanged(
        anyBusy ? status : (m_settings.enabled ? QStringLiteral("AI 就绪") : QStringLiteral("AI 已关闭")));
}

} // namespace litetext
