#pragma once

#include "IPreferencesPage.h"

namespace litetext {

class AiShortcutsPrefsPage final : public IPreferencesPage {
    Q_OBJECT
public:
    explicit AiShortcutsPrefsPage(QWidget* parent = nullptr);

    QString pageId() const override { return QStringLiteral("ai_shortcuts"); }
    QString title() const override { return QStringLiteral("AI 与快捷键"); }
    QIcon icon() const override;

    void loadFromSettings(const AppSettings& settings) override { Q_UNUSED(settings); }
    void applyToSettings(AppSettings& settings) const override { Q_UNUSED(settings); }

signals:
    void openAiSettingsRequested();
    void openTemplateManagerRequested();
};

} // namespace litetext
