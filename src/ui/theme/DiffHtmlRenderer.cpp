#include "DiffHtmlRenderer.h"
#include "core/text/DiffEngine.h"

namespace litetext {

namespace {

bool pollStop(const std::atomic<bool>* stop, qsizetype step) {
    return (step & 4095) == 0 && stop && stop->load(std::memory_order_relaxed);
}

QString escapeHtmlPreservingSpaces(const QString& s, const std::atomic<bool>* stop) {
    QString out;
    out.reserve(s.size() + 16);
    qsizetype step = 0;
    for (QChar ch : s) {
        if (pollStop(stop, step++)) return {};
        if (ch == QLatin1Char('&')) out += QStringLiteral("&amp;");
        else if (ch == QLatin1Char('<')) out += QStringLiteral("&lt;");
        else if (ch == QLatin1Char('>')) out += QStringLiteral("&gt;");
        else if (ch == QLatin1Char('\n')) out += QStringLiteral("<br/>");
        else if (ch == QLatin1Char('\r')) {
            if (step == s.size() || s.at(step) != QLatin1Char('\n')) out += QStringLiteral("<br/>");
        }
        else if (ch == QLatin1Char('\t')) out += QStringLiteral("&nbsp;&nbsp;&nbsp;&nbsp;");
        else if (ch == QLatin1Char(' ')) out += QStringLiteral("&nbsp;");
        else out += ch;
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

    for (const auto& seg : segs) {
        if (stop && stop->load(std::memory_order_relaxed)) return;
        const QString esc = escapeHtmlPreservingSpaces(seg.text, stop);
        if (stop && stop->load(std::memory_order_relaxed)) return;
        switch (seg.kind) {
        case DiffSegment::Kind::Equal:
            left += esc;
            right += esc;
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
    }

    const QString wrapStyle = QStringLiteral(
        "<div style='font-family:\"Cascadia Mono\",\"Consolas\",\"Microsoft YaHei UI\",monospace;"
        "font-size:12px;line-height:1.5;color:%1;white-space:pre-wrap;word-break:break-all;'>%2</div>");
    leftHtml = wrapStyle.arg(palette.textPrimary.name(), left);
    rightHtml = wrapStyle.arg(palette.textPrimary.name(), right);
}

} // namespace litetext
