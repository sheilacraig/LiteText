#pragma once

#include <QByteArray>
#include <QString>
#include <cstdint>

namespace litetext {

struct SearchScope {
    bool selectionOnly = false;
    int64_t startByte = -1;
    int64_t endByte = -1;
};

struct SearchOptions {
    bool matchCase = false;
    SearchScope scope;
};

struct FindResult {
    bool found = false;
    int64_t matchStart = -1;
    int64_t matchEnd = -1;
    int64_t totalMatches = 0;
    int64_t currentIndex = 0; // 1-based index among totalMatches
};

struct ReplaceOneResult {
    bool replaced = false;
    int64_t matchedBytes = 0;  // Actual UTF-8 byte length of the matched text (handles Unicode case folding!)
    int64_t insertedBytes = 0; // UTF-8 byte length of the replacement text
};

struct ReplaceAllResult {
    int64_t replacedCount = 0;
    int64_t finalSelectionStart = 0;
    int64_t finalSelectionEnd = 0;
};

// View-agnostic search & replace capability implemented by text and future large-file/table documents.
class ISearchableDocument {
public:
    virtual ~ISearchableDocument() = default;

    virtual FindResult countMatches(const QString& query, const SearchOptions& options) const = 0;
    virtual FindResult findNext(const QString& query, bool forward, const SearchOptions& options) = 0;
    virtual ReplaceOneResult replaceCurrentSelection(const QString& query,
                                                     const QString& replacement,
                                                     const SearchOptions& options) = 0;
    // 分批写入与单次同步替换使用同一个撤销组，未开始事务时不允许写入。
    virtual bool beginReplacement(uint64_t expectedVersion) = 0;
    virtual bool applyReplacementBlock(int64_t start, int64_t end, const QByteArray& text) = 0;
    // 分段撤回临时写入，返回 true 表示可以结束本次取消。
    virtual bool rollbackReplacementSlice() = 0;
    virtual void finishReplacement(bool commit, const SearchScope& scope) = 0;
    virtual ReplaceAllResult replaceAll(const QString& query,
                                        const QString& replacement,
                                        const SearchOptions& options) = 0;
};

} // namespace litetext
