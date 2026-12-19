#pragma once

#include "core/text/TextLanguage.h"
#include "ui/theme/ThemePalette.h"

class ScintillaEditBase;

namespace litetext {

// 词法模块只改变样式，不参与正文编辑、撤销或保存状态。
class SyntaxHighlighter {
public:
    static void applyLexer(ScintillaEditBase& view, TextLanguage language);
    static void applyColors(ScintillaEditBase& view, TextLanguage language, const ThemePalette& palette);
};

} // namespace litetext
