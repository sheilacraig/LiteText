#pragma once
#include "core/document/FileMetadata.h"
#include <QRegularExpression>
#include <QSet>
#include <atomic>
#include <functional>
namespace litetext::data {
enum class Mode { Regex, Rules, Filter, Fuzzy, Frequency, Convert, Extract };
struct Query {
    Mode mode = Mode::Regex;
    QString pattern, replacement, encoding;
    bool sensitive = true, exclude = false, any = false;
    int distance = 1;
};
struct Hit {
    qsizetype pos = 0, len = 0, line = 1;
    QString before, after;
    qint64 byteStart = -1, byteEnd = -1;
};
struct Edit {
    qint64 start, end;
    QByteArray bytes;
};
struct RegexPreview {
    QVector<Edit> edits;
    std::function<void(Hit)> first;
};
struct Result {
    QString error, output;
    QVector<Hit> hits;
    qint64 count = 0;
    bool changed = false;
};
struct Source {
    QString text, error;
    EncodingInfo encoding;
    FileDiskMeta disk;
};
struct FilterCondition {
    QRegularExpression expression;
    QString literal;
};
using CompiledFilter = QVector<QVector<FilterCondition>>;
Source loadText(const QString& path, const std::atomic<bool>& stop);
Source loadMatchingLines(const QString& path, const QString& literal, qsizetype maxBytes, const std::atomic<bool>& stop);
QString expandReplacement(const QString& value, const QRegularExpressionMatch& match, QString& error);
bool streamReplacement(const QString& value, const QRegularExpressionMatch& match, QString& error,
                       const std::function<bool(QStringView)>& write);
bool compileFilter(const Query& query, CompiledFilter& out, QString& error);
bool matchFilter(QStringView line, const CompiledFilter& levels, bool any, QString& error);
void indexHitOffsets(const QString& text, QVector<Hit>& hits, const std::atomic<bool>& stop);
Result analyze(const QString& text, const Query& query, const std::atomic<bool>& stop, int limit = 5000,
               const QSet<int>& skipped = {}, RegexPreview* preview = nullptr);
QString formatText(const QString& text, bool xml, QString& error,
                   const std::atomic<bool>* stop = nullptr, const QString& eol = QStringLiteral("\n"));
struct FilePreview {
    QString path, error, encoding;
    FileDiskMeta disk;
    QVector<Hit> hits;
    qint64 count = 0;
    bool changed = false;
};
void scanDirectory(const QString& dir, const QStringList& masks, const QStringList& exclude, const Query& query,
                   const std::atomic<bool>& stop, const std::function<void(FilePreview)>& publish);
QString applyFile(const FilePreview& file, const Query& query, const QSet<int>& skipped, const std::atomic<bool>& stop,
                  const std::atomic<bool>* opened = nullptr);
} // namespace litetext::data
