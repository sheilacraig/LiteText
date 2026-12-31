#include "AiProposalPane.h"
#include "ai/AiRequestBuilder.h"
#include "ai/client/AiRequestSession.h"
#include "ai/client/AiService.h"
#include "core/document/IDocument.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/DiffHtmlRenderer.h"
#include "ui/theme/ThemeManager.h"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace litetext {
namespace {
constexpr qsizetype kMaxPreviewChars = 64 * 1024;
constexpr qsizetype kMaxBreaks = 4096;
constexpr qsizetype kMaxHtml = 512 * 1024;

QString plainPreview(const QString& text) {
    if (text.size() <= kMaxPreviewChars) return text;
    const auto end = kMaxPreviewChars - (text.at(kMaxPreviewChars - 1).isHighSurrogate() ? 1 : 0);
    return text.left(end) + QStringLiteral("\n…（仅显示开头，应用时将使用全文）");
}
}

AiProposalPane::AiProposalPane(AiService* service, QWidget* parent)
    : QWidget(parent), m_service(service) {
    auto* diffLayout = new QVBoxLayout(this);
    diffLayout->setContentsMargins(4, 6, 4, 4);
    diffLayout->setSpacing(6);

    auto* titleRow = new QHBoxLayout();
    m_titleLabel = new QLabel(QStringLiteral("选中文字后，从右键菜单或 AI 菜单调用校对、改写等命令。"), this);
    m_titleLabel->setWordWrap(true);
    m_titleLabel->setTextFormat(Qt::PlainText);
    m_togglePreviewBtn = new QPushButton(AppIcons::get(IconId::PreviewEye), QStringLiteral("请求快照"), this);
    m_togglePreviewBtn->setCheckable(true);
    m_togglePreviewBtn->setEnabled(false);
    titleRow->addWidget(m_titleLabel, 1);
    titleRow->addWidget(m_togglePreviewBtn);
    diffLayout->addLayout(titleRow);

    m_stalenessBanner = new QLabel(this);
    m_stalenessBanner->setTextFormat(Qt::PlainText);
    m_stalenessBanner->setWordWrap(true);
    m_stalenessBanner->hide();
    diffLayout->addWidget(m_stalenessBanner);

    m_snapshotPreviewBox = new QPlainTextEdit(this);
    m_snapshotPreviewBox->setReadOnly(true);
    m_snapshotPreviewBox->setMaximumHeight(130);
    m_snapshotPreviewBox->hide();
    diffLayout->addWidget(m_snapshotPreviewBox);

    auto* splitter = new QSplitter(Qt::Horizontal, this);

    auto* leftPane = new QWidget(splitter);
    auto* leftL = new QVBoxLayout(leftPane);
    leftL->setContentsMargins(0, 0, 2, 0);
    leftL->addWidget(new QLabel(QStringLiteral("原文"), leftPane));
    m_origView = new QTextBrowser(leftPane);
    leftL->addWidget(m_origView, 1);

    auto* rightPane = new QWidget(splitter);
    auto* rightL = new QVBoxLayout(rightPane);
    rightL->setContentsMargins(2, 0, 0, 0);
    rightL->addWidget(new QLabel(QStringLiteral("AI 建议"), rightPane));
    m_suggView = new QTextBrowser(rightPane);
    rightL->addWidget(m_suggView, 1);

    diffLayout->addWidget(splitter, 1);

    auto* applyRow1 = new QHBoxLayout();
    m_replaceSelBtn = new QPushButton(AppIcons::get(IconId::ApplyCheck), QStringLiteral("替换选区"), this);
    m_insertCaretBtn = new QPushButton(AppIcons::get(IconId::InsertCaret), QStringLiteral("光标插入"), this);
    m_newTabBtn = new QPushButton(AppIcons::get(IconId::NewTab), QStringLiteral("放入新标签"), this);
    applyRow1->addWidget(m_replaceSelBtn);
    applyRow1->addWidget(m_insertCaretBtn);
    applyRow1->addWidget(m_newTabBtn);
    diffLayout->addLayout(applyRow1);

    auto* applyRow2 = new QHBoxLayout();
    m_copySuggBtn = new QPushButton(AppIcons::get(IconId::Copy), QStringLiteral("复制建议"), this);
    m_retryBtn = new QPushButton(AppIcons::get(IconId::Retry), QStringLiteral("重试"), this);
    applyRow2->addWidget(m_copySuggBtn);
    applyRow2->addWidget(m_retryBtn);
    applyRow2->addStretch();
    diffLayout->addLayout(applyRow2);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        applyTheme();
        if (m_proposal && (m_proposal->complete || m_proposal->failed)) renderDiff();
    });

    connect(m_togglePreviewBtn, &QPushButton::toggled, this, [this](bool visible) {
        if (visible && m_snapshotPreviewBox->document()->isEmpty())
            m_snapshotPreviewBox->setPlainText(m_lastSnapshotPreview);
        m_snapshotPreviewBox->setVisible(visible);
    });
    connect(m_replaceSelBtn, &QPushButton::clicked, this, [this]() {
        if (!m_proposal || !m_proposal->complete || m_proposal->failed || m_proposal->suggestedText.isEmpty()) return;
        emit applyReplaceSelectionRequested(
            m_proposal->targetDocId,
            m_proposal->targetDocVersion,
            m_proposal->selectionStart,
            m_proposal->selectionEnd,
            m_proposal->suggestedText);
        refreshTargetStaleness();
    });
    connect(m_insertCaretBtn, &QPushButton::clicked, this, [this]() {
        if (!m_proposal || !m_proposal->complete || m_proposal->failed || m_proposal->suggestedText.isEmpty()) return;
        if (!m_activeDoc || m_activeDoc->isApplyingReplacement() || m_activeDoc->docId() != m_proposal->targetDocId ||
            m_activeDoc->viewVersion() != m_proposal->targetDocVersion || m_activeDoc->isReadOnly()) {
            refreshTargetStaleness();
            return;
        }
        emit insertAtCaretRequested(m_proposal->suggestedText);
        refreshTargetStaleness();
    });
    connect(m_newTabBtn, &QPushButton::clicked, this, [this]() {
        if (m_proposal && !m_proposal->suggestedText.isEmpty()) {
            emit openInNewTabRequested(
                QStringLiteral("AI-%1").arg(m_proposal->templateName),
                m_proposal->suggestedText);
        }
    });
    connect(m_copySuggBtn, &QPushButton::clicked, this, [this]() {
        if (m_proposal && !m_proposal->suggestedText.isEmpty()) {
            QApplication::clipboard()->setText(m_proposal->suggestedText);
        }
    });
    connect(m_retryBtn, &QPushButton::clicked, this, &AiProposalPane::onRetryClicked);

    m_streamRenderTimer.setSingleShot(true);
    m_streamRenderTimer.setInterval(60);
    connect(&m_streamRenderTimer, &QTimer::timeout, this, [this]() {
        if (m_dirty) {
            m_dirty = false;
            if (m_proposal) {
                m_suggView->setPlainText(plainPreview(m_proposal->suggestedText));
            }
        }
    });

    updateActionButtons();
}

AiProposalPane::~AiProposalPane() {
    stopRequest();
}

void AiProposalPane::applyTheme() {
    const auto& tm = ThemeManager::instance();
    const auto& p = tm.palette();
    m_stalenessBanner->setStyleSheet(QStringLiteral(
        "background: %1; border: 1px solid %2; color: %3; padding: 6px; border-radius: 4px;")
        .arg(p.warningBg.name(), p.warningBorder.name(), p.warningText.name()));
    m_snapshotPreviewBox->setStyleSheet(QStringLiteral(
        "background: %1; color: %2; font-size: 11px;").arg(p.surfaceBg.name(), p.textPrimary.name()));
    m_origView->setStyleSheet(tm.textPaneStyle());
    m_suggView->setStyleSheet(tm.textPaneStyle());
    m_replaceSelBtn->setStyleSheet(tm.primarySuccessButtonStyle());
}

void AiProposalPane::setSettings(const AiSettings& settings) {
    const QString oldEp = AiSettings::normalizeEndpointKey(m_settings.endpointUrl);
    const QString newEp = AiSettings::normalizeEndpointKey(settings.endpointUrl);
    const bool endpointChanged = (!oldEp.isEmpty() && oldEp != newEp);
    m_settings = settings;
    if (endpointChanged || !m_settings.enabled) {
        stopRequest();
    }
    updateActionButtons();
}

void AiProposalPane::setActiveDocument(const IDocument* doc) {
    m_activeDoc = doc;
    refreshTargetStaleness();
}

bool AiProposalPane::isBusy() const {
    return m_session && m_session->isActive();
}

bool AiProposalPane::isReplaceSelectionEnabled() const {
    return m_replaceSelBtn->isEnabled();
}

bool AiProposalPane::isInsertAtCaretEnabled() const {
    return m_insertCaretBtn->isEnabled();
}

bool AiProposalPane::isRetryEnabled() const {
    return m_retryBtn->isEnabled();
}

bool AiProposalPane::canRetryLastSnapshot() const {
    if (!m_lastSnapshot || !m_service || !m_settings.enabled || isBusy()) return false;
    return AiRequestBuilder::isSnapshotValidForSend(*m_lastSnapshot, m_settings, m_activeDoc);
}

void AiProposalPane::stopRequest() {
    m_streamRenderTimer.stop();
    m_dirty = false;
    if (m_session && m_session->isActive()) {
        m_session->cancel();
    }
}

void AiProposalPane::startProposal(const AiRequestSnapshot& snapshot, const AiSettings& settings) {
    m_settings = settings;
    if (!settings.enabled || !m_service) {
        QMessageBox::information(this, QStringLiteral("AI 已关闭"), QStringLiteral("请先在 AI 设置中启用 AI 模块。"));
        return;
    }

    // Cancel any previous in-flight proposal session (does NOT disturb AiChatPane!)
    stopRequest();

    m_lastSnapshot = snapshot;
    m_lastSnapshotPreview = snapshot.buildHumanPreview();
    m_snapshotPreviewBox->clear();
    if (m_togglePreviewBtn->isChecked()) m_snapshotPreviewBox->setPlainText(m_lastSnapshotPreview);
    m_togglePreviewBtn->setEnabled(true);

    AiDiffProposal prop;
    prop.targetDocId = snapshot.targetDocId;
    prop.targetDocVersion = snapshot.targetDocVersion;
    prop.selectionStart = snapshot.selectionStart;
    prop.selectionEnd = snapshot.selectionEnd;
    prop.originalText = snapshot.originalSelectionText;
    prop.templateName = snapshot.templateName;
    m_proposal = prop;

    m_titleLabel->setText(QStringLiteral("正在执行「%1」...").arg(snapshot.templateName));
    m_origView->setPlainText(plainPreview(m_proposal->originalText));
    m_suggView->clear();

    m_session = m_service->createSession(snapshot, settings, true, this);
    connect(m_session, &AiRequestSession::deltaReceived, this, &AiProposalPane::onDeltaReceived);
    connect(m_session, &AiRequestSession::finished, this, &AiProposalPane::onFinished);
    connect(m_session, &AiRequestSession::failed, this, &AiProposalPane::onFailed);
    connect(m_session, &AiRequestSession::cancelled, this, &AiProposalPane::onCancelled);
    connect(m_session, &AiRequestSession::completed, m_session, &QObject::deleteLater);

    if (m_session->start()) {
        emit busyChanged(true, QStringLiteral("正在生成「%1」...").arg(snapshot.templateName));
    }
    refreshTargetStaleness();
}

void AiProposalPane::onRetryClicked() {
    if (!canRetryLastSnapshot()) return;
    startProposal(*m_lastSnapshot, m_settings);
}

void AiProposalPane::onDeltaReceived(uint64_t requestId, const QString& delta) {
    if (!m_session || m_session->requestId() != requestId || !m_proposal) return;
    const auto previousLength = m_proposal->suggestedText.size();
    m_proposal->suggestedText += delta;
    if (previousLength > kMaxPreviewChars) return;
    m_dirty = true;
    if (!m_streamRenderTimer.isActive()) m_streamRenderTimer.start();
}

void AiProposalPane::onFinished(uint64_t requestId, const QString& fullText) {
    if (!m_session || m_session->requestId() != requestId || !m_proposal) return;
    m_streamRenderTimer.stop();
    m_dirty = false;
    m_session.clear();

    m_proposal->suggestedText = fullText;
    m_proposal->complete = true;
    m_proposal->failed = false;
    m_titleLabel->setText(QStringLiteral("「%1」建议已完成（确认后才会修改正文）").arg(m_proposal->templateName));
    emit busyChanged(false, QStringLiteral("生成完成"));
    renderDiff();
    refreshTargetStaleness();
}

void AiProposalPane::onFailed(uint64_t requestId, AiErrorKind /*kind*/, const QString& message, const QString& partialText) {
    if (!m_session || m_session->requestId() != requestId || !m_proposal) return;
    m_streamRenderTimer.stop();
    m_dirty = false;
    m_session.clear();

    m_proposal->suggestedText = partialText;
    m_proposal->complete = false;
    m_proposal->failed = true;
    m_proposal->errorMessage = message;
    m_titleLabel->setText(QStringLiteral("「%1」未完成：%2").arg(m_proposal->templateName, message));
    emit busyChanged(false, QStringLiteral("请求失败"));
    renderDiff();
    refreshTargetStaleness();
}

void AiProposalPane::onCancelled(uint64_t requestId) {
    if (!m_session || m_session->requestId() != requestId || !m_proposal) return;
    m_streamRenderTimer.stop();
    m_dirty = false;
    m_session.clear();

    m_proposal->complete = false;
    m_proposal->failed = true;
    m_proposal->errorMessage = QStringLiteral("已手动停止，半段结果不会自动写入。");
    m_titleLabel->setText(QStringLiteral("「%1」已停止").arg(m_proposal->templateName));
    emit busyChanged(false, QStringLiteral("已停止"));
    renderDiff();
    refreshTargetStaleness();
}

void AiProposalPane::renderDiff() {
    if (!m_proposal) {
        m_origView->clear();
        m_suggView->clear();
        return;
    }
    QString leftHtml, rightHtml;
    const auto& original = m_proposal->originalText;
    const auto& suggested = m_proposal->suggestedText;
    if (original.size() <= kMaxPreviewChars && suggested.size() <= kMaxPreviewChars &&
        original.count('\n') + original.count('\r') + suggested.count('\n') + suggested.count('\r') <= kMaxBreaks) {
        DiffHtmlRenderer::renderSideBySide(original, suggested, ThemeManager::instance().palette(), leftHtml, rightHtml);
    }
    if (leftHtml.isEmpty() || rightHtml.isEmpty() || leftHtml.size() + rightHtml.size() > kMaxHtml) {
        m_origView->setPlainText(plainPreview(original));
        m_suggView->setPlainText(plainPreview(suggested));
        return;
    }
    m_origView->setHtml(leftHtml);
    m_suggView->setHtml(rightHtml);
}

void AiProposalPane::refreshTargetStaleness() {
    if (!m_proposal) {
        m_stalenessBanner->hide();
        updateActionButtons();
        return;
    }

    QString warning;
    bool canReplace = m_proposal->complete && !m_proposal->failed;

    if (m_proposal->failed) {
        warning = m_proposal->errorMessage;
        canReplace = false;
    } else if (!m_activeDoc) {
        warning = QStringLiteral("原标签已关闭，替换选区已失效；仍可查看、复制或放入新标签。");
        canReplace = false;
    } else if (m_activeDoc->docId() != m_proposal->targetDocId) {
        warning = QStringLiteral("当前已切换至其他标签，禁止向其他文档替换选区；切换回原标签或选择放入新标签。");
        canReplace = false;
    } else if (m_activeDoc->viewVersion() != m_proposal->targetDocVersion) {
        warning = QStringLiteral("正文或所在分页已变化，无法应用原建议。仍可复制或放入新标签。");
        canReplace = false;
    } else if (m_activeDoc->isApplyingReplacement()) {
        warning = QStringLiteral("当前文档正在执行替换，请等待完成。");
        canReplace = false;
    } else if (m_activeDoc->isReadOnly()) {
        warning = QStringLiteral("当前文档为只读状态，无法替换选区。");
        canReplace = false;
    }

    if (warning.isEmpty()) {
        m_stalenessBanner->hide();
    } else {
        m_stalenessBanner->setText(warning);
        m_stalenessBanner->show();
    }

    m_replaceSelBtn->setEnabled(canReplace && !m_proposal->suggestedText.isEmpty());
    m_insertCaretBtn->setEnabled(canReplace && !m_proposal->suggestedText.isEmpty());
    updateActionButtons();
}

void AiProposalPane::updateActionButtons() {
    const bool hasSuggText = m_proposal.has_value() && m_proposal->complete && !m_proposal->failed &&
                             !m_proposal->suggestedText.isEmpty();
    const bool targetMatches = m_proposal.has_value() &&
                               m_proposal->complete &&
                               !m_proposal->failed &&
                               m_activeDoc != nullptr &&
                               m_activeDoc->docId() == m_proposal->targetDocId &&
                               m_activeDoc->viewVersion() == m_proposal->targetDocVersion &&
                               !m_activeDoc->isReadOnly() && !m_activeDoc->isApplyingReplacement();
    // Never allow replacing user selection with empty/error suggestion
    m_replaceSelBtn->setEnabled(targetMatches && hasSuggText);
    // Guard against mis-inserting stale/truncated/wrong-tab proposals into another tab's content
    m_insertCaretBtn->setEnabled(targetMatches && hasSuggText);
    m_newTabBtn->setEnabled(hasSuggText);
    m_copySuggBtn->setEnabled(hasSuggText);

    const bool endpointChanged = m_lastSnapshot.has_value() &&
                                 AiSettings::normalizeEndpointKey(m_lastSnapshot->endpointUrl) !=
                                     AiSettings::normalizeEndpointKey(m_settings.endpointUrl);
    m_retryBtn->setEnabled(canRetryLastSnapshot());
    m_retryBtn->setToolTip(endpointChanged
                               ? QStringLiteral("AI 服务地址已变更，为防止凭据错发至旧服务已禁用重试，请重新发起请求")
                               : QStringLiteral("使用原请求快照重新生成"));
}

} // namespace litetext
