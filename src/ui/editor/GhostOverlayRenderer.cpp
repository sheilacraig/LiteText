#include "GhostOverlayRenderer.h"

#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QRect>
#include <QStringList>
#include <algorithm>

namespace litetext {

void GhostOverlayRenderer::set(const QString& text, uint64_t version, int64_t caretPos) {
    m_text = text;
    m_version = version;
    m_caretPos = caretPos;
}

bool GhostOverlayRenderer::clear() {
    if (m_text.isEmpty()) return false;
    m_text.clear();
    m_version = 0;
    m_caretPos = -1;
    return true;
}

void GhostOverlayRenderer::paint(QPainter& painter,
                                 int viewportWidth,
                                 int caretX,
                                 int caretY,
                                 int lineHeight,
                                 bool atLineEnd,
                                 const QString& fontFamily,
                                 int fontSizePt,
                                 const ThemePalette& palette) const {
    if (m_text.isEmpty()) return;

    painter.setRenderHint(QPainter::TextAntialiasing, true);

    QFont ghostFont(fontFamily, fontSizePt);
    ghostFont.setStyleHint(QFont::Monospace);
    painter.setFont(ghostFont);
    const QFontMetrics fm(ghostFont);

    const QStringList lines = m_text.split(QLatin1Char('\n'));
    const QString& firstLine = lines.first();

    if (atLineEnd && lines.size() == 1) {
        painter.setPen(palette.editorGhostFg);
        painter.drawText(caretX + 2, caretY + fm.ascent() + 1, firstLine);
        return;
    }

    const int maxLines = std::min<int>(static_cast<int>(lines.size()), 5);
    int maxW = 0;
    for (int i = 0; i < maxLines; ++i) {
        maxW = std::max(maxW, fm.horizontalAdvance(lines[i]));
    }
    const int boxW = std::min(viewportWidth - caretX - 16, std::max(60, maxW + 16));
    const int boxH = maxLines * lineHeight + 10;
    const int boxY = atLineEnd ? caretY : (caretY + lineHeight + 2);
    if (boxW <= 16) return;
    const QRect boxRect(std::max(4, caretX), boxY, boxW, boxH);

    painter.fillRect(boxRect, palette.editorGhostBoxBg);
    painter.setPen(palette.border);
    painter.drawRect(boxRect);

    painter.setClipRect(boxRect.adjusted(4, 1, -4, -1), Qt::IntersectClip);
    painter.setPen(palette.editorGhostBoxFg);
    for (int i = 0; i < maxLines; ++i) {
        painter.drawText(boxRect.left() + 8, boxRect.top() + 4 + i * lineHeight + fm.ascent(), lines[i]);
    }
}

} // namespace litetext
