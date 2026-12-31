#include "GhostOverlayRenderer.h"

#include <QFont>
#include <QFontMetrics>
#include <QPainter>
#include <QRect>
#include <QStringList>
#include <algorithm>

namespace litetext {

void GhostOverlayRenderer::set(const QString& text, uint64_t version, int64_t caretPos) {
    m_text = QString(text).replace("\r\n", "\n").replace('\r', '\n');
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

    const QRect visible = painter.clipBoundingRect().toAlignedRect();
    if (atLineEnd && lines.size() == 1 && caretX + fm.horizontalAdvance(firstLine) + 2 <= viewportWidth &&
        caretY + lineHeight <= visible.bottom() + 1) {
        painter.setPen(palette.editorGhostFg);
        painter.drawText(caretX + 2, caretY + fm.ascent() + 1, firstLine);
        return;
    }

    const int maxLines = std::min<int>(static_cast<int>(lines.size()), 5);
    int maxW = 0;
    for (int i = 0; i < maxLines; ++i) {
        maxW = std::max(maxW, fm.horizontalAdvance(lines[i]));
    }
    const int boxW = std::min(visible.width() - 4, std::max(60, maxW + 16));
    const int boxH = maxLines * lineHeight + 10;
    if (boxW <= 16) return;
    int boxY = caretY + lineHeight + 2;
    if (boxY + boxH > visible.bottom()) boxY = std::max(visible.top(), caretY - boxH - 2);
    const int boxX = std::clamp(caretX, visible.left(), visible.right() - boxW - 1);
    const QRect boxRect(boxX, boxY, boxW, boxH);

    painter.fillRect(boxRect, palette.editorGhostBoxBg);
    painter.setPen(palette.border);
    painter.drawRect(boxRect);

    painter.setClipRect(boxRect.adjusted(4, 1, -4, -1), Qt::IntersectClip);
    painter.setPen(palette.editorGhostBoxFg);
    for (int i = 0; i < maxLines; ++i) {
        painter.drawText(boxRect.left() + 8, boxRect.top() + 4 + i * lineHeight + fm.ascent(),
                         fm.elidedText(lines[i], Qt::ElideRight, boxW - 16));
    }
}

} // namespace litetext
