#pragma once

#include "ThemePalette.h"

#include <QString>
#include <atomic>

namespace litetext {

// UI-layer HTML renderer for DiffEngine output (keeps HTML/CSS & colors strictly out of litetext_core).
class DiffHtmlRenderer {
public:
    static void renderSideBySide(const QString& original,
                                 const QString& suggested,
                                 const ThemePalette& palette,
                                 QString& leftHtml,
                                 QString& rightHtml,
                                 const std::atomic<bool>* stop = nullptr);
};

} // namespace litetext
