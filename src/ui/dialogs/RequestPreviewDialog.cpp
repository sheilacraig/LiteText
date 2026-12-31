#include "RequestPreviewDialog.h"
#include "ai/AiRequestBuilder.h"
#include "ai/AiTemplates.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace litetext {

RequestPreviewDialog::RequestPreviewDialog(const AiSettings& settings,
                                           const AiTemplate& tpl,
                                           const IDocument& doc,
                                           QWidget* parent)
    : QDialog(parent),
      m_template(tpl),
      m_snapshot(AiRequestBuilder::buildSelectionSnapshot(settings, tpl, doc, ExtraField::None)) {
    setWindowTitle(QStringLiteral("发送前请求预览与字段授权 - %1").arg(tpl.name));
    setWindowIcon(AppIcons::get(IconId::PreviewEye));
    resize(620, 480);

    m_requestedExtras = m_snapshot.requestedExtras;
    m_authorizedExtras = ExtraField::None; // Extra fields ALWAYS start unchecked (explicit consent)

    auto* root = new QVBoxLayout(this);

    auto* infoLabel = new QLabel(
        QStringLiteral("发送前请核对目标服务、附加字段与实际发送文本。凭据已隐藏，实际请求与下方快照完全一致。"), this);
    infoLabel->setWordWrap(true);
    root->addWidget(infoLabel);

    if (m_requestedExtras != ExtraField::None) {
        auto* consentBox = new QGroupBox(QStringLiteral("模板请求的额外字段（逐项授权，互不继承）"), this);
        auto* cl = new QVBoxLayout(consentBox);

        if (m_requestedExtras.testFlag(ExtraField::CurrentLine)) {
            m_currentLineCheck = new QCheckBox(
                QStringLiteral("授权发送「当前行」（可能包含选区之外的同行文字）"), consentBox);
            if (m_snapshot.currentLineUnavailable) {
                m_currentLineCheck->setChecked(false);
                m_currentLineCheck->setEnabled(false);
                m_currentLineCheck->setText(tr("当前行超过 4 MiB 或无法完整读取，本次不会发送当前行。"));
            }
            connect(m_currentLineCheck, &QCheckBox::toggled, this, &RequestPreviewDialog::rebuildPreview);
            cl->addWidget(m_currentLineCheck);
        }
        if (m_requestedExtras.testFlag(ExtraField::Filename)) {
            m_filenameCheck = new QCheckBox(
                QStringLiteral("授权发送「文件名」（仅含名称和扩展名，不含目录路径）"), consentBox);
            connect(m_filenameCheck, &QCheckBox::toggled, this, &RequestPreviewDialog::rebuildPreview);
            cl->addWidget(m_filenameCheck);
        }
        if (m_requestedExtras.testFlag(ExtraField::CursorContext)) {
            m_cursorContextCheck = new QCheckBox(
                QStringLiteral("授权发送「光标上下文」（光标前 %1 字 / 后 %2 字）")
                    .arg(settings.inlineContextBeforeChars)
                    .arg(settings.inlineContextAfterChars),
                consentBox);
            connect(m_cursorContextCheck, &QCheckBox::toggled, this, &RequestPreviewDialog::rebuildPreview);
            cl->addWidget(m_cursorContextCheck);
        }

        auto* tip = new QLabel(QStringLiteral("未勾选的字段将被移除，不会随本次请求发送。"), consentBox);
        tip->setStyleSheet(ThemeManager::instance().mutedHintStyle());
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, tip, [tip]() {
            tip->setStyleSheet(ThemeManager::instance().mutedHintStyle());
        });
        cl->addWidget(tip);
        root->addWidget(consentBox);
    }

    m_previewEdit = new QPlainTextEdit(this);
    m_previewEdit->setReadOnly(true);
    m_previewEdit->setStyleSheet(ThemeManager::instance().previewBoxStyle());
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        m_previewEdit->setStyleSheet(ThemeManager::instance().previewBoxStyle());
    });
    root->addWidget(m_previewEdit, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确认并发送"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    m_previewEdit->setPlainText(m_snapshot.buildHumanPreview());
}

void RequestPreviewDialog::rebuildPreview() {
    ExtraFieldFlags auth = ExtraField::None;
    if (m_currentLineCheck && m_currentLineCheck->isChecked()) auth |= ExtraField::CurrentLine;
    if (m_filenameCheck && m_filenameCheck->isChecked()) auth |= ExtraField::Filename;
    if (m_cursorContextCheck && m_cursorContextCheck->isChecked()) auth |= ExtraField::CursorContext;

    m_authorizedExtras = auth;
    AiRequestBuilder::setSelectionExtras(m_snapshot, m_template, m_authorizedExtras);
    m_previewEdit->setPlainText(m_snapshot.buildHumanPreview());
}

} // namespace litetext
