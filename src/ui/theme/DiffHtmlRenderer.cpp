#include "DiffHtmlRenderer.h"
#include "core/text/DiffEngine.h"

namespace litetext {

namespace {

bool pollStop(const std::atomic<bool>* stop, qsizetype step) {
    return (step & 4095) == 0 && stop && stop->load(std::memory_order_relaxed);
}

QString escapeHtmlPreservingSpaces(const QString& s, bool previousCr, const std::atomic<bool>* stop) {
    QString out;
    out.reserve(s.size() + 16);
    qsizetype step = 0;
    for (QChar ch : s) {
        if (pollStop(stop, step++)) return {};
        if (ch == QLatin1Char('&')) out += QStringLiteral("&amp;");
        else if (ch == QLatin1Char('<')) out += QStringLiteral("&lt;");
        else if (ch == QLatin1Char('>')) out += QStringLiteral("&gt;");
        else if (ch == '\r' || ch == '\n') {
            if (ch != '\n' || !previousCr) out += QStringLiteral("<br/>");
        }
        else if (ch == '\t') out += QStringLiteral("    ");
        else out += ch;
        previousCr = ch == '\r';
    }
    return out;
}

} // namespace

void DiffHtmlRenderer::renderSideBySide(const QString& original,
                                        const QString& suggested,
                                        const ThemePalette& palette,
                                        QString& leftHtml,
                                        QString& rightHtml,
                                        const std::atomic<bool>* stop) {
    leftHtml.clear();
    rightHtml.clear();
    const auto segs = DiffEngine::compute(original, suggested, stop);
    if (stop && stop->load(std::memory_order_relaxed)) return;
    QString left;
    QString right;
    left.reserve(original.size() * 2 + 64);
    right.reserve(suggested.size() * 2 + 64);

    bool leftCr = false, rightCr = false;
    for (const auto& seg : segs) {
        if (stop && stop->load(std::memory_order_relaxed)) return;
        const bool insert = seg.kind == DiffSegment::Kind::Insert;
        const QString esc = escapeHtmlPreservingSpaces(seg.text, insert ? rightCr : leftCr, stop);
        if (stop && stop->load(std::memory_order_relaxed)) return;
        switch (seg.kind) {
        case DiffSegment::Kind::Equal:
            left += esc;
            if (leftCr != rightCr && seg.text.startsWith('\n')) {
                const QString rightEsc = escapeHtmlPreservingSpaces(seg.text, rightCr, stop);
                if (stop && stop->load(std::memory_order_relaxed)) return;
                right += rightEsc;
            } else {
                right += esc;
            }
            break;
        case DiffSegment::Kind::Delete:
            left += QStringLiteral(
                "<span style='background-color:%1;color:%2;text-decoration:line-through;'>%3</span>")
                .arg(palette.diffDeleteBg.name(), palette.diffDeleteFg.name(), esc);
            break;
        case DiffSegment::Kind::Insert:
            right += QStringLiteral(
                "<span style='background-color:%1;color:%2;font-weight:600;'>%3</span>")
                .arg(palette.diffInsertBg.name(), palette.diffInsertFg.name(), esc);
            break;
        }
        if (!insert) leftCr = seg.text.endsWith('\r');
        if (seg.kind != DiffSegment::Kind::Delete) rightCr = seg.text.endsWith('\r');
    }

    const QString wrapStyle = QStringLiteral(
        "<div style='font-family:\"Cascadia Mono\",\"Consolas\",\"Microsoft YaHei UI\",monospace;"
        "font-size:12px;line-height:1.5;color:%1;white-space:pre-wrap;word-break:break-all;'>%2</div>");
    leftHtml = wrapStyle.arg(palette.textPrimary.name(), left);
    rightHtml = wrapStyle.arg(palette.textPrimary.name(), right);
}

} // namespace litetext
