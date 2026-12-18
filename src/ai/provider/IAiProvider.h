#pragma once

#include "ai/AiTypes.h"

#include <QByteArray>
#include <QNetworkRequest>
#include <QString>

namespace litetext {

struct AiStreamChunk {
    QString deltaText;
    QString finishReason; // e.g. "stop", "length", "content_filter", "tool_calls"
    QString errorMessage; // Non-empty when provider sends an inline JSON {"error": ...} payload (even under HTTP 200)
    bool isDoneMarker = false;
};

// Protocol adapter interface (Phase 1: OpenAI-compatible; Phase 2+: Anthropic, Gemini, DeepSeek, Tool Calling).
class IAiProvider {
public:
    virtual ~IAiProvider() = default;

    virtual QString providerId() const = 0;
    virtual QNetworkRequest buildNetworkRequest(const AiRequestSnapshot& snapshot,
                                                const AiSettings& settings,
                                                bool stream) const = 0;
    virtual QByteArray serializeRequestBody(const AiRequestSnapshot& snapshot, bool stream) const = 0;
    virtual bool parseSseDataPayload(const QByteArray& dataPayload, AiStreamChunk& outChunk) const = 0;
    virtual bool parseNonStreamBody(const QByteArray& rawBody,
                                    QString& outFullText,
                                    QString* outFinishReason = nullptr,
                                    QString* outErrorMessage = nullptr) const = 0;
};

} // namespace litetext
