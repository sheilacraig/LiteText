#pragma once

#include "IconId.h"

#include <QIcon>
#include <QString>

namespace litetext {

// Theme-aware High-DPI programmatic vector icon provider (zero QtSvg dependency).
class AppIcons {
public:
    static QIcon get(IconId id);
    static QIcon appIcon();
    static IconId iconIdForTemplate(const QString& templateId);
    static QIcon forTemplateId(const QString& templateId);
};

} // namespace litetext
