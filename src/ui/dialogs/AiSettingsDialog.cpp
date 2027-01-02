#include "AiSettingsDialog.h"
#include "ai/AiSettings.h"
#include "core/platform/CredentialProtector.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace litetext {

AiSettingsDialog::AiSettingsDialog(const AiSettings& current, QWidget* parent)
    : QDialog(parent),
      m_initial(current),
      m_endpointKeys(current.endpointApiKeys),
      m_activeEndpointKey(AiSettings::normalizeEndpointKey(current.endpointUrl)) {
    const QString activeKey = current.apiKeyForEndpoint(current.endpointUrl);
    if (!m_activeEndpointKey.isEmpty() && !activeKey.isEmpty()) {
        m_endpointKeys.insert(m_activeEndpointKey, activeKey);
    }

    setWindowTitle(QStringLiteral("AI 模型与安全设置"));
    setWindowIcon(AppIcons::get(IconId::AiSettings));
    resize(520, 440);

    auto* root = new QVBoxLayout(this);

    m_enabledCheck = new QCheckBox(QStringLiteral("启用 AI 模块（关闭时不发起任何网络请求）"), this);
    m_enabledCheck->setChecked(current.enabled);
    root->addWidget(m_enabledCheck);

    auto* srvBox = new QGroupBox(QStringLiteral("OpenAI 兼容服务配置"), this);
    auto* form = new QFormLayout(srvBox);

    m_endpointEdit = new QLineEdit(current.endpointUrl, srvBox);
    m_endpointEdit->setPlaceholderText(QStringLiteral("例如：http://127.0.0.1:1234/v1/chat/completions"));

    m_apiKeyEdit = new QLineEdit(activeKey, srvBox);
    m_apiKeyEdit->setEchoMode(QLineEdit::Password);

    m_rememberKeyCheck = new QCheckBox(
        QStringLiteral("使用 Windows 加密记住各服务 API Key 到本机用户目录（不勾选则仅内存保留）"), srvBox);
    // Preserve prior user opt-in so reopening settings never silently wipes their stored DPAPI key (Bug #2 fix!)
    m_rememberKeyCheck->setChecked(current.persistApiKeyEncrypted && CredentialProtector::isSupported());
    if (!CredentialProtector::isSupported()) {
        m_rememberKeyCheck->setEnabled(false);
        m_rememberKeyCheck->setText(tr("当前平台不支持加密保存，密钥仅在本次运行中使用"));
    }

    m_modelEdit = new QLineEdit(current.model, srvBox);
    m_modelEdit->setPlaceholderText(QStringLiteral("例如：gpt-4o-mini / qwen2.5-7b-instruct"));

    m_timeoutSpin = new QSpinBox(srvBox);
    m_timeoutSpin->setRange(1000, 300000);
    m_timeoutSpin->setSingleStep(1000);
    m_timeoutSpin->setSuffix(QStringLiteral(" ms"));
    m_timeoutSpin->setValue(current.timeoutMs);

    m_alwaysPreviewCheck = new QCheckBox(QStringLiteral("选区命令发送前总是弹出请求预览与确认窗口"), srvBox);
    m_alwaysPreviewCheck->setChecked(current.alwaysPreviewBeforeSend);

    form->addRow(QStringLiteral("服务地址："), m_endpointEdit);
    auto* warning = new QLabel(tr("该 HTTP 服务会明文传输 API Key 和正文，建议改用 HTTPS。"), srvBox);
    warning->setObjectName("remoteHttpWarning");
    warning->setWordWrap(true);
    form->addRow(QString(), warning);
    warning->setVisible(usesRemoteHttp(current.endpointUrl));
    connect(m_endpointEdit, &QLineEdit::textChanged, warning, [warning](const QString& url) {
        warning->setVisible(usesRemoteHttp(url));
    });
    form->addRow(QStringLiteral("API Key："), m_apiKeyEdit);
    form->addRow(QString(), m_rememberKeyCheck);
    form->addRow(QStringLiteral("模型名称："), m_modelEdit);
    m_timeoutSpin->setToolTip(tr("从发送到完成的总时限，收到流式回复不会重置计时。"));
    form->addRow(QStringLiteral("请求总时限："), m_timeoutSpin);
    form->addRow(QString(), m_alwaysPreviewCheck);
    root->addWidget(srvBox);

    auto* inlineBox = new QGroupBox(QStringLiteral("手动行内补全（独立权限）"), this);
    auto* inlineForm = new QFormLayout(inlineBox);

    m_shortcutEdit = new QKeySequenceEdit(QKeySequence(current.inlineShortcut), inlineBox);
    m_inlineAuthCheck = new QCheckBox(QStringLiteral("授权手动补全发送光标前后上下文（不继承选区命令权限）"), inlineBox);
    m_inlineAuthCheck->setChecked(current.isInlineContextAuthorizationValid());
    m_authorizedBefore = current.inlineAuthorizedBeforeChars;
    m_authorizedAfter = current.inlineAuthorizedAfterChars;

    auto* rangeRow = new QHBoxLayout();
    m_beforeCharsSpin = new QSpinBox(inlineBox);
    m_beforeCharsSpin->setRange(0, 4000);
    m_beforeCharsSpin->setValue(current.inlineContextBeforeChars);
    m_beforeCharsSpin->setSuffix(QStringLiteral(" 字"));

    m_afterCharsSpin = new QSpinBox(inlineBox);
    m_afterCharsSpin->setRange(0, 2000);
    m_afterCharsSpin->setValue(current.inlineContextAfterChars);
    m_afterCharsSpin->setSuffix(QStringLiteral(" 字"));

    rangeRow->addWidget(new QLabel(QStringLiteral("光标前："), inlineBox));
    rangeRow->addWidget(m_beforeCharsSpin);
    rangeRow->addSpacing(12);
    rangeRow->addWidget(new QLabel(QStringLiteral("光标后："), inlineBox));
    rangeRow->addWidget(m_afterCharsSpin);
    rangeRow->addStretch();

    m_inlineAuthHint = new QLabel(inlineBox);
    m_inlineAuthHint->setWordWrap(true);
    m_inlineAuthHint->setStyleSheet(ThemeManager::instance().mutedHintStyle());
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        m_inlineAuthHint->setStyleSheet(ThemeManager::instance().mutedHintStyle());
    });

    inlineForm->addRow(QStringLiteral("触发快捷键："), m_shortcutEdit);
    inlineForm->addRow(QStringLiteral("截取范围："), rangeRow);
    inlineForm->addRow(QString(), m_inlineAuthCheck);
    inlineForm->addRow(QString(), m_inlineAuthHint);
    root->addWidget(inlineBox);

    connect(m_endpointEdit, &QLineEdit::textChanged, this, &AiSettingsDialog::onEndpointTextChanged);
    connect(m_endpointEdit, &QLineEdit::editingFinished, this, [this] {
        if (m_pendingApiKey && !m_activeEndpointKey.isEmpty()) onApiKeyTextChanged(m_apiKeyEdit->text());
    });
    connect(m_modelEdit, &QLineEdit::textChanged, this, [this] {
        m_inlineAuthCheck->setChecked(false);
        updateInlineAuthHint();
    });
    connect(m_apiKeyEdit, &QLineEdit::textChanged, this, &AiSettingsDialog::onApiKeyTextChanged);
    connect(m_beforeCharsSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AiSettingsDialog::updateInlineAuthHint);
    connect(m_afterCharsSpin, qOverload<int>(&QSpinBox::valueChanged), this, &AiSettingsDialog::updateInlineAuthHint);
    connect(m_inlineAuthCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked) {
            m_authorizedBefore = m_beforeCharsSpin->value();
            m_authorizedAfter = m_afterCharsSpin->value();
            updateInlineAuthHint();
        }
    });
    updateInlineAuthHint();

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &AiSettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

void AiSettingsDialog::setEndpointUrl(const QString& url) { m_endpointEdit->setText(url); }
void AiSettingsDialog::setApiKey(const QString& key) { m_apiKeyEdit->setText(key); }
QString AiSettingsDialog::apiKeyText() const { return m_apiKeyEdit->text(); }
bool AiSettingsDialog::isInlineAuthChecked() const { return m_inlineAuthCheck->isChecked(); }
void AiSettingsDialog::setInlineAuthChecked(bool checked) { m_inlineAuthCheck->setChecked(checked); }

void AiSettingsDialog::onApiKeyTextChanged(const QString& text) {
    if (m_updatingKeyField) return;
    const QString trimmed = text.trimmed();
    m_pendingApiKey = m_activeEndpointKey.isEmpty() && !trimmed.isEmpty();
    if (m_activeEndpointKey.isEmpty()) return;
    if (trimmed.isEmpty()) {
        m_endpointKeys.remove(m_activeEndpointKey);
    } else {
        m_endpointKeys.insert(m_activeEndpointKey, trimmed);
        m_initial.unavailableKeyEndpoints.removeAll(m_activeEndpointKey);
        m_initial.unavailableProtectedKeys.remove(m_activeEndpointKey);
        updateInlineAuthHint();
    }
}

void AiSettingsDialog::onEndpointTextChanged() {
    const QString newKey = AiSettings::normalizeEndpointKey(m_endpointEdit->text());
    if (newKey != m_activeEndpointKey) {
        // Isolate API key per service endpoint: NEVER carry old endpoint's key into a new endpoint!
        m_activeEndpointKey = newKey;
        // 地址尚未完整时输入的密钥，待地址编辑结束再绑定，避免落入中间拼写的域名。
        if (!m_pendingApiKey) {
            m_updatingKeyField = true;
            m_apiKeyEdit->setText(m_endpointKeys.value(m_activeEndpointKey));
            m_updatingKeyField = false;
        }

        // Revoke cursor-context authorization automatically whenever endpoint changes;
        // user must explicitly re-check to authorize sending context to the new service.
        m_inlineAuthCheck->setChecked(false);
    }
    updateInlineAuthHint();
}

void AiSettingsDialog::updateInlineAuthHint() {
    m_apiKeyEdit->setPlaceholderText(m_initial.unavailableKeyEndpoints.contains(m_activeEndpointKey)
        ? tr("原密钥无法验证服务地址，请重新输入密钥") : tr("密钥按服务地址独立保存"));
    const QString curNorm = AiSettings::normalizeEndpointKey(m_endpointEdit->text());
    const QString authNorm = AiSettings::normalizeEndpointKey(m_initial.inlineAuthorizedEndpoint);
    const bool endpointChanged = curNorm != authNorm || m_modelEdit->text().trimmed() != m_initial.inlineAuthorizedModel;
    const bool rangeExpanded = m_beforeCharsSpin->value() > m_authorizedBefore ||
                               m_afterCharsSpin->value() > m_authorizedAfter;
    if (rangeExpanded) m_inlineAuthCheck->setChecked(false);
    if (!m_inlineAuthCheck->isChecked() && (endpointChanged || rangeExpanded) && m_initial.inlineContextAuthorized) {
        m_inlineAuthHint->setText(QStringLiteral(
            "服务地址或模型已变更，或上下文范围已扩大。原授权已取消，请确认后重新勾选。"));
    } else {
        m_inlineAuthHint->setText(QStringLiteral("提示：可改键避开中文输入法冲突。建议仅在按下快捷键时发送光标附近的有限文本。"));
    }
}

void AiSettingsDialog::accept() {
    const auto endpoint = m_endpointEdit->text().trimmed();
    if (!AiSettings::validApiKey(m_apiKeyEdit->text())) {
        m_apiKeyEdit->setFocus();
        QMessageBox::warning(this, tr("密钥无效"), tr("API Key 中不能包含换行或空字符。"));
        return;
    }
    for (auto it = m_endpointKeys.cbegin(); it != m_endpointKeys.cend(); ++it) {
        if (!AiSettings::validApiKey(it.value())) {
            m_apiKeyEdit->setFocus();
            QMessageBox::warning(this, tr("密钥无效"),
                                 tr("服务「%1」的 API Key 包含换行或空字符，请切换并修正后再保存。").arg(it.key()));
            return;
        }
    }
    const bool required = m_enabledCheck->isChecked() || m_inlineAuthCheck->isChecked() || m_pendingApiKey;
    if (required || !endpoint.isEmpty()) {
        if (AiSettings::normalizeEndpointKey(endpoint).isEmpty()) {
            m_endpointEdit->setFocus();
            QMessageBox::warning(this, tr("服务地址无效"), tr("请填写完整的 HTTP 或 HTTPS 地址，不能包含用户信息或片段。"));
            return;
        }
        if (m_modelEdit->text().trimmed().isEmpty()) {
            m_modelEdit->setFocus();
            QMessageBox::warning(this, tr("模型名称为空"), tr("请填写模型名称。"));
            return;
        }
    }
    QDialog::accept();
}

AiSettings AiSettingsDialog::resultSettings() const {
    AiSettings s = m_initial;
    s.enabled = m_enabledCheck->isChecked();
    s.endpointUrl = m_endpointEdit->text().trimmed();
    s.endpointApiKeys = m_endpointKeys;
    const QString normEp = AiSettings::normalizeEndpointKey(s.endpointUrl);
    const QString curKey = m_apiKeyEdit->text().trimmed();
    s.apiKey.clear();
    s.setApiKeyForEndpoint(s.endpointUrl, curKey);
    s.apiKeyBoundEndpoint = normEp;
    s.persistApiKeyEncrypted = CredentialProtector::isSupported()
        ? m_rememberKeyCheck->isChecked()
        : m_initial.persistApiKeyEncrypted;
    if (!s.persistApiKeyEncrypted) {
        s.unavailableKeyEndpoints.clear();
        s.unavailableProtectedKeys.clear();
    }
    s.model = m_modelEdit->text().trimmed();
    if (s.model != m_initial.model.trimmed() || normEp != AiSettings::normalizeEndpointKey(m_initial.endpointUrl))
        s.autoInline = false;
    s.timeoutMs = m_timeoutSpin->value();
    const QString seq = m_shortcutEdit->keySequence().toString(QKeySequence::PortableText);
    s.inlineShortcut = seq.isEmpty() ? QStringLiteral("Ctrl+Space") : seq;
    s.inlineContextBeforeChars = m_beforeCharsSpin->value();
    s.inlineContextAfterChars = m_afterCharsSpin->value();
    s.alwaysPreviewBeforeSend = m_alwaysPreviewCheck->isChecked();

    if (m_inlineAuthCheck->isChecked()) {
        s.grantInlineContextAuthorization();
    } else {
        s.revokeInlineContextAuthorization();
    }
    return s;
}

} // namespace litetext
