#pragma once

#include "AiRequestSession.h"
#include "ai/AiTypes.h"
#include "ai/provider/IAiProvider.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>
#include <cstdint>
#include <map>
#include <memory>

class QNetworkAccessManager;

namespace litetext {

// Shared AI transport service:
// - Lazily allocates QNetworkAccessManager only when the first AI request actually starts (zero idle overhead when AI is OFF).
// - Dispatches requests through pluggable IAiProvider adapters (default: OpenAiCompatibleProvider).
// - Supports arbitrary concurrent AiRequestSession instances (Sidebar Proposal, Chat, Inline Completion, Dual-Model Comparison).
class AiService : public QObject {
    Q_OBJECT
public:
    explicit AiService(QObject* parent = nullptr);
    ~AiService() override;

    void registerProvider(std::unique_ptr<IAiProvider> provider);
    std::shared_ptr<const IAiProvider> resolveProvider(const QString& providerId) const;

    AiRequestSession* createSession(const AiRequestSnapshot& snapshot,
                                    const AiSettings& settings,
                                    bool stream = true,
                                    QObject* sessionParent = nullptr);

    bool hasActiveRequests() const;
    void cancelAll();

signals:
    void busyStateChanged(bool busy);

private:
    QNetworkAccessManager* ensureNetworkManager();
    void trackSession(AiRequestSession* session);
    void forgetSession(AiRequestSession* session);

    std::unique_ptr<QNetworkAccessManager> m_nam;
    std::map<QString, std::shared_ptr<const IAiProvider>> m_providers;
    QVector<QPointer<AiRequestSession>> m_sessions;
    uint64_t m_nextRequestId = 1;
    bool m_lastBusy = false;
};

} // namespace litetext
