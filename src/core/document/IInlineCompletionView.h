#pragma once

#include <QString>
#include <cstdint>

namespace litetext {

class IInlineCompletionView {
public:
    virtual ~IInlineCompletionView() = default;
    virtual void setGhostSuggestion(const QString& text, uint64_t expectedVersion, int64_t expectedCaret) = 0;
    virtual void clearGhostSuggestion() = 0;
    virtual bool hasGhostSuggestion() const = 0;
    virtual QString ghostSuggestion() const = 0;
    virtual bool acceptGhostSuggestion() = 0;
    virtual bool isImeComposing() const = 0;
};

} // namespace litetext
