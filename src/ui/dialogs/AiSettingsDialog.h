#pragma once

#include "ai/AiTypes.h"

#include <QDialog>
#include <QMap>
#include <QString>

class QCheckBox;
class QKeySequenceEdit;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace litetext {

class AiSettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit AiSettingsDialog(const AiSettings& current, QWidget* parent = nullptr);

    AiSettings resultSettings() const;
    void accept() override;

    // Programmatic accessors for automated UI verification
    void setEndpointUrl(const QString& url);
    void setApiKey(const QString& key);
    QString apiKeyText() const;
    bool isInlineAuthChecked() const;
    void setInlineAuthChecked(bool checked);

private:
    void onEndpointTextChanged();
    void onApiKeyTextChanged(const QString& text);
    void updateInlineAuthHint();

    AiSettings m_initial;
    int m_authorizedBefore = 0;
    int m_authorizedAfter = 0;
    QMap<QString, QString> m_endpointKeys;
    QString m_activeEndpointKey;
    bool m_updatingKeyField = false;
    bool m_pendingApiKey = false;

    QCheckBox* m_enabledCheck = nullptr;
    QLineEdit* m_endpointEdit = nullptr;
    QLineEdit* m_apiKeyEdit = nullptr;
    QCheckBox* m_rememberKeyCheck = nullptr;
    QLineEdit* m_modelEdit = nullptr;
    QSpinBox* m_timeoutSpin = nullptr;
    QKeySequenceEdit* m_shortcutEdit = nullptr;
    QCheckBox* m_inlineAuthCheck = nullptr;
    QSpinBox* m_beforeCharsSpin = nullptr;
    QSpinBox* m_afterCharsSpin = nullptr;
    QCheckBox* m_alwaysPreviewCheck = nullptr;
    QLabel* m_inlineAuthHint = nullptr;
};

} // namespace litetext
