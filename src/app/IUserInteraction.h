#pragma once

#include <QString>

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
class IMessageInteraction {
public:
    virtual ~IMessageInteraction() = default;

    virtual void showWarning(const QString& title, const QString& message) = 0;
    virtual void showInfo(const QString& title, const QString& message) = 0;
    virtual bool askConfirm(const QString& title, const QString& message, bool defaultYes = false) = 0;
};

class IUserInteraction : public virtual IMessageInteraction {
public:
    virtual bool askSaveAfterFailure(const QString& title, const QString& errorMessage) = 0;
    virtual SavePromptChoice askSaveBeforeClose(const QString& displayName, bool isUntitledDraft) = 0;
    virtual ExternalConflictChoice askExternalConflict(const QString& displayName, bool allowReload) = 0;
    virtual QString askSaveFilePath(const QString& initialPath) = 0;
};

// Safe non-interactive implementation for headless operations and automated tests.
class NullUserInteraction final : public IUserInteraction {
public:
    void showWarning(const QString&, const QString&) override {}
    void showInfo(const QString&, const QString&) override {}
    bool askConfirm(const QString&, const QString&, bool) override { return false; }
    bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
    SavePromptChoice askSaveBeforeClose(const QString&, bool) override { return SavePromptChoice::Discard; }
    ExternalConflictChoice askExternalConflict(const QString&, bool) override { return ExternalConflictChoice::Cancel; }
    QString askSaveFilePath(const QString&) override { return {}; }
};

} // namespace litetext
