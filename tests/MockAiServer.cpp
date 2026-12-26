#include "MockAiServer.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>

namespace litetext {

MockAiServer::MockAiServer(QObject* parent)
    : QObject(parent) {
    connect(&m_server, &QTcpServer::newConnection, this, &MockAiServer::onNewConnection);
}

MockAiServer::~MockAiServer() {
    stop();
}

bool MockAiServer::start() {
    return m_server.listen(QHostAddress::LocalHost, 0);
}

void MockAiServer::stop() {
    m_server.close();
}

QString MockAiServer::endpointUrl() const {
    return QStringLiteral("http://127.0.0.1:%1/v1/chat/completions").arg(m_server.serverPort());
}

void MockAiServer::onNewConnection() {
    while (QTcpSocket* sock = m_server.nextPendingConnection()) {
        auto* buf = new QByteArray();
        connect(sock, &QTcpSocket::disconnected, sock, [sock, buf]() {
            delete buf;
            sock->deleteLater();
        });
        connect(sock, &QTcpSocket::readyRead, this, [this, sock, buf]() {
            buf->append(sock->readAll());
            const int headerEnd = buf->indexOf("\r\n\r\n");
            if (headerEnd < 0) return;

            // Parse Content-Length to wait for full HTTP request body
            int contentLength = 0;
            const QList<QByteArray> lines = buf->left(headerEnd).split('\n');
            for (const QByteArray& rawLine : lines) {
                const QByteArray line = rawLine.trimmed();
                if (line.toLower().startsWith("content-length:")) {
                    contentLength = line.mid(15).trimmed().toInt();
                }
            }
            if (buf->size() < headerEnd + 4 + contentLength) return;

            const QByteArray fullReq = *buf;
            buf->clear();
            handleHttpRequest(sock, fullReq);
        });
    }
}

void MockAiServer::handleHttpRequest(QTcpSocket* socket, const QByteArray& rawRequest) {
    const int headerEnd = rawRequest.indexOf("\r\n\r\n");
    const QByteArray headPart = rawRequest.left(headerEnd);
    const QByteArray bodyPart = rawRequest.mid(headerEnd + 4);

    CapturedHttpRequest cap;
    const QList<QByteArray> lines = headPart.split('\n');
    if (!lines.isEmpty()) {
        const QList<QByteArray> first = lines.first().trimmed().split(' ');
        if (first.size() >= 2) {
            cap.method = QString::fromLatin1(first[0]);
            cap.path = QString::fromLatin1(first[1]);
        }
    }
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        const int colon = line.indexOf(':');
        if (colon > 0) {
            cap.headers.insert(QString::fromLatin1(line.left(colon).trimmed().toLower()),
                               QString::fromLatin1(line.mid(colon + 1).trimmed()));
        }
    }
    cap.body = bodyPart;
    m_captured.push_back(cap);
    if (!m_rawResponse.isEmpty()) {
        socket->write(m_rawResponse);
        if (!m_keepOpen) socket->disconnectFromHost();
        return;
    }

    const Mode mode = m_mode;
    const QStringList chunks = m_chunks;

    if (mode == Mode::DropImmediately) {
        socket->abort();
        return;
    }
    if (mode == Mode::HangTimeout) {
        // Intentionally hold connection open with no bytes so client timeout fires
        return;
    }
    if (mode == Mode::Unauthorized401) {
        const QByteArray resp =
            "HTTP/1.1 401 Unauthorized\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: 31\r\n"
            "Connection: close\r\n\r\n"
            "{\"error\":\"Invalid API key\"}    ";
        socket->write(resp);
        socket->flush();
        socket->disconnectFromHost();
        return;
    }
    if (mode == Mode::Http200SseError) {
        const QByteArray resp =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream; charset=utf-8\r\n"
            "Cache-Control: no-cache\r\n"
            "Connection: close\r\n\r\n"
            "data: {\"error\":{\"message\":\"service failed\"}}\n\n"
            "data: [DONE]\n\n";
        socket->write(resp);
        socket->flush();
        socket->disconnectFromHost();
        return;
    }

    QPointer<QTcpSocket> safeSock(socket);
    const bool sendDone = (mode == Mode::NormalStream || mode == Mode::FinishReasonLength);
    const QString finishReason = (mode == Mode::FinishReasonLength)
                                     ? QStringLiteral("length")
                                     : (mode == Mode::NormalStream ? QStringLiteral("stop") : QString());
    auto beginStream = [this, safeSock, chunks, sendDone, finishReason]() {
        if (!safeSock || safeSock->state() != QAbstractSocket::ConnectedState) return;
        const QByteArray headers =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream; charset=utf-8\r\n"
            "Cache-Control: no-cache\r\n"
            "Connection: close\r\n\r\n";
        safeSock->write(headers);
        safeSock->flush();
        sendSseChunks(safeSock, chunks, 0, sendDone, finishReason);
    };

    if (m_initialDelayMs > 0) {
        QTimer::singleShot(m_initialDelayMs, this, beginStream);
    } else {
        beginStream();
    }
}

void MockAiServer::sendSseChunks(QTcpSocket* socket,
                                 const QStringList& chunks,
                                 int index,
                                 bool sendDone,
                                 const QString& finishReason) {
    QPointer<QTcpSocket> safeSock(socket);
    if (!safeSock || safeSock->state() != QAbstractSocket::ConnectedState) return;

    if (index >= chunks.size()) {
        if (sendDone) {
            safeSock->write("data: [DONE]\n\n");
            safeSock->flush();
        }
        safeSock->disconnectFromHost();
        return;
    }

    QJsonObject delta;
    delta.insert(QStringLiteral("content"), chunks[index]);
    QJsonObject choice;
    choice.insert(QStringLiteral("index"), 0);
    choice.insert(QStringLiteral("delta"), delta);
    if (!finishReason.isEmpty() && index == chunks.size() - 1) {
        choice.insert(QStringLiteral("finish_reason"), finishReason);
    }
    QJsonObject root;
    root.insert(QStringLiteral("choices"), QJsonArray{choice});

    const QByteArray frame = "data: " + QJsonDocument(root).toJson(QJsonDocument::Compact) + "\n\n";
    safeSock->write(frame);
    safeSock->flush();

    if (m_chunkDelayMs > 0) {
        QTimer::singleShot(m_chunkDelayMs, this, [this, safeSock, chunks, index, sendDone, finishReason]() {
            if (safeSock) sendSseChunks(safeSock, chunks, index + 1, sendDone, finishReason);
        });
    } else {
        sendSseChunks(safeSock, chunks, index + 1, sendDone, finishReason);
    }
}

} // namespace litetext
