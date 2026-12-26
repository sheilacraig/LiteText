#pragma once

#include "app/IAiUserInteraction.h"

#include <functional>

class QWidget;

namespace litetext {

// Qt Widgets implementation of IUserInteraction (bridges pure app controllers to QMessageBox / QFileDialog / Dialogs).
class QtUserInteraction final : public IUserInteraction, public IAiUserInteraction {
public:
    explicit QtUserInteraction(QWidget* parentWindow,
                               std::function<void()> openAiSettingsCallback = {});

    void showWarning(const QString& title, const QString& message) override;
    void showInfo(const QString& title, const QString& message) override;
    bool askConfirm(const QString& title, const QString& message, bool defaultYes = false) override;
    bool askSaveAfterFailure(const QString& title, const QString& errorMessage) override;
    SavePromptChoice askSaveBeforeClose(const QString& displayName, bool isUntitledDraft) override;
    ExternalConflictChoice askExternalConflict(const QString& displayName, bool allowReload) override;
    QString askSaveFilePath(const QString& initialPath) override;

    bool askEnableAiSettings(const QString& title, const QString& message) override;
    void openAiSettings() override;
    std::optional<AiRequestSnapshot> askSelectionRequestPreview(
        const AiSettings& settings,
        const AiTemplate& tpl,
        const IDocument& doc) override;

private:
    QWidget* m_parent = nullptr;
    std::function<void()> m_openAiSettingsCb;
};

} // namespace litetext
