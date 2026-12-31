#pragma once

#include <QByteArray>
#include <QFlags>
#include <QMap>
#include <QMetaType>
#include <QString>
#include <QUrl>
#include <QVector>
#include <cstdint>

namespace litetext {

enum class ExtraField : uint32_t {
    None          = 0,
    CurrentLine   = 1u << 0,
    Filename      = 1u << 1,
    CursorContext = 1u << 2
};
Q_DECLARE_FLAGS(ExtraFieldFlags, ExtraField)
Q_DECLARE_OPERATORS_FOR_FLAGS(ExtraFieldFlags)

enum class AiRequestKind {
    Chat,
    SelectionTemplate,
    InlineCompletion
};

enum class AiErrorKind {
    None,
    Disabled,
    EndpointMismatch,
    Cancelled,
    Timeout,
    NetworkError,
    InvalidApiKey,
    HttpError,
    TruncatedResponse,
    InvalidResponse
};

struct ChatMessage {
    QString role;    // "system" | "user" | "assistant"
    QString content;
};

struct AiTemplate {
    QString id;
    QString name;
    QString systemPrompt;
    QString userPromptTemplate;
    bool builtIn = false;
};

struct AiSettings {
    bool enabled = false; // Default OFF per D4 & A01
    QString providerId = QStringLiteral("openai_compatible");
    QString endpointUrl = QStringLiteral("http://127.0.0.1:1234/v1/chat/completions");
    QString apiKey;               // Active endpoint's API key (never written to project files, logs, or exports)
    QString apiKeyBoundEndpoint;  // Normalized endpointUrl that apiKey belongs to (prevents cross-service leakage)
    QStringList unavailableKeyEndpoints;
    QMap<QString, QString> unavailableProtectedKeys;
    QMap<QString, QString> endpointApiKeys; // Per-endpoint isolated API key store (normalized endpoint -> key)
    bool persistApiKeyEncrypted = false; // Tracks user opt-in so toggling other settings never wipes saved DPAPI key
    QString model = QStringLiteral("gpt-4o-mini");
    int timeoutMs = 30000;
    QString inlineShortcut = QStringLiteral("Ctrl+Space");

    // Independent authorization for manual inline completion cursor context
    bool autoInline = false;
    int inlineDelayMs = 650;
    double inlineConfidence = 0.0;
    QString inlineSkip = QStringLiteral("。！？；");
    QString inlineSuffixes = QStringLiteral("txt,md");
    QString automaticEndpoint = QString();
    QString automaticModel;
    int automaticBefore = 0;
    int automaticAfter = 0;
    bool automaticAllowed() const {
        return autoInline && enabled && isInlineContextAuthorizationValid() &&
            normalizeEndpointKey(endpointUrl)==automaticEndpoint && model.trimmed()==automaticModel &&
            inlineContextBeforeChars<=automaticBefore && inlineContextAfterChars<=automaticAfter;
    }
    bool inlineContextAuthorized = false;
    int inlineContextBeforeChars = 400;
    int inlineContextAfterChars = 200;

    // Snapshot of parameters when inline context was last authorized
    QString inlineAuthorizedEndpoint;
    QString inlineAuthorizedModel;
    int inlineAuthorizedBeforeChars = 0;
    int inlineAuthorizedAfterChars = 0;

    // Always show preview/confirm dialog before selection command if true
    bool alwaysPreviewBeforeSend = false;

    static QString normalizeEndpointKey(const QString& rawUrl) {
        const QString trimmed = rawUrl.trimmed();
        if (trimmed.isEmpty()) return {};
        const QUrl parsed(trimmed, QUrl::StrictMode);
        if (!parsed.isValid() || (parsed.scheme() != "http" && parsed.scheme() != "https") ||
            parsed.host().isEmpty() || parsed.authority().contains('@') || parsed.hasFragment()) return {};
        QUrl norm = parsed;
        if (norm.port() == (norm.scheme()=="https" ? 443 : 80)) norm.setPort(-1);
        norm.setScheme(parsed.scheme().toLower());
        norm.setHost(parsed.host().toLower());
        QString path = norm.path(QUrl::FullyEncoded);
        while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
            path.chop(1);
        }
        norm.setPath(path == "/" ? QString() : path, QUrl::StrictMode);
        return norm.toString(QUrl::FullyEncoded);
    }

    QString apiKeyForEndpoint(const QString& rawUrl) const {
        const QString key = normalizeEndpointKey(rawUrl);
        if (key.isEmpty()) return {};
        if (endpointApiKeys.contains(key)) {
            return endpointApiKeys.value(key);
        }
        const QString activeNorm = normalizeEndpointKey(endpointUrl);
        if (key == activeNorm &&
            (apiKeyBoundEndpoint.isEmpty() || normalizeEndpointKey(apiKeyBoundEndpoint) == key)) {
            return apiKey;
        }
        return {};
    }

    static bool validApiKey(const QString& key) {
        return !key.contains('\r') && !key.contains('\n') && !key.contains(QChar::Null);
    }

    void setApiKeyForEndpoint(const QString& rawUrl, const QString& keyVal) {
        const QString norm = normalizeEndpointKey(rawUrl);
        if (norm.isEmpty()) return;
        const QString trimmedKey = keyVal.trimmed();
        if (trimmedKey.isEmpty()) {
            endpointApiKeys.remove(norm);
        } else {
            endpointApiKeys.insert(norm, trimmedKey);
            unavailableKeyEndpoints.removeAll(norm);
            unavailableProtectedKeys.remove(norm);
        }
        if (norm == normalizeEndpointKey(endpointUrl)) {
            apiKey = trimmedKey;
            apiKeyBoundEndpoint = norm;
        }
    }

    bool isInlineContextAuthorizationValid() const {
        if (!inlineContextAuthorized || inlineAuthorizedModel.isEmpty() ||
            model.trimmed() != inlineAuthorizedModel) return false;
        const QString normCur = normalizeEndpointKey(endpointUrl);
        const QString normAuth = normalizeEndpointKey(inlineAuthorizedEndpoint);
        if (normCur.isEmpty() || normCur != normAuth) return false;
        if (inlineContextBeforeChars > inlineAuthorizedBeforeChars) return false;
        if (inlineContextAfterChars > inlineAuthorizedAfterChars) return false;
        return true;
    }

    void grantInlineContextAuthorization() {
        inlineContextAuthorized = true;
        inlineAuthorizedEndpoint = normalizeEndpointKey(endpointUrl);
        inlineAuthorizedModel = model.trimmed();
        inlineAuthorizedBeforeChars = inlineContextBeforeChars;
        inlineAuthorizedAfterChars = inlineContextAfterChars;
    }

    void revokeInlineContextAuthorization() {
        autoInline = false;
        automaticEndpoint.clear();
        automaticModel.clear();
        inlineContextAuthorized = false;
        inlineAuthorizedEndpoint.clear();
        inlineAuthorizedModel.clear();
        inlineAuthorizedBeforeChars = 0;
        inlineAuthorizedAfterChars = 0;
    }
};

struct AiRequestSnapshot {
    static constexpr int64_t maxSelectionBytes = 4 * 1024 * 1024;
    static constexpr qsizetype maxChatMessages = 128;
    static constexpr qsizetype maxChatBytes = 8 * 1024 * 1024;
    QString validationError;
    bool webSearch = false;
    QString attachmentName;
    QByteArray attachmentUtf8;
    double temperature = -1;
    double confidenceThreshold = 0;
    uint64_t snapshotId = 0;
    AiRequestKind kind = AiRequestKind::Chat;

    // Target service locked at preview time (retry never switches local -> cloud)
    QString endpointUrl;
    QString model;

    // Target document state locked at preview time
    uint64_t targetDocId = 0;
    uint64_t targetDocVersion = 0;
    int64_t selectionStart = 0;
    int64_t selectionEnd = 0;
    QString originalSelectionText;

    // Template & extra-field authorization audit
    QString templateId;
    QString templateName;
    ExtraFieldFlags requestedExtras = ExtraField::None;
    ExtraFieldFlags authorizedExtras = ExtraField::None;

    QString currentLinePreview;
    bool currentLineUnavailable = false;
    QString filenamePreview;       // Strictly filename + extension only (no directory)
    QString cursorContextPreview;
    int cursorContextBeforeChars = 0;
    int cursorContextAfterChars = 0;

    // Exact rendered messages sent on the wire (preview & provider serialization share this snapshot)
    QVector<ChatMessage> messages;

    QString buildHumanPreview() const;
};

struct AiDiffProposal {
    uint64_t targetDocId = 0;
    uint64_t targetDocVersion = 0;
    int64_t selectionStart = 0;
    int64_t selectionEnd = 0;
    QString originalText;
    QString suggestedText;
    QString templateName;
    bool complete = false;
    bool failed = false;
    QString errorMessage;
};

} // namespace litetext

Q_DECLARE_METATYPE(litetext::AiErrorKind)
