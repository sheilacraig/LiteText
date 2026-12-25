#pragma once

#include "IconId.h"
#include "ui/theme/ThemePalette.h"
#include <QPainter>

namespace litetext::icons {

QPen makePen(const QColor& color, qreal width = 1.65);
void drawSparkle(QPainter& p, qreal cx, qreal cy, qreal r, const QColor& color);
bool paintFileIcons(QPainter& p, IconId id, const ThemePalette& c);
bool paintEditIcons(QPainter& p, IconId id, const ThemePalette& c);
bool paintSearchAndViewIcons(QPainter& p, IconId id, const ThemePalette& c);
bool paintAiIcons(QPainter& p, IconId id, const ThemePalette& c);
void paintActionAndSettingsIcons(QPainter& p, IconId id, const ThemePalette& c);

} // namespace litetext::icons
