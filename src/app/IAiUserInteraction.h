#pragma once

#include "IUserInteraction.h"
#include "ai/AiTypes.h"
#include <optional>

namespace litetext {

class IDocument;

class IAiUserInteraction : public virtual IMessageInteraction {
public:
    virtual bool askEnableAiSettings(const QString& title, const QString& message) = 0;
    virtual void openAiSettings() = 0;
    virtual std::optional<AiRequestSnapshot> askSelectionRequestPreview(
        const AiSettings& settings, const AiTemplate& tpl, const IDocument& doc) = 0;
};

class NullAiUserInteraction final : public IAiUserInteraction {
public:
    void showWarning(const QString&, const QString&) override {}
    void showInfo(const QString&, const QString&) override {}
    bool askConfirm(const QString&, const QString&, bool) override { return false; }
    bool askEnableAiSettings(const QString&, const QString&) override { return false; }
    void openAiSettings() override {}
    std::optional<AiRequestSnapshot> askSelectionRequestPreview(
        const AiSettings&, const AiTemplate&, const IDocument&) override { return std::nullopt; }
};

} // namespace litetext
