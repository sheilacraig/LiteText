#include "LiteralMatcher.h"

#include <QByteArray>
#include <QVector>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include "CaseConvert.h"
#include "UniConversion.h"

namespace litetext {
namespace {

bool isCancelled(const std::atomic<bool>* flag) {
    return flag && flag->load(std::memory_order_relaxed);
}

// 与 Scintilla 的 UTF-8 字符分类、完整大小写折叠共用实现。
QByteArrayView foldedCharacter(QByteArrayView text, qsizetype pos, qsizetype& width, char& ascii) {
    const auto lead = static_cast<unsigned char>(text[pos]);
    if (lead < 0x80) {
        width = 1;
        ascii = static_cast<char>(lead >= 'A' && lead <= 'Z' ? lead + 32 : lead);
        return {&ascii, 1};
    }
    using namespace Scintilla::Internal;
    const auto available = std::min<qsizetype>(UTF8BytesOfLead[lead], text.size() - pos);
    width = UTF8Classify(reinterpret_cast<const unsigned char*>(text.data() + pos), static_cast<int>(available)) & UTF8MaskWidth;
    if (width <= 0) width = 1;
    const auto original = text.sliced(pos, width);
    const auto cp = UnicodeFromUTF8(std::string_view(original.data(), static_cast<size_t>(width)));
    if (const char* fold = CaseConvert(cp, CaseConversion::fold)) return {fold, static_cast<qsizetype>(std::strlen(fold))};
    return original;
}

} // namespace

void initializeLiteralMatching() {
    static std::once_flag initialized;
    std::call_once(initialized, []() { Scintilla::Internal::ConverterFor(Scintilla::Internal::CaseConversion::fold); });
}

bool scanLiteralMatches(QByteArrayView text, QByteArrayView query, bool matchCase,
                        const std::function<bool(int64_t, int64_t)>& visit,
                        const std::atomic<bool>* cancelled) {
    initializeLiteralMatching();
    if (query.isEmpty() || isCancelled(cancelled)) return !isCancelled(cancelled);

    QByteArray needle;
    if (matchCase) {
        needle = QByteArray(query.data(), query.size());
    } else {
        for (qsizetype pos = 0; pos < query.size();) {
            if ((pos & 4095) == 0 && isCancelled(cancelled)) return false;
            qsizetype width = 1;
            char ascii = 0;
            const auto fold = foldedCharacter(query, pos, width, ascii);
            needle.append(fold.data(), fold.size());
            pos += width;
        }
    }
    if (needle.isEmpty()) return true;

    // 短字面量保留 memchr 快路径；每次最多扫描 64 KiB，取消不必等待整篇扫描。
    if (matchCase && needle.size() <= 64) {
        qsizetype pos = 0;
        const qsizetype last = text.size() - needle.size();
        while (pos <= last) {
            if (isCancelled(cancelled)) return false;
            const auto length = std::min<qsizetype>(65536, last - pos + 1);
            const auto* found = static_cast<const char*>(std::memchr(text.data() + pos, static_cast<unsigned char>(needle[0]), length));
            if (!found) { pos += length; continue; }
            pos = found - text.data();
            if (std::memcmp(found, needle.constData(), static_cast<size_t>(needle.size())) == 0) {
                if (!visit(pos, pos + needle.size())) return false;
                pos += needle.size();
            } else {
                ++pos;
            }
        }
        return !isCancelled(cancelled);
    }

    // KMP 保证长公共前缀输入的扫描量线性增长。
    QVector<qsizetype> prefix(needle.size());
    for (qsizetype i = 1, matched = 0; i < needle.size(); ++i) {
        if ((i & 4095) == 0 && isCancelled(cancelled)) return false;
        while (matched && needle[i] != needle[matched]) matched = prefix[matched - 1];
        if (needle[i] == needle[matched]) ++matched;
        prefix[i] = matched;
    }
    // 仅保留最近一个关键字长度的来源边界，不创建全文折叠副本或偏移表。
    QVector<int64_t> starts(needle.size(), -1);
    qsizetype matched = 0;
    uint64_t foldedPos = 0;
    qsizetype nextCancelCheck = 0;
    for (qsizetype pos = 0; pos < text.size();) {
        if (pos >= nextCancelCheck) {
            if (isCancelled(cancelled)) return false;
            nextCancelCheck = pos + 4096;
        }
        qsizetype width = 1;
        char ascii = 0;
        const auto fold = matchCase ? text.sliced(pos, 1) : foldedCharacter(text, pos, width, ascii);
        for (qsizetype i = 0; i < fold.size(); ++i, ++foldedPos) {
            starts[static_cast<qsizetype>(foldedPos % static_cast<uint64_t>(needle.size()))] = i == 0 ? pos : -1;
            const char value = fold[i];
            while (matched && value != needle[matched]) matched = prefix[matched - 1];
            if (value == needle[matched]) ++matched;
            if (matched == needle.size()) {
                const auto start = starts[static_cast<qsizetype>((foldedPos + 1 - needle.size()) % static_cast<uint64_t>(needle.size()))];
                if (start >= 0 && i + 1 == fold.size()) {
                    if (!visit(start, pos + width)) return false;
                    matched = 0;
                } else {
                    matched = prefix[matched - 1];
                }
            }
        }
        pos += width;
    }
    return !isCancelled(cancelled);
}

} // namespace litetext
