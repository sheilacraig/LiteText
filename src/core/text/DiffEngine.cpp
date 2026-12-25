#include "DiffEngine.h"
#include "GraphemeUtils.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

namespace litetext {

namespace {

bool isStopped(const std::atomic<bool>* stop, qsizetype step) {
    return (step & 4095) == 0 && stop && stop->load(std::memory_order_relaxed);
}

template <typename Token>
QVector<DiffSegment> lcsDiffTokens(const QVector<Token>& a,
                                   const QVector<Token>& b,
                                   const std::function<QString(const Token&)>& toStr,
                                   const std::atomic<bool>* stop) {
    const qsizetype n = a.size();
    const qsizetype m = b.size();

    qsizetype prefix = 0;
    while (prefix < n && prefix < m && a[prefix] == b[prefix]) {
        if (isStopped(stop, prefix)) return {};
        ++prefix;
    }
    qsizetype suffix = 0;
    while (suffix < (n - prefix) && suffix < (m - prefix) &&
           a[n - 1 - suffix] == b[m - 1 - suffix]) {
        if (isStopped(stop, suffix)) return {};
        ++suffix;
    }

    QVector<DiffSegment> out;
    auto pushSeg = [&](DiffSegment::Kind kind, const QString& text) {
        if (text.isEmpty()) return;
        if (!out.isEmpty() && out.last().kind == kind) {
            out.last().text += text;
        } else {
            out.push_back({kind, text});
        }
    };

    for (qsizetype i = 0; i < prefix; ++i) {
        if (isStopped(stop, i)) return {};
        pushSeg(DiffSegment::Kind::Equal, toStr(a[i]));
    }

    const qsizetype midN = n - prefix - suffix;
    const qsizetype midM = m - prefix - suffix;

    if (midN == 0) {
        for (qsizetype j = 0; j < midM; ++j) {
            if (isStopped(stop, j)) return {};
            pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j]));
        }
    } else if (midM == 0) {
        for (qsizetype i = 0; i < midN; ++i) {
            if (isStopped(stop, i)) return {};
            pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i]));
        }
    } else if (midN > 9'000'000 / midM || midN > 65535 || midM > 65535) {
        for (qsizetype i = 0; i < midN; ++i) {
            if (isStopped(stop, i)) return {};
            pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i]));
        }
        for (qsizetype j = 0; j < midM; ++j) {
            if (isStopped(stop, j)) return {};
            pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j]));
        }
    } else {
        std::vector<uint16_t> dp(static_cast<size_t>(midN + 1) * static_cast<size_t>(midM + 1), 0);
        auto at = [&](qsizetype i, qsizetype j) -> uint16_t& {
            return dp[static_cast<size_t>(i) * static_cast<size_t>(midM + 1) + static_cast<size_t>(j)];
        };

        for (qsizetype i = midN - 1; i >= 0; --i) {
            if (stop && stop->load(std::memory_order_relaxed)) return {};
            for (qsizetype j = midM - 1; j >= 0; --j) {
                if (a[prefix + i] == b[prefix + j]) {
                    at(i, j) = at(i + 1, j + 1) + 1;
                } else {
                    at(i, j) = std::max(at(i + 1, j), at(i, j + 1));
                }
            }
        }

        qsizetype i = 0, j = 0, steps = 0;
        while (i < midN && j < midM) {
            if (isStopped(stop, ++steps)) return {};
            if (a[prefix + i] == b[prefix + j]) {
                pushSeg(DiffSegment::Kind::Equal, toStr(a[prefix + i]));
                ++i; ++j;
            } else if (at(i + 1, j) >= at(i, j + 1)) {
                pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i]));
                ++i;
            } else {
                pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j]));
                ++j;
            }
        }
        while (i < midN) {
            if (isStopped(stop, ++steps)) return {};
            pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i]));
            ++i;
        }
        while (j < midM) {
            if (isStopped(stop, ++steps)) return {};
            pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j]));
            ++j;
        }
    }

    for (qsizetype i = n - suffix; i < n; ++i) {
        if (isStopped(stop, i)) return {};
        pushSeg(DiffSegment::Kind::Equal, toStr(a[i]));
    }
    return out;
}

} // namespace

QVector<DiffSegment> DiffEngine::compute(const QString& original, const QString& suggested,
                                         const std::atomic<bool>* stop) {
    if (stop && stop->load(std::memory_order_relaxed)) return {};
    if (original == suggested) {
        return original.isEmpty()
            ? QVector<DiffSegment>{}
            : QVector<DiffSegment>{{DiffSegment::Kind::Equal, original}};
    }
    if (original.size() <= 3000 && suggested.size() <= 3000) {
        const auto a = GraphemeUtils::splitGraphemes(original);
        const auto b = GraphemeUtils::splitGraphemes(suggested);
        return lcsDiffTokens<QString>(a, b, [](const QString& s) { return s; }, stop);
    }
    auto splitKeepNewline = [stop](const QString& s) {
        QVector<QString> lines;
        qsizetype start = 0;
        for (qsizetype i = 0; i < s.size(); ++i) {
            if (isStopped(stop, i)) return QVector<QString>{};
            if (s[i] == QLatin1Char('\n') || s[i] == QLatin1Char('\r')) {
                if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
                lines.push_back(s.mid(start, i - start + 1));
                start = i + 1;
            }
        }
        if (start < s.size()) lines.push_back(s.mid(start));
        return lines;
    };
    const auto a = splitKeepNewline(original);
    const auto b = splitKeepNewline(suggested);
    if (stop && stop->load(std::memory_order_relaxed)) return {};
    return lcsDiffTokens<QString>(a, b, [](const QString& s) { return s; }, stop);
}

} // namespace litetext
