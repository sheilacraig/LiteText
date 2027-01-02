#include "DiffEngine.h"

#include <QHash>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <span>
#include <utility>

namespace litetext {
namespace {

struct Token {
    QStringView text;
    uint32_t id;
};
using Tokens = std::span<const Token>;
using Split = std::pair<qsizetype, qsizetype>;

bool stopped(const std::atomic<bool>* stop) {
    return stop && stop->load(std::memory_order_relaxed);
}

// 两侧共用字典，哈希碰撞由 QHash 校验原文，搜索内层只需比较整数。
QVector<Token> tokenize(const QString& text, bool byGrapheme, QHash<QStringView, uint32_t>& ids,
                        const std::atomic<bool>* stop) {
    QVector<Token> tokens;
    qsizetype start = 0;
    auto add = [&](qsizetype end) {
        const auto view = QStringView(text).sliced(start, end - start);
        auto& id = ids[view];
        if (!id) id = static_cast<uint32_t>(ids.size());
        tokens.append({view, id});
        start = end;
    };
    if (byGrapheme) {
        QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
        for (auto end = finder.toNextBoundary(); end >= 0; end = finder.toNextBoundary()) add(end);
    } else {
        for (qsizetype i = 0; i < text.size(); ++i) {
            if (!(i & 4095) && stopped(stop)) return {};
            if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            if (text[i] == '\n' || text[i] == '\r') add(i + 1);
        }
        if (start < text.size()) add(text.size());
    }
    return tokens;
}

// 双向 Myers 只保留当前两条搜索前沿。递归前释放前沿，差异过大时按整段显示。
std::optional<Split> bisect(Tokens a, Tokens b, const std::atomic<bool>* stop) {
    const auto n = std::ssize(a), m = std::ssize(b);
    const auto delta = n - m;
    constexpr qsizetype maxDistance = 2048;
    if (std::abs(delta) > maxDistance) return std::nullopt;
    const auto limit = std::min<qsizetype>(maxDistance / 2, (n + m + 1) / 2);
    const auto center = limit + 1;
    QVector<qsizetype> front(2 * limit + 3, -1), back(2 * limit + 3, -1);
    front[center + 1] = back[center + 1] = 0;
    for (qsizetype d = 0; d <= limit; ++d) {
        if (stopped(stop)) return std::nullopt;
        for (bool reverse : {false, true}) {
            auto& current = reverse ? back : front;
            const auto& other = reverse ? front : back;
            const auto otherDepth = reverse ? d : d - 1;
            for (auto k = -d; k <= d; k += 2) {
                const auto i = center + k;
                const bool takeUp = k == -d || (k != d && current[i - 1] < current[i + 1]);
                const auto prev = takeUp ? current[i + 1] : current[i - 1];
                if (prev < 0) {
                    current[i] = -1;
                    continue;
                }
                auto x = takeUp ? prev : prev + 1;
                auto y = x - k;
                if (x < 0 || y < 0 || x > n || y > m) {
                    current[i] = -1;
                    continue;
                }
                while (x < n && y < m && a[reverse ? n - 1 - x : x].id == b[reverse ? m - 1 - y : y].id) {
                    if (!(x & 4095) && stopped(stop)) return std::nullopt;
                    ++x;
                    ++y;
                }
                current[i] = x;
                const auto opposite = delta - k;
                if (std::abs(delta) % 2 == (reverse ? 0 : 1) && std::abs(opposite) <= otherDepth &&
                    other[center + opposite] >= n - x) {
                    return reverse ? Split{n - x, m - y} : Split{x, y};
                }
            }
        }
    }
    return std::nullopt;
}

void compare(Tokens a, Tokens b, QVector<DiffSegment>& out, const std::atomic<bool>* stop) {
    using Kind = DiffSegment::Kind;
    if (stopped(stop)) return;
    auto append = [&](Kind kind, Tokens run) {
        if (run.empty()) return;
        const auto begin = run.front().text.begin();
        const QStringView text(begin, run.back().text.end() - begin);
        if (!out.isEmpty() && out.last().kind == kind) out.last().text += text;
        else out.append({kind, text.toString()});
    };
    size_t prefix = 0;
    while (prefix < a.size() && prefix < b.size() && a[prefix].id == b[prefix].id) {
        if (!(prefix & 4095) && stopped(stop)) return;
        ++prefix;
    }
    append(Kind::Equal, a.first(prefix));
    a = a.subspan(prefix);
    b = b.subspan(prefix);
    size_t suffix = 0;
    while (suffix < a.size() && suffix < b.size() && a[a.size() - 1 - suffix].id == b[b.size() - 1 - suffix].id) {
        if (!(suffix & 4095) && stopped(stop)) return;
        ++suffix;
    }
    const auto tail = a.last(suffix);
    a = a.first(a.size() - suffix);
    b = b.first(b.size() - suffix);
    const auto split = a.empty() || b.empty() ? std::nullopt : bisect(a, b, stop);
    if (stopped(stop)) return;
    if (split && (split->first || split->second) &&
        (split->first < std::ssize(a) || split->second < std::ssize(b))) {
        const auto [x, y] = *split;
        compare(a.first(x), b.first(y), out, stop);
        compare(a.subspan(x), b.subspan(y), out, stop);
    } else {
        append(Kind::Delete, a);
        append(Kind::Insert, b);
    }
    append(Kind::Equal, tail);
}

} // namespace

QVector<DiffSegment> DiffEngine::compute(const QString& original, const QString& suggested,
                                         const std::atomic<bool>* stop) {
    if (stopped(stop)) return {};
    if (original == suggested) {
        return original.isEmpty() ? QVector<DiffSegment>{}
                                  : QVector<DiffSegment>{{DiffSegment::Kind::Equal, original}};
    }
    const bool byGrapheme = original.size() <= 3000 && suggested.size() <= 3000;
    QHash<QStringView, uint32_t> ids;
    const auto a = tokenize(original, byGrapheme, ids, stop);
    const auto b = tokenize(suggested, byGrapheme, ids, stop);
    QVector<DiffSegment> result;
    compare(a, b, result, stop);
    if (stopped(stop)) return {};
    return result;
}

} // namespace litetext
