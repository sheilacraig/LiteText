#include "GraphemeUtils.h"

#include <QTextBoundaryFinder>
#include <algorithm>

namespace litetext {

namespace {

bool isPureAscii(const char* data, int64_t len) {
    for (int64_t i = 0; i < len; ++i) {
        if (static_cast<unsigned char>(data[i]) >= 0x80) return false;
    }
    return true;
}

// Per Unicode UAX #29 GB3: CRLF is a single grapheme cluster even in pure ASCII.
int64_t countAsciiGraphemes(const char* data, int64_t len) {
    int64_t count = 0;
    for (int64_t i = 0; i < len; ++i) {
        if (data[i] == '\r' && i + 1 < len && data[i + 1] == '\n') {
            ++i; // Skip paired LF so CRLF counts as 1 cluster
        }
        ++count;
    }
    return count;
}

} // namespace

int64_t GraphemeUtils::countGraphemes(const QByteArray& utf8) {
    if (utf8.isEmpty()) return 0;
    if (isPureAscii(utf8.constData(), utf8.size())) {
        return countAsciiGraphemes(utf8.constData(), utf8.size());
    }
    return countGraphemes(QString::fromUtf8(utf8));
}

int64_t GraphemeUtils::countGraphemes(const QByteArray& utf8, const std::atomic<bool>& cancelled) {
    if (cancelled.load(std::memory_order_relaxed)) return -1;
    int64_t count = utf8.size();
    for (qsizetype i = 0; i < utf8.size(); ++i) {
        if ((i & 4095) == 0 && cancelled.load(std::memory_order_relaxed)) return -1;
        if (static_cast<unsigned char>(utf8[i]) >= 0x80)
            return countGraphemes(QString::fromUtf8(utf8), cancelled);
        if (i && utf8[i] == '\n' && utf8[i - 1] == '\r') --count;
    }
    return cancelled.load(std::memory_order_relaxed) ? -1 : count;
}

int64_t GraphemeUtils::countGraphemes(const QString& text, const std::atomic<bool>& cancelled) {
    if (cancelled.load(std::memory_order_relaxed)) return -1;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    int64_t count = 0;
    while (finder.toNextBoundary() != -1) {
        if ((count & 4095) == 0 && cancelled.load(std::memory_order_relaxed)) return -1;
        ++count;
    }
    return cancelled.load(std::memory_order_relaxed) ? -1 : count;
}

int64_t GraphemeUtils::countGraphemes(const QString& text) {
    if (text.isEmpty()) return 0;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    int64_t count = 0;
    while (finder.toNextBoundary() != -1) {
        ++count;
    }
    return count;
}

int64_t GraphemeUtils::utf8OffsetToGraphemeColumn(const QByteArray& lineUtf8, int64_t byteOffsetInLine) {
    int64_t clamped = std::clamp<int64_t>(byteOffsetInLine, 0, lineUtf8.size());
    while (clamped > 0 && clamped < lineUtf8.size() && (lineUtf8[clamped] & 0xc0) == 0x80) --clamped;
    if (clamped == 0) return 0;
    if (clamped < lineUtf8.size() && lineUtf8[clamped - 1] == '\r' && lineUtf8[clamped] == '\n') --clamped;
    if (clamped == lineUtf8.size()) return countGraphemes(lineUtf8);
    if (isPureAscii(lineUtf8.constData(), clamped + 1)) {
        return countAsciiGraphemes(lineUtf8.constData(), clamped);
    }
    // 字素边界依赖偏移处的后一个码位。只截取前缀会把组合字符或 ZWJ 序列拆成两列。
    auto end = clamped + 1;
    while (end < lineUtf8.size() && (lineUtf8[end] & 0xc0) == 0x80) ++end;
    const QString prefix = QString::fromUtf8(lineUtf8.constData(), end);
    return std::max<int64_t>(0, countGraphemes(prefix) - 1);
}

QVector<QString> GraphemeUtils::splitGraphemes(const QString& text) {
    QVector<QString> res;
    if (text.isEmpty()) return res;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    int prev = 0;
    while (true) {
        const int next = finder.toNextBoundary();
        if (next == -1) break;
        res.push_back(text.mid(prev, next - prev));
        prev = next;
    }
    return res;
}

QString GraphemeUtils::sliceFirstGraphemes(const QString& text, int maxGraphemes) {
    if (maxGraphemes <= 0 || text.isEmpty()) return {};
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    int count = 0;
    int endPos = 0;
    while (count < maxGraphemes) {
        const int next = finder.toNextBoundary();
        if (next == -1) return text;
        endPos = next;
        ++count;
    }
    return text.left(endPos);
}

QString GraphemeUtils::sliceLastGraphemes(const QString& text, int maxGraphemes) {
    if (maxGraphemes <= 0 || text.isEmpty()) return {};
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    finder.toEnd();
    int count = 0;
    int startPos = static_cast<int>(text.size());
    while (count < maxGraphemes) {
        const int prev = finder.toPreviousBoundary();
        if (prev == -1) return text;
        startPos = prev;
        ++count;
    }
    return text.mid(startPos);
}

} // namespace litetext
