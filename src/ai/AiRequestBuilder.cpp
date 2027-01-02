#include "AiRequestBuilder.h"
#include "AiTemplates.h"
#include "core/text/GraphemeUtils.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QStringDecoder>
#include <algorithm>
#include <atomic>

namespace litetext {

namespace {

std::atomic<uint64_t> g_nextSnapshotId{1};

QString safeFileNameOnly(const QString& fullPath) {
    if (fullPath.isEmpty()) return QStringLiteral("无标题");
    return QFileInfo(fullPath).fileName(); // Strictly filename + extension, NO directory
}

QString applyTemplateText(const QString& tplText,
                          const QString& selection,
                          ExtraFieldFlags authorized,
                          const QString& currentLine,
                          const QString& filenameOnly,
                          const QString& cursorContext) {
    // 只扫描原模板。选区和附加字段中出现的占位符都是普通正文。
    static const QRegularExpression fields(QStringLiteral(R"(\{\{(selection|current_line|filename|cursor_context)\}\})"));
    QString out;
    qsizetype start = 0;
    auto matches = fields.globalMatch(tplText);
    while (matches.hasNext()) {
        const auto match = matches.next();
        out += QStringView(tplText).mid(start, match.capturedStart() - start);
        const auto name = match.capturedView(1);
        if (name == u"selection") out += selection;
        else if (name == u"current_line" && authorized.testFlag(ExtraField::CurrentLine)) out += currentLine;
        else if (name == u"filename" && authorized.testFlag(ExtraField::Filename)) out += filenameOnly;
        else if (name == u"cursor_context" && authorized.testFlag(ExtraField::CursorContext)) out += cursorContext;
        start = match.capturedEnd();
    }
    out += QStringView(tplText).mid(start);
    return out;
}

} // namespace

QString AiRequestSnapshot::buildHumanPreview() const {
    QString out;
    out += QStringLiteral("目标服务：%1\n").arg(endpointUrl);
    out += QStringLiteral("模型名称：%1\n").arg(model);
    out += webSearch ? QStringLiteral("联网搜索已开启\n") : QStringLiteral("联网搜索已关闭\n");
    if (!attachmentName.isEmpty() || !attachmentUtf8.isEmpty())
        out += QStringLiteral("附件 %1（%2 字节）\n").arg(attachmentName).arg(attachmentUtf8.size());
    if (confidenceThreshold > 0)
        out += QStringLiteral("请求 logprobs，置信度阈值 %1\n").arg(confidenceThreshold);
    if (temperature>=0) out += QStringLiteral("采样温度：%1\n").arg(temperature);
    out += QStringLiteral("凭据状态：已隐藏（不展示 API Key）\n");

    if (kind == AiRequestKind::SelectionTemplate) {
        QStringList extras;
        if (authorizedExtras.testFlag(ExtraField::CurrentLine)) extras << QStringLiteral("当前行");
        if (authorizedExtras.testFlag(ExtraField::Filename)) extras << QStringLiteral("文件名(%1)").arg(filenamePreview);
        if (authorizedExtras.testFlag(ExtraField::CursorContext)) {
            extras << QStringLiteral("光标上下文(前%1/后%2字)").arg(cursorContextBeforeChars).arg(cursorContextAfterChars);
        }
        out += QStringLiteral("附加字段：%1\n")
            .arg(extras.isEmpty() ? QStringLiteral("无（仅选区）") : extras.join(QStringLiteral("、")));
    } else if (kind == AiRequestKind::InlineCompletion) {
        out += QStringLiteral("上下文范围：光标前 %1 字 / 后 %2 字\n")
            .arg(cursorContextBeforeChars)
            .arg(cursorContextAfterChars);
    }

    out += QStringLiteral("\n--- 实际发送消息快照 ---\n");
    for (const auto& m : messages) {
        out += QStringLiteral("[%1]\n%2\n\n").arg(m.role, m.content);
    }
    return out.trimmed();
}

QString AiRequestBuilder::extractCursorContext(const IDocument& doc,
                                               int64_t caretByte,
                                               int beforeChars,
                                               int afterChars,
                                               QString* beforeOut,
                                               QString* afterOut) {
    const int64_t totalBytes = doc.byteLength();
    const int64_t clampedCaret = std::clamp<int64_t>(caretByte, 0, totalBytes);

    // Read generous byte window (up to 8 bytes per grapheme for CJK Ext-B / Emoji ZWJ), then slice safely on grapheme boundaries
    const int64_t rawBeforeStart = std::max<int64_t>(0, clampedCaret - static_cast<int64_t>(beforeChars) * 8 - 8);
    const QByteArray rawBefore = doc.readRange(rawBeforeStart, clampedCaret - rawBeforeStart);
    int leadSkip = 0;
    while (leadSkip < rawBefore.size() && (static_cast<uint8_t>(rawBefore[leadSkip]) & 0xC0) == 0x80) {
        ++leadSkip;
    }
    QString beforeStr = QString::fromUtf8(rawBefore.constData() + leadSkip, rawBefore.size() - leadSkip);
    beforeStr = GraphemeUtils::sliceLastGraphemes(beforeStr, beforeChars);

    const int64_t rawAfterLen = std::min<int64_t>(totalBytes - clampedCaret, static_cast<int64_t>(afterChars) * 8 + 8);
    const QByteArray rawAfter = doc.readRange(clampedCaret, rawAfterLen);
    // 增量解码器只暂存末尾尚未收齐的字节，完整的汉字和表情均保留。
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
    QString afterStr = decoder(rawAfter);
    afterStr = GraphemeUtils::sliceFirstGraphemes(afterStr, afterChars);

    if (beforeOut) *beforeOut = beforeStr;
    if (afterOut) *afterOut = afterStr;
    return beforeStr + QStringLiteral("<CURSOR>") + afterStr;
}

AiRequestSnapshot AiRequestBuilder::buildSelectionSnapshot(
    const AiSettings& settings,
    const AiTemplate& tpl,
    const IDocument& doc,
    ExtraFieldFlags authorizedExtras) {

    AiRequestSnapshot snap;
    snap.snapshotId = g_nextSnapshotId.fetch_add(1);
    snap.kind = AiRequestKind::SelectionTemplate;
    snap.endpointUrl = settings.endpointUrl.trimmed();
    snap.model = settings.model.trimmed();

    const SelectionRange sel = doc.selection();
    snap.targetDocId = doc.docId();
    snap.targetDocVersion = doc.viewVersion();
    snap.selectionStart = sel.startByte;
    snap.selectionEnd = sel.endByte;
    if (!doc.hasSingleLinearSelection()) {
        snap.validationError = QStringLiteral("AI 选区命令仅支持单个连续选区，不支持矩形选区或多光标选区。");
        return snap;
    }
    if (sel.selectedBytes() > AiRequestSnapshot::maxSelectionBytes) {
        snap.validationError = QStringLiteral("选区超过 4 MiB，请缩小选区。");
        return snap;
    }
    snap.originalSelectionText = QString::fromUtf8(doc.readRange(sel.startByte, sel.selectedBytes()));

    snap.templateId = tpl.id;
    snap.templateName = tpl.name;
    snap.requestedExtras = AiTemplateStore::detectExtraFields(tpl);

    if (snap.requestedExtras.testFlag(ExtraField::CurrentLine)) {
        const auto line = doc.boundedLineBytes(sel.line, AiRequestSnapshot::maxSelectionBytes);
        snap.currentLineUnavailable = !line;
        if (line) snap.currentLinePreview = QString::fromUtf8(*line);
    }
    if (snap.requestedExtras.testFlag(ExtraField::Filename)) {
        snap.filenamePreview = safeFileNameOnly(doc.filePath());
    }
    if (snap.requestedExtras.testFlag(ExtraField::CursorContext)) {
        snap.cursorContextBeforeChars = settings.inlineContextBeforeChars;
        snap.cursorContextAfterChars = settings.inlineContextAfterChars;
        snap.cursorContextPreview = extractCursorContext(
            doc, sel.caretByte, settings.inlineContextBeforeChars, settings.inlineContextAfterChars);
    }

    setSelectionExtras(snap, tpl, authorizedExtras);
    return snap;
}

void AiRequestBuilder::setSelectionExtras(AiRequestSnapshot& snap, const AiTemplate& tpl,
                                           ExtraFieldFlags authorizedExtras) {
    snap.authorizedExtras = snap.requestedExtras & authorizedExtras;
    snap.messages.clear();
    if (snap.currentLineUnavailable) {
        if (snap.authorizedExtras.testFlag(ExtraField::CurrentLine)) {
            snap.validationError = QStringLiteral("当前行超过 4 MiB 或无法完整读取，无法授权发送。");
            return;
        }
        snap.validationError.clear();
    }
    const QString sysText = applyTemplateText(
        tpl.systemPrompt,
        snap.originalSelectionText,
        snap.authorizedExtras,
        snap.currentLinePreview,
        snap.filenamePreview,
        snap.cursorContextPreview).trimmed();

    const QString userText = applyTemplateText(
        tpl.userPromptTemplate,
        snap.originalSelectionText,
        snap.authorizedExtras,
        snap.currentLinePreview,
        snap.filenamePreview,
        snap.cursorContextPreview).trimmed();

    if (!sysText.isEmpty()) {
        snap.messages.push_back({QStringLiteral("system"), sysText});
    }
    snap.messages.push_back({QStringLiteral("user"), userText});
}

AiRequestSnapshot AiRequestBuilder::buildChatSnapshot(
    const AiSettings& settings,
    const QVector<ChatMessage>& history,
    const QString& userQuestion,
    const IDocument* doc,
    bool attachSelection) {

    AiRequestSnapshot snap;
    snap.snapshotId = g_nextSnapshotId.fetch_add(1);
    snap.kind = AiRequestKind::Chat;
    snap.endpointUrl = settings.endpointUrl.trimmed();
    snap.model = settings.model.trimmed();

    QString finalUserMsg = userQuestion;
    if (doc != nullptr) {
        const SelectionRange sel = doc->selection();
        snap.targetDocId = doc->docId();
        snap.targetDocVersion = doc->viewVersion();
        snap.selectionStart = sel.startByte;
        snap.selectionEnd = sel.endByte;
        if (attachSelection && !sel.isEmpty()) {
            if (!doc->hasSingleLinearSelection()) {
                snap.validationError = QStringLiteral("附带选区仅支持单个连续选区，不支持矩形选区或多光标选区。");
                return snap;
            }
            if (sel.selectedBytes() > AiRequestSnapshot::maxSelectionBytes) {
                snap.validationError = QStringLiteral("选区超过 4 MiB，请缩小选区。");
                return snap;
            }
            snap.originalSelectionText = QString::fromUtf8(doc->readRange(sel.startByte, sel.selectedBytes()));
            finalUserMsg += QStringLiteral("\n\n[附带选区]\n%1").arg(snap.originalSelectionText);
        }
    }

    // 必须给本轮问题和回复留出空间，超过限制时不静默删减已确认的历史。
    qsizetype remaining = AiRequestSnapshot::maxChatBytes;
    auto fits = [&](const QString& content) {
        if (content.size() > remaining) return false;
        remaining -= content.toUtf8().size();
        return remaining >= 0;
    };
    if (history.size() > AiRequestSnapshot::maxChatMessages - 2 || !fits(finalUserMsg) ||
        std::any_of(history.cbegin(), history.cend(), [&](const ChatMessage& m) { return !fits(m.content); })) {
        snap.validationError = QStringLiteral("会话超过 128 条消息或发送正文超过 8 MiB，请缩短内容或新建会话。");
        return snap;
    }
    snap.messages = history;
    snap.messages.push_back({QStringLiteral("user"), finalUserMsg});
    return snap;
}

AiRequestSnapshot AiRequestBuilder::buildInlineCompletionSnapshot(
    const AiSettings& settings,
    const IDocument& doc) {

    AiRequestSnapshot snap;
    snap.snapshotId = g_nextSnapshotId.fetch_add(1);
    snap.kind = AiRequestKind::InlineCompletion;
    snap.endpointUrl = settings.endpointUrl.trimmed();
    snap.model = settings.model.trimmed();

    const SelectionRange sel = doc.selection();
    snap.targetDocId = doc.docId();
    snap.targetDocVersion = doc.viewVersion();
    snap.selectionStart = sel.caretByte;
    snap.selectionEnd = sel.caretByte;
    snap.requestedExtras = ExtraField::CursorContext;
    snap.authorizedExtras = settings.isInlineContextAuthorizationValid()
        ? ExtraFieldFlags(ExtraField::CursorContext)
        : ExtraFieldFlags(ExtraField::None);
    if (!snap.authorizedExtras.testFlag(ExtraField::CursorContext)) {
        snap.validationError = QStringLiteral("尚未授权向当前服务发送光标上下文。");
        return snap;
    }

    snap.cursorContextBeforeChars = settings.inlineContextBeforeChars;
    snap.cursorContextAfterChars = settings.inlineContextAfterChars;

    QString beforeStr, afterStr;
    snap.cursorContextPreview = extractCursorContext(
        doc, sel.caretByte, settings.inlineContextBeforeChars, settings.inlineContextAfterChars,
        &beforeStr, &afterStr);

    snap.messages.push_back({
        QStringLiteral("system"),
        QStringLiteral("你是文本编辑器的行内补全助手。请只输出紧接在光标位置后的续写文本，不要重复已有前缀，不要添加引号、Markdown 代码块或任何解释。")
    });
    snap.messages.push_back({
        QStringLiteral("user"),
        QStringLiteral("光标前内容：\n%1\n\n光标后内容：\n%2\n\n请给出光标处的简短续写：").arg(beforeStr, afterStr)
    });
    return snap;
}

bool AiRequestBuilder::isSnapshotValidForSend(const AiRequestSnapshot& snapshot,
                                              const AiSettings& currentSettings,
                                              const IDocument* currentDoc) {
    if (!snapshot.validationError.isEmpty() || AiSettings::normalizeEndpointKey(snapshot.endpointUrl).isEmpty() ||
        AiSettings::normalizeEndpointKey(snapshot.endpointUrl) !=
        AiSettings::normalizeEndpointKey(currentSettings.endpointUrl)) {
        return false;
    }
    if (snapshot.model.trimmed() != currentSettings.model.trimmed()) {
        return false;
    }
    if (snapshot.kind == AiRequestKind::InlineCompletion &&
        (!currentSettings.isInlineContextAuthorizationValid() ||
         !snapshot.authorizedExtras.testFlag(ExtraField::CursorContext))) return false;
    const bool referencesSelection = snapshot.kind == AiRequestKind::SelectionTemplate ||
        (snapshot.kind == AiRequestKind::Chat && !snapshot.originalSelectionText.isEmpty());
    if (referencesSelection || snapshot.kind == AiRequestKind::InlineCompletion) {
        if (!currentDoc) return false;
        if (currentDoc->docId() != snapshot.targetDocId) return false;
        if (currentDoc->viewVersion() != snapshot.targetDocVersion) return false;
        if (snapshot.authorizedExtras.testFlag(ExtraField::Filename) &&
            safeFileNameOnly(currentDoc->filePath()) != snapshot.filenamePreview) return false;
        if (snapshot.authorizedExtras.testFlag(ExtraField::CursorContext) &&
            (snapshot.cursorContextBeforeChars != currentSettings.inlineContextBeforeChars ||
             snapshot.cursorContextAfterChars != currentSettings.inlineContextAfterChars)) return false;
        const SelectionRange sel = currentDoc->selection();
        if (referencesSelection) {
            if (sel.startByte != snapshot.selectionStart || sel.endByte != snapshot.selectionEnd) {
                return false;
            }
        } else {
            if (sel.caretByte != snapshot.selectionStart) {
                return false;
            }
        }
    }
    return true;
}

} // namespace litetext
