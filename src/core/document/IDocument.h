#pragma once

#include "EolStyle.h"
#include "FileMetadata.h"
#include "core/text/TextLanguage.h"

#include <QByteArray>
#include <QString>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>

namespace litetext {

struct SelectionRange {
    int64_t startByte = 0;
    int64_t endByte = 0;
    int64_t caretByte = 0;
    int64_t line = 0;            // 0-based line index
    int64_t graphemeColumn = 0;  // 从零开始；-1 表示正在后台统计
    int64_t selectedGraphemes = 0; // -1 表示正在后台统计，不能当作字节数显示

    bool isEmpty() const { return startByte == endByte; }
    int64_t selectedBytes() const { return endByte > startByte ? (endByte - startByte) : 0; }
};

// Unified document contract shared across Phase 1 (Scintilla), Phase 3 (CSV), Phase 4 (Piece Table / Fast View), and Phase 5 (MCP).
class IDocument {
public:
    virtual ~IDocument() = default;

    virtual uint64_t docId() const = 0;
    virtual uint64_t contentVersion() const = 0;
    // 页内坐标同时依赖正文和当前窗口，全文操作只检查正文版本。
    virtual uint64_t viewVersion() const { return contentVersion(); }
    virtual TextLanguage languageSelection() const = 0;
    virtual TextLanguage effectiveLanguage() const = 0;
    virtual void setLanguage(TextLanguage language) = 0;

    virtual QString filePath() const = 0;
    virtual QString displayName() const = 0;
    virtual EncodingInfo encoding() const = 0;
    virtual bool isModified() const = 0;
    virtual bool isReadOnly() const = 0;
    virtual bool isUserReadOnly() const { return isReadOnly(); }
    virtual bool isPagedSaving() const { return false; }
    virtual bool isImeComposing() const { return false; }
    virtual bool hasSingleLinearSelection() const { return true; }
    virtual bool isApplyingReplacement() const { return false; }
    virtual void captureSaveMetadata() {}
    virtual bool isPaged() const { return false; }
    virtual bool usesLongLineMode() const { return false; }
    virtual bool isUntitled() const { return filePath().isEmpty(); }

    virtual int64_t byteLength() const = 0;
    virtual int64_t lineCount() const = 0;

    virtual QByteArray readRange(int64_t startByte, int64_t lengthBytes) const = 0;
    virtual QByteArray lineBytes(int64_t lineIndex) const = 0;
    // 不支持快速测量行长的文档仅在全文不超过限额时读取。
    virtual std::optional<QByteArray> boundedLineBytes(int64_t lineIndex, int64_t maxBytes) const {
        if (byteLength() > maxBytes) return std::nullopt;
        return lineBytes(lineIndex);
    }
    virtual QByteArray allBytes() const { return readRange(0, byteLength()); }
    // Chunked streaming accessor avoiding full-document memory copies on large documents
    virtual bool streamAllBytes(const std::function<bool(const char* data, int len)>& writeChunk) const {
        constexpr int64_t kChunk = 2 * 1024 * 1024;
        const int64_t total = byteLength();
        int64_t pos = 0;
        while (pos < total) {
            const int64_t len = std::min<int64_t>(kChunk, total - pos);
            const QByteArray chunk = readRange(pos, len);
            if (chunk.size() != len || !writeChunk(chunk.constData(), static_cast<int>(chunk.size()))) {
                return false;
            }
            pos += len;
        }
        return true;
    }
    virtual SelectionRange selection() const = 0;

    // Version-checked atomic range replacement (prevents stale/wrong-doc writes)
    virtual bool replaceRange(int64_t startByte,
                              int64_t endByte,
                              const QByteArray& utf8Text,
                              uint64_t expectedVersion) = 0;

    virtual void beginUndoAction() = 0;
    virtual void endUndoAction() = 0;
    virtual bool canUndo() const = 0;
    virtual bool canRedo() const = 0;
    virtual void undo() = 0;
    virtual void redo() = 0;
};

} // namespace litetext
