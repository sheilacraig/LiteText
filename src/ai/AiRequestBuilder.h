#pragma once

#include "AiTypes.h"
#include "core/document/IDocument.h"

#include <QVector>

namespace litetext {

class AiRequestBuilder {
public:
    // Build a snapshot for a selection template command.
    // Unauthorized extra fields are stripped and never included in rendered messages.
    static AiRequestSnapshot buildSelectionSnapshot(
        const AiSettings& settings,
        const AiTemplate& tpl,
        const IDocument& doc,
        ExtraFieldFlags authorizedExtras);

    // 预览对话框仅从打开时的副本重新渲染消息，不再访问编辑器。
    static void setSelectionExtras(AiRequestSnapshot& snapshot, const AiTemplate& tpl,
                                   ExtraFieldFlags authorizedExtras);

    // Build a snapshot for sidebar chat (optional attached selection).
    static AiRequestSnapshot buildChatSnapshot(
        const AiSettings& settings,
        const QVector<ChatMessage>& history,
        const QString& userQuestion,
        const IDocument* doc,
        bool attachSelection);

    // Build a snapshot for manual inline completion (requires valid independent inline authorization).
    static AiRequestSnapshot buildInlineCompletionSnapshot(
        const AiSettings& settings,
        const IDocument& doc);

    // Extract bounded cursor context around caretByte (UTF-8 & grapheme-boundary safe).
    static QString extractCursorContext(const IDocument& doc,
                                        int64_t caretByte,
                                        int beforeChars,
                                        int afterChars,
                                        QString* beforeOut = nullptr,
                                        QString* afterOut = nullptr);

    // Verify that a previously previewed snapshot still matches live document, selection, and service URL.
    static bool isSnapshotValidForSend(const AiRequestSnapshot& snapshot,
                                       const AiSettings& currentSettings,
                                       const IDocument* currentDoc);
};

} // namespace litetext
