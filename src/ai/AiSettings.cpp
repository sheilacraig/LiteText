#include "AiSettings.h"
#include "core/platform/CredentialProtector.h"
#include "core/storage/AppPaths.h"
#include "core/storage/JsonConfigStore.h"

#include <QJsonObject>
#include <QHostAddress>

namespace litetext {

bool usesRemoteHttp(const QString& url) {
    const QUrl service(AiSettings::normalizeEndpointKey(url));
    return service.scheme() == "http" && service.host() != "localhost" &&
           !QHostAddress(service.host()).isLoopback();
}

QStringList inlineExtensions(const QString& patterns) {
    QStringList result;
    for (auto pattern : patterns.toLower().split(',')) {
        pattern = pattern.trimmed();
        if (pattern == "*") {
            result.append(pattern);
            continue;
        }
        if (pattern.startsWith("*.")) pattern.remove(0, 2);
        else if (pattern.startsWith('.')) pattern.remove(0, 1);
        if (!pattern.isEmpty() && !pattern.contains('*')) result.append(pattern);
    }
    result.removeDuplicates();
    return result;
}

QString AiSettingsStore::configFilePath() {
    return AppPaths::aiSettingsFile();
}

AiSettings AiSettingsStore::load(const QString& overridePath) {
    AiSettings s;
    const QString path = overridePath.isEmpty() ? configFilePath() : overridePath;
    const auto maybeObj = JsonConfigStore::readObject(path);
    if (!maybeObj) return s; // Default OFF

    const QJsonObject& obj = *maybeObj;
    s.enabled = obj.value(QStringLiteral("enabled")).toBool(false);
    const QString provider = obj.value(QStringLiteral("providerId")).toString();
    if (!provider.isEmpty()) s.providerId = provider;
    s.endpointUrl = obj.value(QStringLiteral("endpointUrl")).toString(s.endpointUrl);
    s.model = obj.value(QStringLiteral("model")).toString(s.model);
    s.timeoutMs = obj.value(QStringLiteral("timeoutMs")).toInt(s.timeoutMs);
    s.inlineShortcut = obj.value(QStringLiteral("inlineShortcut")).toString(s.inlineShortcut);
    s.autoInline = obj.value("autoInline").toBool(s.autoInline);
    s.inlineDelayMs = obj.value("inlineDelayMs").toInt(s.inlineDelayMs);
    s.inlineConfidence = obj.value("inlineConfidence").toDouble(s.inlineConfidence);
    s.inlineSkip = obj.value("inlineSkip").toString(s.inlineSkip);
    s.inlineSuffixes = obj.value("inlineSuffixes").toString(s.inlineSuffixes);
    s.automaticEndpoint = obj.value("automaticEndpoint").toString(s.automaticEndpoint);
    s.automaticModel = obj.value("automaticModel").toString();
    s.automaticBefore = obj.value("automaticBefore").toInt(s.automaticBefore);
    s.automaticAfter = obj.value("automaticAfter").toInt(s.automaticAfter);
    s.inlineContextAuthorized = obj.value(QStringLiteral("inlineContextAuthorized")).toBool(false);
    s.inlineContextBeforeChars = obj.value(QStringLiteral("inlineContextBeforeChars")).toInt(400);
    s.inlineContextAfterChars = obj.value(QStringLiteral("inlineContextAfterChars")).toInt(200);
    s.inlineAuthorizedEndpoint = obj.value(QStringLiteral("inlineAuthorizedEndpoint")).toString();
    s.inlineAuthorizedModel = obj.value("inlineAuthorizedModel").toString();
    s.inlineAuthorizedBeforeChars = obj.value(QStringLiteral("inlineAuthorizedBeforeChars")).toInt(0);
    s.inlineAuthorizedAfterChars = obj.value(QStringLiteral("inlineAuthorizedAfterChars")).toInt(0);
    s.alwaysPreviewBeforeSend = obj.value(QStringLiteral("alwaysPreviewBeforeSend")).toBool(false);

    s.timeoutMs = qBound(1000, s.timeoutMs, 300000);
    s.inlineDelayMs = qBound(100, s.inlineDelayMs, 10000);
    s.inlineConfidence = qBound(0.0, s.inlineConfidence, 1.0);
    for (auto* value : {&s.automaticBefore, &s.inlineContextBeforeChars, &s.inlineAuthorizedBeforeChars})
        *value = qBound(0, *value, 4000);
    for (auto* value : {&s.automaticAfter, &s.inlineContextAfterChars, &s.inlineAuthorizedAfterChars})
        *value = qBound(0, *value, 2000);
    s.automaticEndpoint = AiSettings::normalizeEndpointKey(s.automaticEndpoint);
    s.inlineAuthorizedEndpoint = AiSettings::normalizeEndpointKey(s.inlineAuthorizedEndpoint);
    const QString normActive = AiSettings::normalizeEndpointKey(s.endpointUrl);
    if (normActive.isEmpty()) {
        s.enabled = false;
        s.endpointUrl.clear();
        s.revokeInlineContextAuthorization();
    }
    if (s.model.trimmed().isEmpty()) s.enabled = false;
    if (!s.isInlineContextAuthorizationValid()) s.revokeInlineContextAuthorization();
    if (s.model.trimmed() != s.automaticModel) s.autoInline = false;
    {
        // 不支持解密的设备也需原样保留密文，避免保存其他偏好时丢失。
        const QJsonObject encMap = obj.value(QStringLiteral("endpointApiKeysProtected")).toObject();
        for (auto it = encMap.constBegin(); it != encMap.constEnd(); ++it) {
            const QString epKey = AiSettings::normalizeEndpointKey(it.key());
            const QString enc = it.value().toString();
            if (!epKey.isEmpty() && !enc.isEmpty()) {
                const QString plain = CredentialProtector::isSupported()
                    ? CredentialProtector::unprotectFromBase64(enc, epKey) : QString();
                if (!plain.isEmpty()) {
                    s.endpointApiKeys.insert(epKey, plain);
                } else {
                    s.unavailableKeyEndpoints.append(epKey);
                    s.unavailableProtectedKeys.insert(epKey, enc);
                }
            }
        }
        // 旧密文没有可验证的端点绑定，不能自动用于当前服务。
    }

    s.apiKey = s.endpointApiKeys.value(normActive);
    s.apiKeyBoundEndpoint = normActive;
    s.persistApiKeyEncrypted = obj.value(QStringLiteral("persistApiKeyEncrypted"))
                                   .toBool(!s.endpointApiKeys.isEmpty() || !s.unavailableProtectedKeys.isEmpty());
    return s;
}

bool AiSettingsStore::save(const AiSettings& s, const QString& overridePath) {
    const QString path = overridePath.isEmpty() ? configFilePath() : overridePath;

    if ((s.enabled && s.model.trimmed().isEmpty()) ||
        ((!s.endpointUrl.trimmed().isEmpty() || s.enabled) && AiSettings::normalizeEndpointKey(s.endpointUrl).isEmpty()))
        return false;
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), s.enabled);
    obj.insert(QStringLiteral("providerId"), s.providerId);
    obj.insert(QStringLiteral("endpointUrl"), s.endpointUrl);
    obj.insert(QStringLiteral("model"), s.model);
    obj.insert(QStringLiteral("timeoutMs"), s.timeoutMs);
    obj.insert(QStringLiteral("inlineShortcut"), s.inlineShortcut);
    obj.insert("autoInline",s.autoInline);
    obj.insert("inlineDelayMs",s.inlineDelayMs);
    obj.insert("inlineConfidence",s.inlineConfidence);
    obj.insert("inlineSkip",s.inlineSkip);
    obj.insert("inlineSuffixes",s.inlineSuffixes);
    obj.insert("automaticEndpoint",AiSettings::normalizeEndpointKey(s.automaticEndpoint));
    obj.insert("automaticModel",s.automaticModel);
    obj.insert("automaticBefore",s.automaticBefore);
    obj.insert("automaticAfter",s.automaticAfter);
    obj.insert(QStringLiteral("inlineContextAuthorized"), s.inlineContextAuthorized);
    obj.insert(QStringLiteral("inlineContextBeforeChars"), s.inlineContextBeforeChars);
    obj.insert(QStringLiteral("inlineContextAfterChars"), s.inlineContextAfterChars);
    obj.insert(QStringLiteral("inlineAuthorizedEndpoint"), AiSettings::normalizeEndpointKey(s.inlineAuthorizedEndpoint));
    obj.insert("inlineAuthorizedModel", s.inlineAuthorizedModel);
    obj.insert(QStringLiteral("inlineAuthorizedBeforeChars"), s.inlineAuthorizedBeforeChars);
    obj.insert(QStringLiteral("inlineAuthorizedAfterChars"), s.inlineAuthorizedAfterChars);
    obj.insert(QStringLiteral("alwaysPreviewBeforeSend"), s.alwaysPreviewBeforeSend);
    obj.insert(QStringLiteral("persistApiKeyEncrypted"), s.persistApiKeyEncrypted);

    if (s.persistApiKeyEncrypted) {
        QMap<QString, QString> mergedKeys = s.endpointApiKeys;
        const QString normActive = AiSettings::normalizeEndpointKey(s.endpointUrl);
        if (!normActive.isEmpty() &&
            (s.apiKeyBoundEndpoint.isEmpty() || AiSettings::normalizeEndpointKey(s.apiKeyBoundEndpoint) == normActive)) {
            if (s.apiKey.trimmed().isEmpty()) {
                mergedKeys.remove(normActive);
            } else {
                mergedKeys.insert(normActive, s.apiKey.trimmed());
            }
        }

        QJsonObject encMap;
        for (auto it = s.unavailableProtectedKeys.cbegin(); it != s.unavailableProtectedKeys.cend(); ++it)
            encMap.insert(it.key(), it.value());
        for (auto it = mergedKeys.constBegin(); it != mergedKeys.constEnd(); ++it) {
            if (it.key().isEmpty() || it.value().isEmpty()) continue;
            // 不支持加密保存的平台允许仅内存持有本次会话密钥，不阻断保存其他配置及已保留的密文。
            if (!CredentialProtector::isSupported()) continue;
            const QString endpoint = AiSettings::normalizeEndpointKey(it.key());
            if (endpoint.isEmpty()) return false;
            const QString protectedKey = CredentialProtector::protectToBase64(it.value(), endpoint);
            if (protectedKey.isEmpty()) return false;
            encMap.insert(endpoint, protectedKey);
        }
        if (!encMap.isEmpty()) {
            obj.insert(QStringLiteral("endpointApiKeysProtected"), encMap);
        }
    }

    return JsonConfigStore::writeObject(path, obj);
}

} // namespace litetext
