#include "AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QFont>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QtMath>

namespace litetext {

namespace {

QPen makePen(const QColor& color, qreal width = 1.65) {
    return QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
}

void drawSparkle(QPainter& p, qreal cx, qreal cy, qreal r, const QColor& color) {
    const qreal inner = r * 0.28;
    QPainterPath star;
    star.moveTo(cx, cy - r);
    star.quadTo(cx + inner * 0.35, cy - inner * 0.35, cx + r, cy);
    star.quadTo(cx + inner * 0.35, cy + inner * 0.35, cx, cy + r);
    star.quadTo(cx - inner * 0.35, cy + inner * 0.35, cx - r, cy);
    star.quadTo(cx - inner * 0.35, cy - inner * 0.35, cx, cy - r);
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawPath(star);
    p.restore();
}

bool paintFileIcons(QPainter& p, IconId id, const ThemePalette& c) {
    switch (id) {
    case IconId::AppLogo: {
        QLinearGradient grad(2, 2, 22, 22);
        grad.setColorAt(0.0, QColor(0x09, 0x69, 0xDA));
        grad.setColorAt(1.0, QColor(0x82, 0x50, 0xDF));
        p.setPen(Qt::NoPen);
        p.setBrush(grad);
        p.drawRoundedRect(QRectF(1.5, 1.5, 21.0, 21.0), 5.0, 5.0);

        p.setPen(makePen(Qt::white, 1.5));
        p.setBrush(Qt::NoBrush);
        QPainterPath page;
        page.moveTo(6.5, 5.5);
        page.lineTo(13.5, 5.5);
        page.lineTo(17.0, 9.0);
        page.lineTo(17.0, 18.5);
        page.lineTo(6.5, 18.5);
        page.closeSubpath();
        p.drawPath(page);
        p.drawLine(QPointF(9.0, 11.5), QPointF(14.0, 11.5));
        p.drawLine(QPointF(9.0, 14.8), QPointF(12.5, 14.8));
        drawSparkle(p, 17.5, 6.8, 3.2, QColor(0xFF, 0xF3, 0xB0));
        return true;
    }
    case IconId::NewFile: {
        QPainterPath doc;
        doc.moveTo(5.0, 3.0);
        doc.lineTo(13.5, 3.0);
        doc.lineTo(18.0, 7.5);
        doc.lineTo(18.0, 20.5);
        doc.lineTo(5.0, 20.5);
        doc.closeSubpath();
        p.setBrush(c.iconPageFill);
        p.setPen(makePen(c.iconInk, 1.6));
        p.drawPath(doc);
        p.drawLine(QPointF(13.5, 3.0), QPointF(13.5, 7.5));
        p.drawLine(QPointF(13.5, 7.5), QPointF(18.0, 7.5));
        p.setBrush(c.successTint);
        p.setPen(makePen(c.successHover, 1.5));
        p.drawEllipse(QPointF(17.5, 17.5), 4.5, 4.5);
        p.drawLine(QPointF(15.3, 17.5), QPointF(19.7, 17.5));
        p.drawLine(QPointF(17.5, 15.3), QPointF(17.5, 19.7));
        return true;
    }
    case IconId::OpenFile: {
        QPainterPath back;
        back.moveTo(2.5, 6.5);
        back.quadTo(2.5, 4.5, 4.5, 4.5);
        back.lineTo(9.0, 4.5);
        back.lineTo(11.0, 7.0);
        back.lineTo(18.5, 7.0);
        back.quadTo(20.0, 7.0, 20.0, 8.5);
        back.lineTo(20.0, 11.0);
        back.lineTo(2.5, 11.0);
        back.closeSubpath();
        p.setBrush(c.iconAmberTint);
        p.setPen(makePen(c.iconAmber, 1.5));
        p.drawPath(back);

        QPainterPath front;
        front.moveTo(2.5, 19.0);
        front.lineTo(4.5, 10.5);
        front.lineTo(21.5, 10.5);
        front.lineTo(19.2, 19.0);
        front.closeSubpath();
        p.setBrush(c.iconFolderFront);
        p.setPen(makePen(c.iconInk, 1.55));
        p.drawPath(front);
        return true;
    }
    case IconId::Save: {
        QPainterPath body;
        body.moveTo(4.0, 3.5);
        body.lineTo(17.0, 3.5);
        body.lineTo(20.5, 7.0);
        body.lineTo(20.5, 20.0);
        body.lineTo(4.0, 20.0);
        body.closeSubpath();
        p.setBrush(c.accentTint);
        p.setPen(makePen(c.accent, 1.65));
        p.drawPath(body);
        p.setBrush(c.iconPageFill);
        p.setPen(makePen(c.iconInk, 1.35));
        p.drawRect(QRectF(7.5, 3.5, 8.0, 5.5));
        p.drawLine(QPointF(13.0, 5.0), QPointF(13.0, 7.5));
        p.drawRect(QRectF(6.5, 13.0, 11.0, 7.0));
        p.setPen(makePen(c.accent, 1.2));
        p.drawLine(QPointF(8.5, 16.5), QPointF(15.5, 16.5));
        return true;
    }
    case IconId::SaveAs: {
        QPainterPath body;
        body.moveTo(3.5, 3.5);
        body.lineTo(15.5, 3.5);
        body.lineTo(19.0, 7.0);
        body.lineTo(19.0, 19.0);
        body.lineTo(3.5, 19.0);
        body.closeSubpath();
        p.setBrush(c.accentTint);
        p.setPen(makePen(c.iconInk, 1.5));
        p.drawPath(body);
        p.setBrush(c.iconPageFill);
        p.drawRect(QRectF(6.8, 3.5, 7.0, 5.0));
        p.setBrush(c.successTint);
        p.setPen(makePen(c.successHover, 1.55));
        QPainterPath penPath;
        penPath.moveTo(13.5, 21.0);
        penPath.lineTo(14.5, 17.5);
        penPath.lineTo(19.5, 12.5);
        penPath.lineTo(22.0, 15.0);
        penPath.lineTo(17.0, 20.0);
        penPath.closeSubpath();
        p.drawPath(penPath);
        return true;
    }
    case IconId::CloseTab: {
        p.setPen(makePen(c.iconMuted, 1.8));
        p.drawLine(QPointF(7.0, 7.0), QPointF(17.0, 17.0));
        p.drawLine(QPointF(17.0, 7.0), QPointF(7.0, 17.0));
        return true;
    }
    default:
        return false;
    }
}

bool paintEditIcons(QPainter& p, IconId id, const ThemePalette& c) {
    switch (id) {
    case IconId::Undo: {
        p.setPen(makePen(c.iconInk, 1.8));
        p.drawLine(QPointF(5.0, 9.5), QPointF(9.5, 5.0));
        p.drawLine(QPointF(5.0, 9.5), QPointF(9.5, 14.0));
        QPainterPath arc;
        arc.moveTo(5.5, 9.5);
        arc.lineTo(14.0, 9.5);
        arc.cubicTo(19.5, 9.5, 19.5, 18.0, 13.5, 18.0);
        arc.lineTo(8.5, 18.0);
        p.drawPath(arc);
        return true;
    }
    case IconId::Redo: {
        p.setPen(makePen(c.iconInk, 1.8));
        p.drawLine(QPointF(19.0, 9.5), QPointF(14.5, 5.0));
        p.drawLine(QPointF(19.0, 9.5), QPointF(14.5, 14.0));
        QPainterPath arc;
        arc.moveTo(18.5, 9.5);
        arc.lineTo(10.0, 9.5);
        arc.cubicTo(4.5, 9.5, 4.5, 18.0, 10.5, 18.0);
        arc.lineTo(15.5, 18.0);
        p.drawPath(arc);
        return true;
    }
    case IconId::Cut: {
        p.setPen(makePen(c.iconInk, 1.6));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(7.0, 7.0), 2.8, 2.8);
        p.drawEllipse(QPointF(7.0, 17.0), 2.8, 2.8);
        p.drawLine(QPointF(9.3, 8.6), QPointF(19.5, 16.5));
        p.drawLine(QPointF(9.3, 15.4), QPointF(19.5, 7.5));
        return true;
    }
    case IconId::Copy: {
        p.setPen(makePen(c.iconMuted, 1.5));
        p.setBrush(c.iconPageFill);
        p.drawRoundedRect(QRectF(4.0, 3.5, 11.5, 14.0), 1.8, 1.8);
        p.setPen(makePen(c.iconInk, 1.6));
        p.setBrush(c.accentTint);
        p.drawRoundedRect(QRectF(8.5, 7.0, 11.5, 14.0), 1.8, 1.8);
        p.setPen(makePen(c.accent, 1.3));
        p.drawLine(QPointF(11.2, 11.5), QPointF(17.2, 11.5));
        p.drawLine(QPointF(11.2, 15.0), QPointF(16.0, 15.0));
        return true;
    }
    case IconId::Paste: {
        p.setBrush(c.iconAmberTint);
        p.setPen(makePen(c.iconInk, 1.55));
        p.drawRoundedRect(QRectF(4.5, 5.0, 15.0, 16.5), 2.0, 2.0);
        p.setBrush(c.iconPageFill);
        p.drawRoundedRect(QRectF(8.5, 2.5, 7.0, 4.0), 1.2, 1.2);
        p.setPen(makePen(c.iconMuted, 1.2));
        p.drawRect(QRectF(7.5, 9.0, 9.0, 9.5));
        p.drawLine(QPointF(9.5, 12.2), QPointF(14.5, 12.2));
        p.drawLine(QPointF(9.5, 15.2), QPointF(13.5, 15.2));
        return true;
    }
    case IconId::SelectAll: {
        QPen dashPen(c.accent, 1.5, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(dashPen);
        p.setBrush(c.accentTint);
        p.drawRoundedRect(QRectF(3.5, 3.5, 17.0, 17.0), 2.5, 2.5);
        p.setPen(makePen(c.iconInk, 1.6));
        p.drawLine(QPointF(7.0, 8.5), QPointF(17.0, 8.5));
        p.drawLine(QPointF(7.0, 12.0), QPointF(17.0, 12.0));
        p.drawLine(QPointF(7.0, 15.5), QPointF(14.0, 15.5));
        return true;
    }
    default:
        return false;
    }
}

bool paintSearchAndViewIcons(QPainter& p, IconId id, const ThemePalette& c) {
    switch (id) {
    case IconId::Find: {
        p.setBrush(c.accentTint);
        p.setPen(makePen(c.accent, 1.8));
        p.drawEllipse(QPointF(10.5, 10.5), 6.2, 6.2);
        p.setPen(makePen(c.iconInk, 2.1));
        p.drawLine(QPointF(15.2, 15.2), QPointF(20.5, 20.5));
        return true;
    }
    case IconId::Replace: {
        p.setPen(makePen(c.accent, 1.75));
        p.drawLine(QPointF(4.0, 8.0), QPointF(19.5, 8.0));
        p.drawLine(QPointF(15.5, 4.5), QPointF(19.5, 8.0));
        p.drawLine(QPointF(15.5, 11.5), QPointF(19.5, 8.0));
        p.setPen(makePen(c.successHover, 1.75));
        p.drawLine(QPointF(20.0, 16.0), QPointF(4.5, 16.0));
        p.drawLine(QPointF(8.5, 12.5), QPointF(4.5, 16.0));
        p.drawLine(QPointF(8.5, 19.5), QPointF(4.5, 16.0));
        return true;
    }
    case IconId::FindPrev: {
        p.setPen(makePen(c.iconInk, 1.9));
        p.drawLine(QPointF(6.0, 14.5), QPointF(12.0, 8.5));
        p.drawLine(QPointF(12.0, 8.5), QPointF(18.0, 14.5));
        return true;
    }
    case IconId::FindNext: {
        p.setPen(makePen(c.iconInk, 1.9));
        p.drawLine(QPointF(6.0, 9.5), QPointF(12.0, 15.5));
        p.drawLine(QPointF(12.0, 15.5), QPointF(18.0, 9.5));
        return true;
    }
    case IconId::WordWrap: {
        p.setPen(makePen(c.iconInk, 1.7));
        p.drawLine(QPointF(3.5, 6.0), QPointF(20.5, 6.0));
        p.drawLine(QPointF(3.5, 18.0), QPointF(9.0, 18.0));
        p.setPen(makePen(c.accent, 1.75));
        QPainterPath wrap;
        wrap.moveTo(3.5, 11.5);
        wrap.lineTo(17.5, 11.5);
        wrap.cubicTo(21.2, 11.5, 21.2, 18.0, 17.2, 18.0);
        wrap.lineTo(12.5, 18.0);
        p.drawPath(wrap);
        p.drawLine(QPointF(15.0, 15.5), QPointF(12.2, 18.0));
        p.drawLine(QPointF(15.0, 20.5), QPointF(12.2, 18.0));
        return true;
    }
    case IconId::ReadOnly: {
        p.setPen(makePen(c.iconInk, 1.65));
        p.setBrush(Qt::NoBrush);
        QPainterPath shackle;
        shackle.moveTo(8.0, 10.5);
        shackle.lineTo(8.0, 7.5);
        shackle.cubicTo(8.0, 3.5, 16.0, 3.5, 16.0, 7.5);
        shackle.lineTo(16.0, 10.5);
        p.drawPath(shackle);
        p.setBrush(c.iconAmberTint);
        p.setPen(makePen(c.iconAmber, 1.65));
        p.drawRoundedRect(QRectF(5.0, 10.5, 14.0, 10.0), 2.2, 2.2);
        p.setBrush(c.iconAmber);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(12.0, 15.0), 1.4, 1.4);
        return true;
    }
    default:
        return false;
    }
}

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
        p.setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 8, QFont::Bold));
        p.setPen(c.accent);
        p.drawText(QRectF(2.5, 3.0, 11.5, 11.5), Qt::AlignCenter, QStringLiteral("文"));
        p.setFont(QFont(QStringLiteral("Segoe UI"), 8, QFont::Bold));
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

void paintIcon24(QPainter& p, IconId id, const ThemePalette& palette) {
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    if (paintFileIcons(p, id, palette)) return;
    if (paintEditIcons(p, id, palette)) return;
    if (paintSearchAndViewIcons(p, id, palette)) return;
    if (paintAiIcons(p, id, palette)) return;
    paintActionAndSettingsIcons(p, id, palette);
}

QPixmap renderPixmap(IconId id, int logicalSize, qreal dpr, const ThemePalette& palette) {
    const int px = qRound(logicalSize * dpr);
    QPixmap pm(px, px);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.scale(static_cast<qreal>(logicalSize) / 24.0, static_cast<qreal>(logicalSize) / 24.0);
    paintIcon24(p, id, palette);
    return pm;
}

} // namespace

QIcon AppIcons::get(IconId id) {
    const ThemePalette& palette = ThemeManager::instance().palette();
    static QHash<QString, QIcon> cache;
    const QString key = palette.id + QLatin1Char(':') + QString::number(static_cast<int>(id));
    auto it = cache.constFind(key);
    if (it != cache.constEnd()) {
        return it.value();
    }

    QIcon icon;
    icon.addPixmap(renderPixmap(id, 16, 1.0, palette));
    icon.addPixmap(renderPixmap(id, 16, 2.0, palette));
    icon.addPixmap(renderPixmap(id, 24, 1.0, palette));
    icon.addPixmap(renderPixmap(id, 24, 2.0, palette));
    cache.insert(key, icon);
    return icon;
}

QIcon AppIcons::appIcon() {
    static QIcon appIc;
    if (appIc.isNull()) {
        const ThemePalette lightPalette = ThemePalette::light();
        appIc.addPixmap(renderPixmap(IconId::AppLogo, 16, 1.0, lightPalette));
        appIc.addPixmap(renderPixmap(IconId::AppLogo, 32, 1.0, lightPalette));
        appIc.addPixmap(renderPixmap(IconId::AppLogo, 48, 1.0, lightPalette));
        appIc.addPixmap(renderPixmap(IconId::AppLogo, 64, 1.0, lightPalette));
        appIc.addPixmap(renderPixmap(IconId::AppLogo, 128, 1.0, lightPalette));
    }
    return appIc;
}

IconId AppIcons::iconIdForTemplate(const QString& templateId) {
    if (templateId == QStringLiteral("proofread"))    return IconId::AiProofread;
    if (templateId == QStringLiteral("rewrite"))      return IconId::AiRewrite;
    if (templateId == QStringLiteral("translate"))    return IconId::AiTranslate;
    if (templateId == QStringLiteral("summarize"))    return IconId::AiSummarize;
    if (templateId == QStringLiteral("explain_code")) return IconId::AiExplainCode;
    if (templateId == QStringLiteral("gen_regex"))    return IconId::AiRegex;
    return IconId::AiSparkle;
}

QIcon AppIcons::forTemplateId(const QString& templateId) {
    return get(iconIdForTemplate(templateId));
}

} // namespace litetext
