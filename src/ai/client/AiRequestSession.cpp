#include "AiRequestSession.h"
#include "ai/provider/IAiProvider.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>

namespace litetext {

void AiRequestSession::collectConfidence(const QByteArray& json) {
    if (m_snapshot.confidenceThreshold<=0) return;
    const auto choices=QJsonDocument::fromJson(json).object().value("choices").toArray();
    if (choices.isEmpty()) return;
    const auto tokens=choices.first().toObject().value("logprobs").toObject().value("content").toArray();
    for (const auto& item:tokens) {
        auto score=item.toObject().value("logprob");
        if (score.isDouble() && score.toDouble()<=0) {
            m_logSum+=score.toDouble();
            ++m_tokenCount;
        }
    }
}

bool AiRequestSession::confidenceAccepted() const {
    return m_snapshot.confidenceThreshold<=0 ||
        (m_tokenCount>0 && std::exp(m_logSum/m_tokenCount)>=m_snapshot.confidenceThreshold);
}

AiRequestSession::AiRequestSession(uint64_t requestId,
                                   AiRequestSnapshot snapshot,
                                   AiSettings settings,
                                   bool stream,
                                   const IAiProvider* provider,
                                   NetworkManagerGetter namGetter,
                                   QObject* parent)
    : QObject(parent),
      m_requestId(requestId),
      m_snapshot(std::move(snapshot)),
      m_settings(std::move(settings)),
      m_expectStream(stream),
      m_provider(provider),
      m_namGetter(std::move(namGetter)) {
    m_timeoutTimer.setSingleShot(true);
    connect(&m_timeoutTimer, &QTimer::timeout, this, &AiRequestSession::onTimeout);
}

AiRequestSession::~AiRequestSession() {
    if (m_active) {
        m_active = false;
        m_timeoutTimer.stop();
        cleanupReply();
    }
}

bool AiRequestSession::start() {
    if (m_active) return false;

    if (!m_settings.enabled) {
        emit failed(m_requestId, AiErrorKind::Disabled,
                    QStringLiteral("AI 功能当前已关闭，未发送任何请求。"), {});
        emit completed();
        return false;
    }

    const QString snapUrl = m_snapshot.endpointUrl.trimmed();
    const QString settingsUrl = m_settings.endpointUrl.trimmed();
    const QUrl url(snapUrl);
    if (!url.isValid() || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) {
        emit failed(m_requestId, AiErrorKind::NetworkError,
                    QStringLiteral("服务地址无效：%1").arg(m_snapshot.endpointUrl), {});
        emit completed();
        return false;
    }

    // Hard transport invariant: refuse to pair an old snapshot endpoint with different service credentials
    if (AiSettings::normalizeEndpointKey(snapUrl) != AiSettings::normalizeEndpointKey(settingsUrl)) {
        emit failed(m_requestId, AiErrorKind::EndpointMismatch,
                    QStringLiteral("当前 AI 服务地址已变更，为防止 API Key 错发至旧服务地址，已阻止本次请求，请重新发起请求。"),
                    {});
        emit completed();
        return false;
    }

    if (!m_provider || !m_namGetter) {
        emit failed(m_requestId, AiErrorKind::InvalidResponse,
                    QStringLiteral("AI 协议适配器未初始化。"), {});
        emit completed();
        return false;
    }

    QNetworkAccessManager* nam = m_namGetter();
    if (!nam) {
        emit failed(m_requestId, AiErrorKind::NetworkError,
                    QStringLiteral("网络模块初始化失败。"), {});
        emit completed();
        return false;
    }

    m_active = true;
    m_sawSseData = false;
    m_sawDoneMarker = false;
    m_finishReason.clear();
    m_rawBuffer.clear();
    m_accumulatedText.clear();

    QNetworkRequest req = m_provider->buildNetworkRequest(m_snapshot, m_settings, m_expectStream);
    // 只允许向用户确认的地址发送。即使是同一主机的不同端口，也不得转发凭据和正文。
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    const QByteArray payload = m_provider->serializeRequestBody(m_snapshot, m_expectStream);
    m_reply = nam->post(req, payload);

    connect(m_reply, &QNetworkReply::readyRead, this, &AiRequestSession::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &AiRequestSession::onReplyFinished);

    const int timeoutMs = m_settings.timeoutMs > 0 ? m_settings.timeoutMs : 30000;
    m_timeoutTimer.start(timeoutMs);
    emit started(m_requestId);
    return true;
}

void AiRequestSession::cancel() {
    if (!m_active) return;

    // Invalidate FIRST so any re-entrant or queued network signals immediately drop
    m_active = false;
    m_timeoutTimer.stop();
    cleanupReply();

    emit cancelled(m_requestId);
    emit completed();
}

void AiRequestSession::cleanupReply() {
    if (m_reply) {
        QNetworkReply* reply = m_reply.data();
        m_reply.clear();
        reply->disconnect(this);
        if (reply->isRunning()) {
            reply->abort();
        }
        reply->deleteLater();
    }
    m_rawBuffer.clear();
}

void AiRequestSession::onTimeout() {
    if (!m_active) return;
    const QString partial = m_accumulatedText;
    m_active = false;
    cleanupReply();

    emit failed(m_requestId, AiErrorKind::Timeout,
                QStringLiteral("请求超时，原服务地址未变更，可重试。"), partial);
    emit completed();
}

void AiRequestSession::onReadyRead() {
    if (!m_active || !m_reply) return;

    const QByteArray chunk = m_reply->readAll();
    if (chunk.isEmpty()) return;

    // Reset inactivity timeout while streaming arrives
    if (m_timeoutTimer.isActive()) {
        m_timeoutTimer.start();
    }

    m_rawBuffer.append(chunk);
    const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (m_expectStream && status >= 200 && status < 300) {
        processSseBuffer(false);
    }
}

void AiRequestSession::processSseBuffer(bool flushTail) {
    // 兼容请求流式输出却返回普通 JSON 的服务。未确定协议前不能按行消费原始响应。
    if (!m_sawSseData) {
        const auto head = QByteArrayView(m_rawBuffer).trimmed();
        if (head.isEmpty() || head.startsWith('{') || head.startsWith('[')) return;
    }
    while (m_active) {
        int nl = m_rawBuffer.indexOf('\n');
        if (nl < 0) {
            if (!flushTail || m_rawBuffer.isEmpty()) break;
            nl = m_rawBuffer.size();
        }

        QByteArray line = m_rawBuffer.left(nl);
        m_rawBuffer.remove(0, nl < m_rawBuffer.size() ? nl + 1 : nl);
        if (line.endsWith('\r')) line.chop(1);

        if (line.isEmpty() || line.startsWith(':') || line.startsWith("event:") ||
            line.startsWith("id:") || line.startsWith("retry:")) continue;
        const bool isData = line.startsWith("data:");
        const QByteArray data = line.mid(5).trimmed();
        if (isData && data.isEmpty()) continue;
        m_sawSseData = true;
        AiStreamChunk parsed;
        const bool valid = isData && !m_sawDoneMarker && m_provider->parseSseDataPayload(data, parsed);
        if (!valid || !parsed.errorMessage.isEmpty()) {
            const QString reason = valid
                ? QStringLiteral("模型服务返回错误：%1").arg(parsed.errorMessage)
                : QStringLiteral("流式回复格式损坏，已停止生成，不能将不完整的内容写入正文。");
            m_active = false;
            m_timeoutTimer.stop();
            cleanupReply();
            emit failed(m_requestId, valid ? AiErrorKind::HttpError : AiErrorKind::InvalidResponse,
                        reason, m_accumulatedText);
            emit completed();
            return;
        }
        collectConfidence(data);
        if (parsed.isDoneMarker) {
            m_sawDoneMarker = true;
            continue;
        }
        if (!parsed.finishReason.isEmpty()) {
            m_finishReason = parsed.finishReason;
        }
        if (!parsed.deltaText.isEmpty()) {
            m_accumulatedText += parsed.deltaText;
            if (m_active) {
                emit deltaReceived(m_requestId, parsed.deltaText);
            }
        }
    }
}

void AiRequestSession::onReplyFinished() {
    if (!m_active || !m_reply) return;

    m_timeoutTimer.stop();
    const QByteArray tail = m_reply->readAll();
    if (!tail.isEmpty()) {
        m_rawBuffer.append(tail);
    }

    const int httpStatus = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = m_reply->error();
    const QString netErrStr = m_reply->errorString();
    const QByteArray remainingRaw = m_rawBuffer;

    if (m_expectStream && httpStatus >= 200 && httpStatus < 300) {
        processSseBuffer(true);
        if (!m_active) {
            // Inline SSE error already emitted terminal failure & cleaned up
            return;
        }
    }

    const QString fullText = m_accumulatedText;
    m_active = false;
    cleanupReply();

    if (httpStatus >= 300 && httpStatus < 400) {
        emit failed(m_requestId, AiErrorKind::EndpointMismatch,
                    QStringLiteral("已阻止模型服务重定向（HTTP %1）。请核对并配置最终服务地址。").arg(httpStatus), {});
        emit completed();
        return;
    }

    if (httpStatus == 401 || httpStatus == 403) {
        emit failed(m_requestId, AiErrorKind::InvalidApiKey,
                    QStringLiteral("模型服务鉴权失败（HTTP %1），请检查 API Key。").arg(httpStatus),
                    fullText);
        emit completed();
        return;
    }
    if (httpStatus >= 400) {
        const QString detail = QString::fromUtf8(remainingRaw).left(300).trimmed();
        emit failed(m_requestId, AiErrorKind::HttpError,
                    QStringLiteral("模型服务返回错误（HTTP %1）%2")
                        .arg(httpStatus)
                        .arg(detail.isEmpty() ? QString() : QStringLiteral("：") + detail),
                    fullText);
        emit completed();
        return;
    }
    if (netErr != QNetworkReply::NoError) {
        const AiErrorKind kind = m_sawSseData ? AiErrorKind::TruncatedResponse : AiErrorKind::NetworkError;
        emit failed(m_requestId, kind,
                    m_sawSseData
                        ? QStringLiteral("连接中断，回复可能被截断（未自动写入正文）：%1").arg(netErrStr)
                        : QStringLiteral("无法连接模型服务（未切换原服务地址）：%1").arg(netErrStr),
                    fullText);
        emit completed();
        return;
    }

    auto isTruncatedReason = [](const QString& reason) -> bool {
        if (reason.isEmpty()) return false;
        const QString r = reason.toLower();
        return r != QStringLiteral("stop") &&
               r != QStringLiteral("end_turn") &&
               r != QStringLiteral("tool_calls");
    };

    if (m_sawSseData) {
        if (isTruncatedReason(m_finishReason)) {
            emit failed(m_requestId, AiErrorKind::TruncatedResponse,
                        QStringLiteral("模型回复被截断（finish_reason=%1），半段结果未标记为完成，禁止直接替换原文。")
                            .arg(m_finishReason),
                        fullText);
            emit completed();
            return;
        }
        if (!m_sawDoneMarker && m_finishReason.isEmpty()) {
            emit failed(m_requestId, AiErrorKind::TruncatedResponse,
                        QStringLiteral("流式回复中途截断（未收到结束标记），半段结果未自动写入。"),
                        fullText);
            emit completed();
            return;
        }
        if (fullText.trimmed().isEmpty()) {
            emit failed(m_requestId, AiErrorKind::InvalidResponse,
                        QStringLiteral("模型服务未返回有效正文（空回复），禁止覆盖或删除原文。"),
                        {});
            emit completed();
            return;
        }
        emit finished(m_requestId, fullText);
        emit completed();
        return;
    }

    QString nonStreamText;
    QString nonStreamFinishReason;
    QString nonStreamError;
    collectConfidence(remainingRaw);
    if (m_provider->parseNonStreamBody(remainingRaw, nonStreamText, &nonStreamFinishReason, &nonStreamError)) {
        if (!nonStreamText.trimmed().isEmpty()) {
            emit deltaReceived(m_requestId, nonStreamText);
        }
        if (isTruncatedReason(nonStreamFinishReason)) {
            emit failed(m_requestId, AiErrorKind::TruncatedResponse,
                        QStringLiteral("模型回复被截断（finish_reason=%1），半段结果未标记为完成，禁止直接替换原文。")
                            .arg(nonStreamFinishReason),
                        nonStreamText);
            emit completed();
            return;
        }
        if (nonStreamText.trimmed().isEmpty()) {
            emit failed(m_requestId, AiErrorKind::InvalidResponse,
                        QStringLiteral("模型服务未返回有效正文（空回复），禁止覆盖或删除原文。"),
                        {});
            emit completed();
            return;
        }
        emit finished(m_requestId, nonStreamText);
        emit completed();
        return;
    }

    if (!nonStreamError.isEmpty()) {
        emit failed(m_requestId, AiErrorKind::HttpError,
                    QStringLiteral("模型服务返回错误：%1").arg(nonStreamError),
                    fullText);
        emit completed();
        return;
    }

    emit failed(m_requestId, AiErrorKind::InvalidResponse,
                QStringLiteral("无法解析模型服务返回的数据格式。"), fullText);
    emit completed();
}

} // namespace litetext
