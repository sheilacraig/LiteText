#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <cstdint>
#include <atomic>

namespace litetext {

// Unicode Grapheme Cluster utilities (UAX #29 consistent across ASCII fast path and full Unicode).
class GraphemeUtils {
public:
    static int64_t countGraphemes(const QByteArray& utf8);
    static int64_t countGraphemes(const QByteArray& utf8, const std::atomic<bool>& cancelled);
    static int64_t countGraphemes(const QString& text);
    static int64_t countGraphemes(const QString& text, const std::atomic<bool>& cancelled);
    static int64_t utf8OffsetToGraphemeColumn(const QByteArray& lineUtf8, int64_t byteOffsetInLine);
    static QVector<QString> splitGraphemes(const QString& text);

    // Surrogate-pair & grapheme-boundary safe slicing (never splits CJK Ext-B or Emoji sequences)
    static QString sliceFirstGraphemes(const QString& text, int maxGraphemes);
    static QString sliceLastGraphemes(const QString& text, int maxGraphemes);
};

} // namespace litetext
