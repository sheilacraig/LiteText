#pragma once

#include <QByteArray>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QVector>

namespace litetext {

struct CapturedHttpRequest {
    QString method;
    QString path;
    QMap<QString, QString> headers;
    QByteArray body;
};

class MockAiServer : public QObject {
    Q_OBJECT
public:
    enum class Mode {
        NormalStream,
        TruncatedStream,
        FinishReasonLength,
        Http200SseError,
        Unauthorized401,
        HangTimeout,
        DropImmediately
    };

    explicit MockAiServer(QObject* parent = nullptr);
    ~MockAiServer() override;

    bool start();
    void stop();
    QString endpointUrl() const;
    quint16 port() const { return m_server.serverPort(); }

    void setMode(Mode mode) { m_mode = mode; }
    void setRawResponse(const QByteArray& response, bool keepOpen = false) {
        m_rawResponse = response;
        m_keepOpen = keepOpen;
    }
    void setReplyChunks(const QStringList& chunks) { m_chunks = chunks; }
    void setChunkDelayMs(int ms) { m_chunkDelayMs = ms; }
    void setInitialDelayMs(int ms) { m_initialDelayMs = ms; }

    void clearCaptured() { m_captured.clear(); }
    int capturedCount() const { return static_cast<int>(m_captured.size()); }
    const QVector<CapturedHttpRequest>& capturedRequests() const { return m_captured; }

private slots:
    void onNewConnection();

private:
    void handleHttpRequest(QTcpSocket* socket, const QByteArray& rawRequest);
    void sendSseChunks(QTcpSocket* socket, const QStringList& chunks, int index, bool sendDone, const QString& finishReason);

    QTcpServer m_server;
    QByteArray m_rawResponse;
    bool m_keepOpen = false;
    Mode m_mode = Mode::NormalStream;
    QStringList m_chunks = {QStringLiteral("今日天气晴朗。")};
    int m_initialDelayMs = 0;
    int m_chunkDelayMs = 5;
    QVector<CapturedHttpRequest> m_captured;
};

} // namespace litetext
