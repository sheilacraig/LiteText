#include "IconPainters.h"
#include <QFont>
#include <QPainterPath>
#include <QtMath>
#include <cmath>

namespace litetext::icons {

bool paintAiIcons(QPainter& p, IconId id, const ThemePalette& c) {
    switch (id) {
    case IconId::AiSparkle:
        drawSparkle(p, 11.0, 12.0, 7.8, c.iconViolet);
        drawSparkle(p, 18.5, 5.5, 3.2, c.accent);
        return true;
    case IconId::AiChat: {
        QPainterPath bubble;
        bubble.addRoundedRect(QRectF(3.0, 4.5, 16.5, 12.5), 3.0, 3.0);
        p.setBrush(c.iconVioletTint);
        p.setPen(makePen(c.iconViolet, 1.6));
        p.drawPath(bubble);
        QPainterPath tail;
        tail.moveTo(6.5, 17.0);
        tail.lineTo(5.5, 20.5);
        tail.lineTo(10.5, 17.0);
        p.drawPath(tail);
        p.setPen(makePen(c.iconInk, 1.4));
        p.drawLine(QPointF(6.5, 9.2), QPointF(14.5, 9.2));
        p.drawLine(QPointF(6.5, 12.6), QPointF(12.2, 12.6));
        drawSparkle(p, 19.0, 5.5, 3.6, c.iconViolet);
        return true;
    }
    case IconId::AiSidebar: {
        p.setBrush(c.iconPageFill);
        p.setPen(makePen(c.iconInk, 1.55));
        p.drawRoundedRect(QRectF(2.5, 4.0, 19.0, 16.0), 2.2, 2.2);
        p.setBrush(c.iconVioletTint);
        p.setPen(Qt::NoPen);
        p.drawRect(QRectF(13.5, 4.8, 7.2, 14.4));
        p.setPen(makePen(c.iconInk, 1.4));
        p.drawLine(QPointF(13.5, 4.0), QPointF(13.5, 20.0));
        p.setPen(makePen(c.iconMuted, 1.3));
        p.drawLine(QPointF(5.0, 8.5), QPointF(11.0, 8.5));
        p.drawLine(QPointF(5.0, 12.0), QPointF(10.0, 12.0));
        p.drawLine(QPointF(5.0, 15.5), QPointF(11.0, 15.5));
        drawSparkle(p, 17.3, 12.0, 3.3, c.iconViolet);
        return true;
    }
    case IconId::AiProofread: {
        p.setPen(makePen(c.iconInk, 1.65));
        p.drawLine(QPointF(3.5, 6.5), QPointF(15.0, 6.5));
        p.drawLine(QPointF(3.5, 11.0), QPointF(12.5, 11.0));
        p.drawLine(QPointF(3.5, 15.5), QPointF(10.0, 15.5));
        p.setPen(makePen(c.successHover, 2.1));
        p.drawLine(QPointF(11.5, 17.2), QPointF(14.5, 20.2));
        p.drawLine(QPointF(14.5, 20.2), QPointF(20.5, 13.5));
        drawSparkle(p, 19.0, 5.8, 3.5, c.iconViolet);
        return true;
    }
    case IconId::AiRewrite: {
        p.setBrush(c.accentTint);
        p.setPen(makePen(c.iconInk, 1.55));
        QPainterPath pen;
        pen.moveTo(4.0, 20.0);
        pen.lineTo(5.8, 14.5);
        pen.lineTo(15.5, 4.8);
        pen.lineTo(19.2, 8.5);
        pen.lineTo(9.5, 18.2);
        pen.closeSubpath();
        p.drawPath(pen);
        p.setPen(makePen(c.iconViolet, 1.5));
        p.drawLine(QPointF(13.0, 7.3), QPointF(16.7, 11.0));
        drawSparkle(p, 7.0, 6.5, 3.4, c.iconViolet);
        drawSparkle(p, 19.0, 17.5, 2.6, c.accent);
        return true;
    }
    case IconId::AiTranslate: {
        p.setBrush(c.accentTint);
        p.setPen(makePen(c.accent, 1.35));
        p.drawRoundedRect(QRectF(2.5, 3.0, 11.5, 11.5), 2.4, 2.4);
        p.setBrush(c.iconVioletTint);
        p.setPen(makePen(c.iconViolet, 1.35));
        p.drawRoundedRect(QRectF(10.0, 9.5, 11.5, 11.5), 2.4, 2.4);
        QFont font(QStringLiteral("Microsoft YaHei UI"));
        font.setPixelSize(10);
        font.setBold(true);
        p.setFont(font);
        p.setPen(c.accent);
        p.drawText(QRectF(2.5, 3.0, 11.5, 11.5), Qt::AlignCenter, QStringLiteral("文"));
        font.setFamily(QStringLiteral("Segoe UI"));
        p.setFont(font);
        p.setPen(c.iconViolet);
        p.drawText(QRectF(10.0, 9.5, 11.5, 11.5), Qt::AlignCenter, QStringLiteral("A"));
        return true;
    }
    case IconId::AiSummarize: {
        p.setPen(makePen(c.iconMuted, 1.5));
        p.drawLine(QPointF(3.5, 5.5), QPointF(15.5, 5.5));
        p.drawLine(QPointF(3.5, 9.0), QPointF(14.0, 9.0));
        p.setBrush(c.accent);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(4.8, 14.5), 1.4, 1.4);
        p.drawEllipse(QPointF(4.8, 18.8), 1.4, 1.4);
        p.setPen(makePen(c.iconInk, 1.7));
        p.drawLine(QPointF(8.2, 14.5), QPointF(18.5, 14.5));
        p.drawLine(QPointF(8.2, 18.8), QPointF(15.5, 18.8));
        drawSparkle(p, 19.0, 6.2, 3.5, c.iconViolet);
        return true;
    }
    case IconId::AiExplainCode: {
        p.setPen(makePen(c.accent, 1.8));
        p.drawLine(QPointF(7.5, 8.5), QPointF(3.5, 12.5));
        p.drawLine(QPointF(3.5, 12.5), QPointF(7.5, 16.5));
        p.drawLine(QPointF(16.5, 8.5), QPointF(20.5, 12.5));
        p.drawLine(QPointF(20.5, 12.5), QPointF(16.5, 16.5));
        p.setPen(makePen(c.iconInk, 1.65));
        p.drawLine(QPointF(13.5, 7.5), QPointF(10.5, 17.5));
        drawSparkle(p, 19.0, 5.5, 3.2, c.iconViolet);
        return true;
    }
    case IconId::AiRegex: {
        p.setBrush(c.iconInk);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(6.0, 16.5), 2.1, 2.1);
        p.setPen(makePen(c.accent, 1.9));
        const QPointF center(14.5, 13.0);
        p.drawLine(QPointF(center.x(), center.y() - 4.5), QPointF(center.x(), center.y() + 4.5));
        p.drawLine(QPointF(center.x() - 3.9, center.y() - 2.2), QPointF(center.x() + 3.9, center.y() + 2.2));
        p.drawLine(QPointF(center.x() - 3.9, center.y() + 2.2), QPointF(center.x() + 3.9, center.y() - 2.2));
        drawSparkle(p, 19.2, 5.5, 3.2, c.iconViolet);
        return true;
    }
    case IconId::AiInlineComplete: {
        p.setPen(makePen(c.iconInk, 1.8));
        p.drawLine(QPointF(3.0, 14.0), QPointF(7.5, 14.0));
        p.setPen(makePen(c.accent, 2.0));
        p.drawLine(QPointF(10.0, 8.0), QPointF(10.0, 19.0));
        QPen ghostPen(c.iconMuted, 1.4, Qt::DashLine);
        p.setPen(ghostPen);
        p.setBrush(c.surfaceBg);
        p.drawRoundedRect(QRectF(12.2, 10.5, 9.0, 6.5), 2.0, 2.0);
        drawSparkle(p, 18.5, 5.5, 3.4, c.iconViolet);
        return true;
    }
    default:
        return false;
    }
}

namespace {

void paintGear(QPainter& p, const QPointF& center, qreal innerR, qreal outerR, qreal holeR,
               const QColor& ink, const QColor& pageFill, const QColor& holeFill, const QColor& holeStroke) {
    p.setPen(makePen(ink, 1.65));
    p.setBrush(Qt::NoBrush);
    for (int i = 0; i < 8; ++i) {
        const qreal ang = qDegreesToRadians(i * 45.0);
        const QPointF p1(center.x() + std::cos(ang) * innerR, center.y() + std::sin(ang) * innerR);
        const QPointF p2(center.x() + std::cos(ang) * outerR, center.y() + std::sin(ang) * outerR);
        p.drawLine(p1, p2);
    }
    p.setBrush(pageFill);
    p.drawEllipse(center, innerR, innerR);
    p.setBrush(holeFill);
    p.setPen(makePen(holeStroke, 1.5));
    p.drawEllipse(center, holeR, holeR);
}

} // namespace

void paintActionAndSettingsIcons(QPainter& p, IconId id, const ThemePalette& c) {
    switch (id) {
    case IconId::Preferences:
        paintGear(p, QPointF(12.0, 12.0), 6.0, 8.6, 2.7, c.iconInk, c.iconPageFill, c.accentTint, c.accent);
        break;
    case IconId::AiSettings:
        paintGear(p, QPointF(11.5, 12.5), 5.8, 8.0, 2.5, c.iconInk, c.iconPageFill, c.iconVioletTint, c.iconViolet);
        drawSparkle(p, 19.5, 5.0, 3.0, c.iconViolet);
        break;
    case IconId::AiTemplates:
        p.setBrush(c.iconPageFill);
        p.setPen(makePen(c.iconMuted, 1.4));
        p.drawRoundedRect(QRectF(3.5, 4.0, 13.5, 12.5), 2.0, 2.0);
        p.setBrush(c.iconVioletTint);
        p.setPen(makePen(c.iconInk, 1.5));
        p.drawRoundedRect(QRectF(6.5, 7.5, 14.0, 12.5), 2.0, 2.0);
        p.setPen(makePen(c.iconInk, 1.4));
        p.drawLine(QPointF(9.5, 12.0), QPointF(17.5, 12.0));
        p.drawLine(QPointF(9.5, 15.5), QPointF(15.0, 15.5));
        drawSparkle(p, 19.0, 5.5, 3.2, c.iconViolet);
        break;
    case IconId::Stop:
        p.setBrush(c.dangerTint);
        p.setPen(makePen(c.danger, 1.65));
        p.drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
        p.setBrush(c.danger);
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(QRectF(8.5, 8.5, 7.0, 7.0), 1.4, 1.4);
        break;
    case IconId::Retry:
        p.setPen(makePen(c.accent, 1.8));
        p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(4.5, 4.5, 15.0, 15.0), 35 * 16, 290 * 16);
        p.drawLine(QPointF(17.2, 4.8), QPointF(18.5, 9.2));
        p.drawLine(QPointF(18.5, 9.2), QPointF(14.0, 9.0));
        break;
    case IconId::ApplyCheck:
        p.setBrush(c.successTint);
        p.setPen(makePen(c.successHover, 1.7));
        p.drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
        p.setPen(makePen(c.successHover, 2.1));
        p.drawLine(QPointF(8.0, 12.2), QPointF(10.8, 15.2));
        p.drawLine(QPointF(10.8, 15.2), QPointF(16.5, 9.2));
        break;
    case IconId::InsertCaret:
        p.setPen(makePen(c.accent, 1.85));
        p.drawLine(QPointF(4.0, 12.0), QPointF(13.0, 12.0));
        p.drawLine(QPointF(9.5, 8.5), QPointF(13.0, 12.0));
        p.drawLine(QPointF(9.5, 15.5), QPointF(13.0, 12.0));
        p.setPen(makePen(c.iconInk, 2.0));
        p.drawLine(QPointF(17.5, 5.0), QPointF(17.5, 19.0));
        p.drawLine(QPointF(15.2, 5.0), QPointF(19.8, 5.0));
        p.drawLine(QPointF(15.2, 19.0), QPointF(19.8, 19.0));
        break;
    case IconId::NewTab:
        p.setBrush(c.iconPageFill);
        p.setPen(makePen(c.iconInk, 1.55));
        p.drawRoundedRect(QRectF(3.0, 5.5, 18.0, 14.0), 2.2, 2.2);
        p.drawLine(QPointF(3.0, 9.5), QPointF(21.0, 9.5));
        p.setPen(makePen(c.successHover, 1.8));
        p.drawLine(QPointF(9.5, 14.5), QPointF(14.5, 14.5));
        p.drawLine(QPointF(12.0, 12.0), QPointF(12.0, 17.0));
        break;
    case IconId::PreviewEye: {
        QPainterPath eye;
        eye.moveTo(2.5, 12.0);
        eye.quadTo(12.0, 4.0, 21.5, 12.0);
        eye.quadTo(12.0, 20.0, 2.5, 12.0);
        p.setBrush(c.accentTint);
        p.setPen(makePen(c.iconInk, 1.6));
        p.drawPath(eye);
        p.setBrush(c.accent);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(12.0, 12.0), 3.0, 3.0);
        p.setBrush(c.iconPageFill);
        p.drawEllipse(QPointF(11.1, 11.1), 0.9, 0.9);
        break;
    }
    default:
        break;
    }
}

} // namespace litetext::icons
