#pragma once

#include "IAiProvider.h"

namespace litetext {

class OpenAiCompatibleProvider final : public IAiProvider {
public:
    static QString id() { return QStringLiteral("openai_compatible"); }

    QString providerId() const override { return id(); }
    QNetworkRequest buildNetworkRequest(const AiRequestSnapshot& snapshot,
                                        const AiSettings& settings,
                                        bool stream) const override;
    QByteArray serializeRequestBody(const AiRequestSnapshot& snapshot, bool stream) const override;
    bool parseSseDataPayload(const QByteArray& dataPayload, AiStreamChunk& outChunk) const override;
    bool parseNonStreamBody(const QByteArray& rawBody,
                            QString& outFullText,
                            QString* outFinishReason = nullptr,
                            QString* outErrorMessage = nullptr) const override;
};

} // namespace litetext
