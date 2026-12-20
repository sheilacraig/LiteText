#pragma once
#include <QByteArray>
#include <QString>
#include <atomic>

namespace litetext {
enum class TextAction {
    TrimStart, TrimEnd, Trim, Empty, Unique, Duplicate, Dedupe, Asc, Desc, Filter, Exclude,
    CrLf, Lf, Cr, NFC, NFD, NFKC, NFKD, Wide, Narrow, Upper, Lower,
    Escape, Unescape, Entities, Unentities, Url, Unurl, Base64, Unbase64, Validate, Statistics, Spell
};

struct TextResult {
    QByteArray bytes;
    QString error;
    QString report;
    qint64 affected = 0;
};
TextResult transformText(const QByteArray& input, TextAction action, const QString& parameter,
                         const std::atomic<bool>& stop);
} // namespace litetext
