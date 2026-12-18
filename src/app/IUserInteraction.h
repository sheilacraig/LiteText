#pragma once

#include "ai/AiTypes.h"
#include "core/document/IDocument.h"

#include <QString>
#include <optional>

namespace litetext {

enum class SavePromptChoice {
    Save,
    Discard,
    Cancel
};

enum class ExternalConflictChoice {
    Reload,
    Overwrite,
    SaveAs,
    Cancel
};

// Abstract user-interaction boundary so app controllers never directly depend on QMessageBox / QFileDialog.
class IUserInteraction {
public:
    virtual ~IUserInteraction() = default;

    virtual void showWarning(const QString& title, const QString& message) = 0;
    virtual void showInfo(const QString& title, const QString& message) = 0;
    virtual bool askConfirm(const QString& title, const QString& message, bool defaultYes = false) = 0;
    virtual bool askSaveAfterFailure(const QString& title, const QString& errorMessage) = 0;
    virtual SavePromptChoice askSaveBeforeClose(const QString& displayName, bool isUntitledDraft) = 0;
    virtual ExternalConflictChoice askExternalConflict(const QString& displayName) = 0;
    virtual QString askSaveFilePath(const QString& initialPath) = 0;

    virtual bool askEnableAiSettings(const QString& title, const QString& message) = 0;
    virtual void openAiSettings() = 0;
    virtual std::optional<AiRequestSnapshot> askSelectionRequestPreview(
        const AiSettings& settings,
        const AiTemplate& tpl,
        const IDocument& doc) = 0;
};

// Safe non-interactive implementation for headless operations and automated tests.
class NullUserInteraction final : public IUserInteraction {
public:
    void showWarning(const QString&, const QString&) override {}
    void showInfo(const QString&, const QString&) override {}
    bool askConfirm(const QString&, const QString&, bool) override { return false; }
    bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
    SavePromptChoice askSaveBeforeClose(const QString&, bool) override { return SavePromptChoice::Discard; }
    ExternalConflictChoice askExternalConflict(const QString&) override { return ExternalConflictChoice::Cancel; }
    QString askSaveFilePath(const QString&) override { return {}; }
    bool askEnableAiSettings(const QString&, const QString&) override { return false; }
    void openAiSettings() override {}
    std::optional<AiRequestSnapshot> askSelectionRequestPreview(
        const AiSettings&, const AiTemplate&, const IDocument&) override { return std::nullopt; }
};

} // namespace litetext
