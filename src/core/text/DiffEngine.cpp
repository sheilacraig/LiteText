#include "DiffEngine.h"
#include "GraphemeUtils.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

namespace litetext {

namespace {

template <typename Token>
QVector<DiffSegment> lcsDiffTokens(const QVector<Token>& a,
                                   const QVector<Token>& b,
                                   const std::function<QString(const Token&)>& toStr,
                                   const std::atomic<bool>* stop) {
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());

    int prefix = 0;
    while (prefix < n && prefix < m && a[prefix] == b[prefix]) {
        ++prefix;
    }
    int suffix = 0;
    while (suffix < (n - prefix) && suffix < (m - prefix) &&
           a[n - 1 - suffix] == b[m - 1 - suffix]) {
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

    for (int i = 0; i < prefix; ++i) pushSeg(DiffSegment::Kind::Equal, toStr(a[i]));

    const int midN = n - prefix - suffix;
    const int midM = m - prefix - suffix;

    if (midN == 0) {
        for (int j = 0; j < midM; ++j) pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j]));
    } else if (midM == 0) {
        for (int i = 0; i < midN; ++i) pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i]));
    } else if (static_cast<int64_t>(midN) * midM > 2'500'000) {
        for (int i = 0; i < midN; ++i) pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i]));
        for (int j = 0; j < midM; ++j) pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j]));
    } else {
        std::vector<uint32_t> dp(static_cast<size_t>(midN + 1) * (midM + 1), 0);
        auto at = [&](int i, int j) -> uint32_t& {
            return dp[static_cast<size_t>(i) * (midM + 1) + j];
        };

        for (int i = midN - 1; i >= 0; --i) {
            if (stop && stop->load(std::memory_order_relaxed)) return {};
            for (int j = midM - 1; j >= 0; --j) {
                if (a[prefix + i] == b[prefix + j]) {
                    at(i, j) = at(i + 1, j + 1) + 1;
                } else {
                    at(i, j) = std::max(at(i + 1, j), at(i, j + 1));
                }
            }
        }

        int i = 0, j = 0;
        while (i < midN && j < midM) {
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
        while (i < midN) { pushSeg(DiffSegment::Kind::Delete, toStr(a[prefix + i])); ++i; }
        while (j < midM) { pushSeg(DiffSegment::Kind::Insert, toStr(b[prefix + j])); ++j; }
    }

    for (int i = n - suffix; i < n; ++i) pushSeg(DiffSegment::Kind::Equal, toStr(a[i]));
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
        int start = 0;
        for (int i = 0; i < s.size(); ++i) {
            if ((i & 4095) == 0 && stop && stop->load(std::memory_order_relaxed)) return QVector<QString>{};
            if (s[i] == QLatin1Char('\n')) {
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
