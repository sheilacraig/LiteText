#include "AppIcons.h"
#include "IconPainters.h"
#include "ui/theme/ThemeManager.h"
#include <QApplication>
#include <QIconEngine>
#include <QStyle>
#include <QStyleOption>
#include <QPixmapCache>
#include <QPainterPath>
#include <QPixmap>
#include <QtMath>

namespace litetext {

namespace icons {

QPen makePen(const QColor& color, qreal width) {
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

} // namespace icons

namespace {

void paintIcon24(QPainter& p, IconId id, const ThemePalette& palette) {
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    if (icons::paintFileIcons(p, id, palette)) return;
    if (icons::paintEditIcons(p, id, palette)) return;
    if (icons::paintSearchAndViewIcons(p, id, palette)) return;
    if (icons::paintAiIcons(p, id, palette)) return;
    icons::paintActionAndSettingsIcons(p, id, palette);
}

QPixmap renderPixmap(IconId id, int logicalSize, qreal dpr, const ThemePalette& palette) {
    // 让 Qt 管理位图的缓存和释放，避免进程静态图标晚于平台插件析构。
    const auto key = QStringLiteral("LiteText/%1/%2/%3/%4")
        .arg(palette.id).arg(static_cast<int>(id)).arg(logicalSize).arg(dpr);
    QPixmap pm;
    if (QPixmapCache::find(key, &pm)) return pm;
    const int px = qRound(logicalSize * dpr);
    pm = QPixmap(px, px);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.scale(static_cast<qreal>(logicalSize) / 24.0, static_cast<qreal>(logicalSize) / 24.0);
    paintIcon24(p, id, palette);
    p.end();
    QPixmapCache::insert(key, pm);
    return pm;
}

class ActionIconEngine final : public QIconEngine {
public:
    ActionIconEngine(IconId id, const ThemePalette& palette) : m_id(id), m_palette(palette) {}
    QIconEngine* clone() const override { return new ActionIconEngine(m_id, m_palette); }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override {
        const int side = qMin(rect.width(), rect.height());
        const auto pm = scaledPixmap(rect.size(), mode, state, painter->device()->devicePixelRatioF());
        painter->drawPixmap(rect.x() + (rect.width() - side) / 2, rect.y() + (rect.height() - side) / 2, pm);
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.0);
    }

    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State, qreal scale) override {
        if (size.isEmpty()) return {};
        const auto pm = renderPixmap(m_id, qMin(size.width(), size.height()), scale, m_palette);
        if (mode == QIcon::Normal || mode == QIcon::Active) return pm;
        QStyleOption option;
        option.palette = QApplication::palette();
        return QApplication::style()->generatedIconPixmap(mode, pm, &option);
    }

private:
    IconId m_id;
    ThemePalette m_palette;
};

} // namespace

QIcon AppIcons::get(IconId id) {
    return QIcon(new ActionIconEngine(id, ThemeManager::instance().palette()));
}

QIcon AppIcons::appIcon() {
    QIcon appIc;
    const ThemePalette lightPalette = ThemePalette::light();
    for (int size : {16, 20, 24, 32, 40, 48, 64, 96, 128, 256})
        appIc.addPixmap(renderPixmap(IconId::AppLogo, size, 1.0, lightPalette));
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
