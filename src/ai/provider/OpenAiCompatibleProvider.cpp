#include "OpenAiCompatibleProvider.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

namespace litetext {

namespace {

QString extractErrorMessage(const QJsonObject& root) {
    if (!root.contains(QStringLiteral("error"))) return {};
    const QJsonValue errVal = root.value(QStringLiteral("error"));
    if (errVal.isNull() || errVal.isUndefined()) return {};
    if (errVal.isString()) {
        const QString s = errVal.toString().trimmed();
        return s.isEmpty() ? QStringLiteral("未知服务端错误") : s;
    }
    if (errVal.isObject()) {
        const QJsonObject errObj = errVal.toObject();
        const QString msg = errObj.value(QStringLiteral("message")).toString().trimmed();
        if (!msg.isEmpty()) return msg;
        const QString type = errObj.value(QStringLiteral("type")).toString().trimmed();
        const QString code = errObj.value(QStringLiteral("code")).toVariant().toString().trimmed();
        if (!type.isEmpty() || !code.isEmpty()) {
            return QStringLiteral("%1%2").arg(type, code.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(code));
        }
        return QString::fromUtf8(QJsonDocument(errObj).toJson(QJsonDocument::Compact)).left(200);
    }
    return QStringLiteral("服务端返回错误载荷");
}

} // namespace

QNetworkRequest OpenAiCompatibleProvider::buildNetworkRequest(const AiRequestSnapshot& snapshot,
                                                              const AiSettings& settings,
                                                              bool stream) const {
    const QString snapUrl = snapshot.endpointUrl.trimmed();
    const QString normSnap = AiSettings::normalizeEndpointKey(snapUrl);
    const QString normSettings = AiSettings::normalizeEndpointKey(settings.endpointUrl);
    QNetworkRequest req{QUrl(snapUrl)};
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Accept", stream ? "text/event-stream, application/json" : "application/json");
    // Defense-in-depth: attach ONLY the key explicitly bound to this exact normalized endpoint
    if (!normSnap.isEmpty() && normSnap == normSettings) {
        const QString key = settings.apiKeyForEndpoint(snapUrl);
        if (!key.trimmed().isEmpty() && AiSettings::validApiKey(key)) {
            req.setRawHeader("Authorization", QByteArray("Bearer ") + key.trimmed().toUtf8());
        }
    }
    return req;
}

QByteArray OpenAiCompatibleProvider::serializeRequestBody(const AiRequestSnapshot& snapshot, bool stream) const {
    QJsonObject root;
    root.insert(QStringLiteral("model"), snapshot.model);
    root.insert(QStringLiteral("stream"), stream);
    if (snapshot.webSearch) root.insert("web_search_options", QJsonObject{});
    if (snapshot.temperature>=0) root.insert("temperature",snapshot.temperature);
    if (snapshot.confidenceThreshold>0) root.insert("logprobs",true);

    QJsonArray msgArr;
    for (const auto& m : snapshot.messages) {
        QJsonObject mo;
        mo.insert(QStringLiteral("role"), m.role);
        if (!snapshot.attachmentName.isEmpty() && &m == &snapshot.messages.constLast() && m.role == "user") {
            const auto data = QString::fromLatin1("data:text/plain;base64," + snapshot.attachmentUtf8.toBase64());
            QJsonObject file{{"filename", snapshot.attachmentName}, {"file_data", data}};
            mo.insert("content", QJsonArray{QJsonObject{{"type", "text"}, {"text", m.content}},
                                            QJsonObject{{"type", "file"}, {"file", file}}});
        } else {
            mo.insert(QStringLiteral("content"), m.content);
        }
        msgArr.append(mo);
    }
    root.insert(QStringLiteral("messages"), msgArr);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool OpenAiCompatibleProvider::parseSseDataPayload(const QByteArray& dataPayload, AiStreamChunk& outChunk) const {
    outChunk = AiStreamChunk{};
    if (dataPayload.isEmpty()) return false;
    if (dataPayload == "[DONE]") {
        outChunk.isDoneMarker = true;
        return true;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(dataPayload, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;

    const QJsonObject root = doc.object();
    const QString apiErr = extractErrorMessage(root);
    if (!apiErr.isEmpty()) {
        outChunk.errorMessage = apiErr;
        return true;
    }

    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    // 用量统计帧没有正文，不能把其他损坏的帧也当作可忽略的统计帧。
    if (choices.isEmpty()) {
        return root.value(QStringLiteral("choices")).isArray() &&
               (root.value("usage").isObject() || root.value("prompt_filter_results").isArray() ||
                root.value("prompt_annotations").isArray());
    }
    if (!choices.first().isObject()) return false;
    const QJsonObject choice0 = choices.first().toObject();
    const QJsonValue fr = choice0.value(QStringLiteral("finish_reason"));
    if (!fr.isNull() && !fr.isUndefined()) {
        if (!fr.isString()) return false;
        outChunk.finishReason = fr.toString().trimmed();
    }

    const auto delta = choice0.value(QStringLiteral("delta"));
    if (!delta.isObject() && (outChunk.finishReason.isEmpty() || (!delta.isNull() && !delta.isUndefined()))) return false;
    const auto content = delta.toObject().value(QStringLiteral("content"));
    if (!content.isString() && !content.isNull() && !content.isUndefined()) return false;
    if (content.toString().contains(QChar::Null)) return false;
    outChunk.deltaText = content.toString();
    return true;
}

bool OpenAiCompatibleProvider::parseNonStreamBody(const QByteArray& rawBody,
                                                  QString& outFullText,
                                                  QString* outFinishReason,
                                                  QString* outErrorMessage) const {
    if (outErrorMessage) outErrorMessage->clear();
    QJsonParseError jerr{};
    const QJsonDocument doc = QJsonDocument::fromJson(rawBody, &jerr);
    if (jerr.error != QJsonParseError::NoError || !doc.isObject()) return false;

    const QJsonObject root = doc.object();
    const QString apiErr = extractErrorMessage(root);
    if (!apiErr.isEmpty()) {
        if (outErrorMessage) *outErrorMessage = apiErr;
        return false;
    }

    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty()) return false;

    const QJsonObject choice0 = choices.first().toObject();
    const auto reason = choice0.value("finish_reason");
    const auto content = choice0.value("message").toObject().value("content");
    if (!reason.isString() || reason.toString().trimmed().isEmpty() || !content.isString() ||
        content.toString().contains(QChar::Null)) return false;
    if (outFinishReason) *outFinishReason = reason.toString().trimmed();
    outFullText = content.toString();
    return true;
}

} // namespace litetext
