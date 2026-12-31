#pragma once

#include "AiTypes.h"

#include <QString>

namespace litetext {

bool usesRemoteHttp(const QString& url);
QStringList inlineExtensions(const QString& patterns);

class AiSettingsStore {
public:
    static QString configFilePath();
    static AiSettings load(const QString& overridePath = {});
    // Persists settings atomically; persists DPAPI-encrypted key iff settings.persistApiKeyEncrypted is true.
    static bool save(const AiSettings& settings, const QString& overridePath = {});
};

} // namespace litetext
