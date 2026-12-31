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
                                   std::shared_ptr<const IAiProvider> provider,
                                   NetworkManagerGetter namGetter,
                                   QObject* parent)
    : QObject(parent),
      m_requestId(requestId),
      m_snapshot(std::move(snapshot)),
      m_settings(std::move(settings)),
      m_expectStream(stream),
      m_provider(std::move(provider)),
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
    if (m_started) return false;
    m_started = true;
    QPointer<AiRequestSession> self(this);

    if (!m_settings.enabled) {
        emit failed(m_requestId, AiErrorKind::Disabled,
                    QStringLiteral("AI 功能当前已关闭，未发送任何请求。"), {});
        if (self) emit completed();
        return false;
    }

    const QString snapUrl = m_snapshot.endpointUrl.trimmed();
    const QString settingsUrl = m_settings.endpointUrl.trimmed();
    if (!m_snapshot.validationError.isEmpty() || AiSettings::normalizeEndpointKey(snapUrl).isEmpty()) {
        emit failed(m_requestId, AiErrorKind::InvalidResponse, m_snapshot.validationError.isEmpty()
                    ? QStringLiteral("服务地址无效，请检查地址、主机和用户信息。") : m_snapshot.validationError, {});
        if (self) emit completed();
        return false;
    }

    // Hard transport invariant: refuse to pair an old snapshot endpoint with different service credentials
    if (AiSettings::normalizeEndpointKey(snapUrl) != AiSettings::normalizeEndpointKey(settingsUrl)) {
        emit failed(m_requestId, AiErrorKind::EndpointMismatch,
                    QStringLiteral("当前 AI 服务地址已变更，为防止 API Key 错发至旧服务地址，已阻止本次请求，请重新发起请求。"),
                    {});
        if (self) emit completed();
        return false;
    }

    if (!AiSettings::validApiKey(m_settings.apiKeyForEndpoint(snapUrl))) {
        emit failed(m_requestId, AiErrorKind::InvalidApiKey, tr("API Key 中不能包含换行或空字符。"), {});
        if (self) emit completed();
        return false;
    }
    if (m_snapshot.kind == AiRequestKind::InlineCompletion &&
        (!m_settings.isInlineContextAuthorizationValid() ||
         m_snapshot.model.trimmed() != m_settings.model.trimmed() ||
         !m_snapshot.authorizedExtras.testFlag(ExtraField::CursorContext) ||
         m_snapshot.cursorContextBeforeChars > m_settings.inlineContextBeforeChars ||
         m_snapshot.cursorContextAfterChars > m_settings.inlineContextAfterChars)) {
        emit failed(m_requestId, AiErrorKind::EndpointMismatch, tr("服务、模型或上下文范围未获授权。"), {});
        if (self) emit completed();
        return false;
    }

    if (!m_provider || !m_namGetter) {
        emit failed(m_requestId, AiErrorKind::InvalidResponse,
                    QStringLiteral("AI 协议适配器未初始化。"), {});
        if (self) emit completed();
        return false;
    }

    QNetworkAccessManager* nam = m_namGetter();
    if (!nam) {
        emit failed(m_requestId, AiErrorKind::NetworkError,
                    QStringLiteral("网络模块初始化失败。"), {});
        if (self) emit completed();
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
    m_reply->setReadBufferSize(256 * 1024);

    connect(m_reply, &QNetworkReply::readyRead, this, &AiRequestSession::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &AiRequestSession::onReplyFinished);

    const int timeoutMs = m_settings.timeoutMs > 0 ? m_settings.timeoutMs : 30000;
    m_timeoutTimer.start(timeoutMs);
    emit started(m_requestId);
    return true;
}

void AiRequestSession::cancel() {
    QPointer<AiRequestSession> self(this);
    if (!m_active) return;

    // Invalidate FIRST so any re-entrant or queued network signals immediately drop
    m_active = false;
    m_timeoutTimer.stop();
    cleanupReply();

    emit cancelled(m_requestId);
    if (self) emit completed();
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
    m_eventData.clear();
}

QString AiRequestSession::safeErrorText(QString text) const {
    const auto key = m_settings.apiKeyForEndpoint(m_snapshot.endpointUrl).trimmed();
    if (!key.isEmpty()) text.replace(key, QStringLiteral("[已隐藏]"));
    return text.left(300);
}

void AiRequestSession::onTimeout() {
    QPointer<AiRequestSession> self(this);
    if (!m_active) return;
    const QString partial = m_accumulatedText;
    m_active = false;
    cleanupReply();

    emit failed(m_requestId, AiErrorKind::Timeout,
                QStringLiteral("请求超时，原服务地址未变更，可重试。"), partial);
    if (self) emit completed();
}

namespace {
constexpr qsizetype kMaxResponseBytes = 8 * 1024 * 1024;
constexpr qsizetype kMaxTextChars = kMaxResponseBytes / sizeof(QChar);
}

void AiRequestSession::responseTooLarge() {
    QPointer<AiRequestSession> self(this);
    m_active = false;
    m_timeoutTimer.stop();
    cleanupReply();
    emit failed(m_requestId, AiErrorKind::InvalidResponse, QStringLiteral("模型响应过大，已停止接收。"), {});
    if (self) emit completed();
}

void AiRequestSession::onReadyRead() {
    if (!m_active || !m_reply || m_processing) return;
    QPointer<AiRequestSession> self(this);
    m_processing = true;
    // 使用请求发出时的总期限，服务端心跳不能让请求永久存活。
    while (m_reply && m_reply->bytesAvailable() > 0) {
        const auto chunk = m_reply->read(64 * 1024);
        if (chunk.isEmpty()) break;
        if (m_rawBuffer.size() + m_eventData.size() + chunk.size() > kMaxResponseBytes) return responseTooLarge();
        m_rawBuffer += chunk;
        if (!m_checkedBom) {
            const QByteArray bom = QByteArray::fromHex("efbbbf");
            if (m_rawBuffer.size() < 3 && bom.startsWith(m_rawBuffer)) continue;
            if (m_rawBuffer.startsWith(bom)) m_rawBuffer.remove(0, 3);
            m_checkedBom = true;
        }
        const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (m_expectStream && status >= 200 && status < 300) processSseBuffer(false);
        if (!self || !m_active) return;
        if (m_sawDoneMarker) break;
    }
    m_processing = false;
    if (m_sawDoneMarker || m_finishPending) {
        m_finishPending = false;
        onReplyFinished();
    }
}

void AiRequestSession::processSseBuffer(bool flushTail) {
    QPointer<AiRequestSession> self(this);
    // 兼容请求流式输出却返回普通 JSON 的服务。未确定协议前不能按行消费原始响应。
    if (!m_sawSseData) {
        const auto head = QByteArrayView(m_rawBuffer).trimmed();
        if (head.isEmpty() || head.startsWith('{') || head.startsWith('[')) return;
    }
    qsizetype consumed = m_trailingCr && m_rawBuffer.startsWith('\n') ? 1 : 0;
    m_scanFrom = std::max(consumed, m_scanFrom);
    m_trailingCr = false;
    while (m_active) {
        qsizetype nl = m_scanFrom;
        while (nl < m_rawBuffer.size() && m_rawBuffer.at(nl) != '\n' && m_rawBuffer.at(nl) != '\r') ++nl;
        if (nl == m_rawBuffer.size() && (!flushTail || (nl == consumed && m_eventData.isEmpty()))) break;
        const auto line = QByteArrayView(m_rawBuffer).sliced(consumed, nl - consumed);
        consumed = nl;
        if (consumed < m_rawBuffer.size()) {
            if (m_rawBuffer.at(consumed++) == '\r') {
                if (consumed == m_rawBuffer.size()) m_trailingCr = true;
                else if (m_rawBuffer.at(consumed) == '\n') ++consumed;
            }
        }
        m_scanFrom = consumed;
        if (line.startsWith(':') || line.startsWith("event:") ||
            line.startsWith("id:") || line.startsWith("retry:")) continue;
        // 同一事件的多个 data 字段用换行连接，直到空行才解析完整载荷。
        if (line.startsWith("data:") || line == "data") {
            auto value = line.sliced(std::min<qsizetype>(5, line.size()));
            if (value.startsWith(' ')) value = value.sliced(1);
            if (!m_eventData.isEmpty()) m_eventData += '\n';
            m_eventData.append(value.data(), value.size());
            m_sawSseData = true;
            continue;
        }
        const bool eventEnd = line.isEmpty();
        if (eventEnd && m_eventData.isEmpty()) continue;
        const QByteArray data = std::move(m_eventData).trimmed();
        m_eventData.clear();
        if (eventEnd && data.isEmpty()) continue;
        m_sawSseData = true;
        AiStreamChunk parsed;
        const bool valid = eventEnd && !m_sawDoneMarker && m_provider->parseSseDataPayload(data, parsed);
        if (!valid || !parsed.errorMessage.isEmpty()) {
            const QString reason = valid
                ? QStringLiteral("模型服务返回错误：%1").arg(safeErrorText(parsed.errorMessage))
                : QStringLiteral("流式回复格式损坏，已停止生成，不能将不完整的内容写入正文。");
            m_active = false;
            m_timeoutTimer.stop();
            cleanupReply();
            emit failed(m_requestId, valid ? AiErrorKind::HttpError : AiErrorKind::InvalidResponse,
                        reason, m_accumulatedText);
            if (self) emit completed();
            return;
        }
        collectConfidence(data);
        if (parsed.isDoneMarker) {
            m_sawDoneMarker = true;
            m_rawBuffer.clear();
            m_scanFrom = 0;
            return;
        }
        if (!parsed.finishReason.isEmpty()) {
            m_finishReason = parsed.finishReason;
        }
        if (!parsed.deltaText.isEmpty()) {
            if (m_accumulatedText.size() + parsed.deltaText.size() > kMaxTextChars) return responseTooLarge();
            m_accumulatedText += parsed.deltaText;
            emit deltaReceived(m_requestId, parsed.deltaText);
            if (!self || !m_active) return;
        }
    }
    if (consumed) m_rawBuffer.remove(0, consumed);
    m_scanFrom = m_rawBuffer.size();
}

void AiRequestSession::onReplyFinished() {
    QPointer<AiRequestSession> self(this);
    if (!m_active || !m_reply) return;

    if (m_processing) {
        m_finishPending = true;
        return;
    }
    // 协议终止标记已完整到达时不再等待 HTTP 关闭，仍执行截断和空正文校验。
    if (!m_sawDoneMarker) onReadyRead();
    if (!self || !m_active || !m_reply) return;
    m_timeoutTimer.stop();
    const int httpStatus = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = m_reply->error();
    const QString netErrStr = safeErrorText(m_reply->errorString());
    const QByteArray remainingRaw = m_rawBuffer;

    if (!m_sawDoneMarker && (netErr == QNetworkReply::NoError || netErr == QNetworkReply::RemoteHostClosedError)
        && m_expectStream && httpStatus >= 200 && httpStatus < 300) {
        m_processing = true;
        processSseBuffer(true);
        if (!self || !m_active) {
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
        if (self) emit completed();
        return;
    }

    if (httpStatus == 401 || httpStatus == 403) {
        emit failed(m_requestId, AiErrorKind::InvalidApiKey,
                    QStringLiteral("模型服务鉴权失败（HTTP %1），请检查 API Key。").arg(httpStatus),
                    fullText);
        if (self) emit completed();
        return;
    }
    if (httpStatus >= 400) {
        // 服务端错误页可能回显请求头、密钥或部分正文。
        emit failed(m_requestId, AiErrorKind::HttpError,
                    QStringLiteral("模型服务返回错误（HTTP %1）").arg(httpStatus),
                    fullText);
        if (self) emit completed();
        return;
    }
    if (netErr != QNetworkReply::NoError && !(netErr == QNetworkReply::RemoteHostClosedError && m_sawDoneMarker)) {
        const AiErrorKind kind = m_sawSseData ? AiErrorKind::TruncatedResponse : AiErrorKind::NetworkError;
        emit failed(m_requestId, kind,
                    m_sawSseData
                        ? QStringLiteral("连接中断，回复可能被截断（未自动写入正文）：%1").arg(netErrStr)
                        : QStringLiteral("无法连接模型服务（未切换原服务地址）：%1").arg(netErrStr),
                    fullText);
        if (self) emit completed();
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
                            .arg(safeErrorText(m_finishReason)),
                        fullText);
            if (self) emit completed();
            return;
        }
        if (!m_sawDoneMarker && m_finishReason.isEmpty()) {
            emit failed(m_requestId, AiErrorKind::TruncatedResponse,
                        QStringLiteral("流式回复中途截断（未收到结束标记），半段结果未自动写入。"),
                        fullText);
            if (self) emit completed();
            return;
        }
        if (fullText.trimmed().isEmpty()) {
            emit failed(m_requestId, AiErrorKind::InvalidResponse,
                        QStringLiteral("模型服务未返回有效正文（空回复），禁止覆盖或删除原文。"),
                        {});
            if (self) emit completed();
            return;
        }
        emit finished(m_requestId, fullText);
        if (self) emit completed();
        return;
    }

    QString nonStreamText;
    QString nonStreamFinishReason;
    QString nonStreamError;
    collectConfidence(remainingRaw);
    if (m_provider->parseNonStreamBody(remainingRaw, nonStreamText, &nonStreamFinishReason, &nonStreamError)) {
        if (nonStreamText.size() > kMaxTextChars) return responseTooLarge();
        if (!nonStreamText.trimmed().isEmpty()) {
            emit deltaReceived(m_requestId, nonStreamText);
            if (!self) return;
        }
        if (isTruncatedReason(nonStreamFinishReason)) {
            emit failed(m_requestId, AiErrorKind::TruncatedResponse,
                        QStringLiteral("模型回复被截断（finish_reason=%1），半段结果未标记为完成，禁止直接替换原文。")
                            .arg(safeErrorText(nonStreamFinishReason)),
                        nonStreamText);
            if (self) emit completed();
            return;
        }
        if (nonStreamText.trimmed().isEmpty()) {
            emit failed(m_requestId, AiErrorKind::InvalidResponse,
                        QStringLiteral("模型服务未返回有效正文（空回复），禁止覆盖或删除原文。"),
                        {});
            if (self) emit completed();
            return;
        }
        emit finished(m_requestId, nonStreamText);
        if (self) emit completed();
        return;
    }

    if (!nonStreamError.isEmpty()) {
        emit failed(m_requestId, AiErrorKind::HttpError,
                    QStringLiteral("模型服务返回错误：%1").arg(safeErrorText(nonStreamError)),
                    fullText);
        if (self) emit completed();
        return;
    }

    emit failed(m_requestId, AiErrorKind::InvalidResponse,
                QStringLiteral("无法解析模型服务返回的数据格式。"), fullText);
    if (self) emit completed();
}

} // namespace litetext
