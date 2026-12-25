#include "AiService.h"
#include "ai/provider/OpenAiCompatibleProvider.h"

#include <QNetworkAccessManager>
#include <algorithm>

namespace litetext {

AiService::AiService(QObject* parent)
    : QObject(parent) {
    registerProvider(std::make_unique<OpenAiCompatibleProvider>());
}

AiService::~AiService() {
    cancelAll();
}

void AiService::registerProvider(std::unique_ptr<IAiProvider> provider) {
    if (!provider) return;
    const QString id = provider->providerId();
    m_providers.insert_or_assign(id, std::move(provider));
}

std::shared_ptr<const IAiProvider> AiService::resolveProvider(const QString& providerId) const {
    auto it = m_providers.find(providerId);
    if (it != m_providers.end()) {
        return it->second;
    }
    auto fallback = m_providers.find(OpenAiCompatibleProvider::id());
    return fallback != m_providers.end() ? fallback->second : nullptr;
}

QNetworkAccessManager* AiService::ensureNetworkManager() {
    if (!m_nam) {
        m_nam = std::make_unique<QNetworkAccessManager>(this);
    }
    return m_nam.get();
}

AiRequestSession* AiService::createSession(const AiRequestSnapshot& snapshot,
                                           const AiSettings& settings,
                                           bool stream,
                                           QObject* sessionParent) {
    const uint64_t reqId = m_nextRequestId++;
    const auto provider = resolveProvider(settings.providerId);
    auto* session = new AiRequestSession(
        reqId,
        snapshot,
        settings,
        stream,
        provider,
        [self = QPointer<AiService>(this)] { return self ? self->ensureNetworkManager() : nullptr; },
        sessionParent ? sessionParent : this);

    trackSession(session);
    return session;
}

void AiService::trackSession(AiRequestSession* session) {
    m_sessions.push_back(session);
    connect(session, &AiRequestSession::started, this, [this]() {
        if (!m_lastBusy) {
            m_lastBusy = true;
            emit busyStateChanged(true);
        }
    });
    auto forget = [this, session] { forgetSession(session); };
    connect(session, &AiRequestSession::completed, this, forget);
    connect(session, &QObject::destroyed, this, forget);
}

void AiService::forgetSession(AiRequestSession* session) {
    m_sessions.removeIf([session](const QPointer<AiRequestSession>& item) { return !item || item == session; });
    const bool busy = hasActiveRequests();
    if (busy != m_lastBusy) {
        m_lastBusy = busy;
        emit busyStateChanged(busy);
    }
}

bool AiService::hasActiveRequests() const {
    for (const auto& s : m_sessions) {
        if (s && s->isActive()) return true;
    }
    return false;
}

void AiService::cancelAll() {
    const auto copy = m_sessions;
    for (const auto& s : copy) {
        if (s && s->isActive()) {
            s->cancel();
        }
    }
}

} // namespace litetext
