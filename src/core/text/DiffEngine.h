#pragma once

#include <QString>
#include <QVector>
#include <atomic>

namespace litetext {

struct DiffSegment {
    enum class Kind { Equal, Delete, Insert };
    Kind kind = Kind::Equal;
    QString text;
};

// Pure data diff engine (grapheme-level LCS for short/medium CJK text, line-level fallback for large blocks).
// Rendering (HTML/CSS/colors) intentionally lives in the UI layer (DiffHtmlRenderer).
class DiffEngine {
public:
    // 若 stop 在计算期间被置为 true，会尽快中止并返回空列表 {}；调用方应自行检查 *stop 以区分“空输入”与“已取消”。
    static QVector<DiffSegment> compute(const QString& original, const QString& suggested,
                                        const std::atomic<bool>* stop = nullptr);
};

} // namespace litetext
