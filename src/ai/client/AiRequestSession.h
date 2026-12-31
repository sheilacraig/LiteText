#pragma once
#include <memory>

#include "ai/AiTypes.h"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <cstdint>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

namespace litetext {

class IAiProvider;

// Independent per-request streaming session.
// Enables concurrent requests (Sidebar Proposal + Sidebar Chat + Inline Completion + Phase 3 Dual-Model Comparison)
// over a single lazily initialized QNetworkAccessManager without clobbering each other.
class AiRequestSession : public QObject {
    Q_OBJECT
public:
    using NetworkManagerGetter = std::function<QNetworkAccessManager*()>;

    AiRequestSession(uint64_t requestId,
                     AiRequestSnapshot snapshot,
                     AiSettings settings,
                     bool stream,
                     std::shared_ptr<const IAiProvider> provider,
                     NetworkManagerGetter namGetter,
                     QObject* parent = nullptr);
    ~AiRequestSession() override;

    bool confidenceAccepted() const;
    uint64_t requestId() const { return m_requestId; }
    bool isActive() const { return m_active; }
    const AiRequestSnapshot& snapshot() const { return m_snapshot; }

    // Connect signals first, then call start(). Returns true if network post was dispatched.
    bool start();

    // Immediately invalidates session token and aborts reply so late bytes are never emitted.
    void cancel();

signals:
    void started(uint64_t requestId);
    void deltaReceived(uint64_t requestId, const QString& deltaText);
    void finished(uint64_t requestId, const QString& fullText);
    void failed(uint64_t requestId, AiErrorKind errorKind, const QString& errorMessage, const QString& partialText);
    void cancelled(uint64_t requestId);
    void completed(); // Emitted on any terminal state (finished / failed / cancelled)

private slots:
    void onReadyRead();
    void onReplyFinished();
    void onTimeout();

private:
    void responseTooLarge();
    void processSseBuffer(bool flushTail);
    QString safeErrorText(QString text) const;
    void cleanupReply();

    uint64_t m_requestId = 0;
    AiRequestSnapshot m_snapshot;
    void collectConfidence(const QByteArray& json);
    double m_logSum = 0;
    int m_tokenCount = 0;
    AiSettings m_settings;
    bool m_expectStream = true;
    std::shared_ptr<const IAiProvider> m_provider = nullptr;
    NetworkManagerGetter m_namGetter;

    QPointer<QNetworkReply> m_reply;
    QTimer m_timeoutTimer;

    bool m_started = false;
    bool m_processing = false;
    bool m_finishPending = false;
    bool m_active = false;
    bool m_checkedBom = false;
    bool m_trailingCr = false;
    qsizetype m_scanFrom = 0;
    bool m_sawSseData = false;
    bool m_sawDoneMarker = false;
    QString m_finishReason;
    QByteArray m_rawBuffer;
    QByteArray m_eventData;
    QString m_accumulatedText;
};

} // namespace litetext
