#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

namespace litetext {

// Exact decimal sort key. Values that collide after conversion to double (for example
// integers above 2^53) must still compare by their decimal digits, never by rounded doubles.
struct DecimalKey {
    bool valid = false;
    bool negative = false;
    // Scientific exponent of the magnitude: value = digits * 10^(exponent - digits.size()).
    qint64 exponent = 0;
    // Significant digits without leading/trailing zeros; empty represents zero.
    QByteArray digits;

    int compareAbs(const DecimalKey& other) const {
        if (digits.isEmpty() || other.digits.isEmpty()) {
            if (digits.isEmpty() && other.digits.isEmpty()) return 0;
            return digits.isEmpty() ? -1 : 1;
        }
        if (exponent != other.exponent) return exponent < other.exponent ? -1 : 1;
        const int cmp = digits.compare(other.digits);
        return cmp < 0 ? -1 : cmp > 0 ? 1 : 0;
    }

    int compare(const DecimalKey& other) const {
        if (!valid || !other.valid) {
            if (valid == other.valid) return 0;
            return valid ? 1 : -1;
        }
        if (digits.isEmpty() && other.digits.isEmpty()) return 0;
        if (negative != other.negative) return negative ? -1 : 1;
        const int cmp = compareAbs(other);
        return negative ? -cmp : cmp;
    }
};

inline DecimalKey parseDecimalKey(const QString& text) {
    DecimalKey key;
    const QString value = text.trimmed();
    if (value.isEmpty()) return key;

    qsizetype i = 0;
    if (value.at(0) == QLatin1Char('+') || value.at(0) == QLatin1Char('-')) {
        key.negative = value.at(0) == QLatin1Char('-');
        ++i;
    }

    QByteArray digits;
    digits.reserve(value.size());
    bool sawDigit = false;
    bool sawPoint = false;
    qsizetype fractionalDigits = 0;
    for (; i < value.size(); ++i) {
        const QChar ch = value.at(i);
        if (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) {
            sawDigit = true;
            digits.append(char(ch.unicode()));
            if (sawPoint) ++fractionalDigits;
        } else if (ch == QLatin1Char('.') && !sawPoint) {
            sawPoint = true;
        } else {
            break;
        }
    }
    if (!sawDigit) return key;

    qint64 explicitExponent = 0;
    if (i < value.size() && (value.at(i) == QLatin1Char('e') || value.at(i) == QLatin1Char('E'))) {
        ++i;
        bool negativeExponent = false;
        if (i < value.size() && (value.at(i) == QLatin1Char('+') || value.at(i) == QLatin1Char('-'))) {
            negativeExponent = value.at(i) == QLatin1Char('-');
            ++i;
        }
        bool sawExponentDigit = false;
        qint64 magnitude = 0;
        for (; i < value.size(); ++i) {
            const QChar ch = value.at(i);
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) break;
            sawExponentDigit = true;
            if (magnitude < 1'000'000'000) magnitude = magnitude * 10 + (ch.unicode() - u'0');
        }
        if (!sawExponentDigit) return key;
        explicitExponent = negativeExponent ? -magnitude : magnitude;
    }
    if (i != value.size()) return key;

    qsizetype first = 0;
    while (first < digits.size() && digits.at(first) == '0') ++first;
    if (first == digits.size()) {
        // Canonical zero: "-0" and "0.000" share one key so ordering is stable and exact.
        key.valid = true;
        key.negative = false;
        key.exponent = 0;
        key.digits.clear();
        return key;
    }
    qsizetype last = digits.size();
    while (last > first && digits.at(last - 1) == '0') --last;

    key.valid = true;
    key.exponent = explicitExponent - qint64(fractionalDigits) + qint64(digits.size()) - qint64(first);
    key.digits = digits.mid(first, last - first);
    return key;
}

} // namespace litetext
