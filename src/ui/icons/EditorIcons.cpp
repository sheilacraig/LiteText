#include "IconPainters.h"
#include <QPainterPath>

namespace litetext::icons {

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

} // namespace litetext::icons
