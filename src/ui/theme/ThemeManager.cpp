#include "ThemeManager.h"
#include "core/storage/AppSettings.h"

#include <QApplication>
#include <QPalette>
#include <QPointer>
#include <QScopedValueRollback>
#include <QStyleHints>

namespace litetext {

ThemePalette ThemePalette::light() {
    return ThemePalette{};
}

ThemePalette ThemePalette::dark() {
    ThemePalette p;
    p.id = QStringLiteral("dark");
    p.displayName = QStringLiteral("深色");

    p.windowBg = QColor(0x0D, 0x11, 0x17);
    p.surfaceBg = QColor(0x16, 0x1B, 0x22);
    p.surfaceHoverBg = QColor(0x21, 0x26, 0x2D);
    p.tabInactiveBg = QColor(0x16, 0x1B, 0x22);
    p.tabHoverBg = QColor(0x21, 0x26, 0x2D);
    p.border = QColor(0x30, 0x36, 0x3D);

    p.textPrimary = QColor(0xE6, 0xED, 0xF3);
    p.textMuted = QColor(0x8B, 0x94, 0x9E);
    p.textDisabled = QColor(0x6E, 0x76, 0x81);

    p.accent = QColor(0x58, 0xA6, 0xFF);
    p.accentHover = QColor(0x79, 0xC0, 0xFF);
    p.accentBorder = QColor(0x38, 0x8B, 0xFD);
    p.accentTint = QColor(0x16, 0x2B, 0x45);
    p.accentDisabled = QColor(0x2B, 0x4D, 0x70);

    p.success = QColor(0x23, 0x86, 0x36);
    p.successHover = QColor(0x2E, 0xA0, 0x43);
    p.successTint = QColor(0x12, 0x2E, 0x1B);
    p.successDisabled = QColor(0x1F, 0x4F, 0x2B);

    p.danger = QColor(0xF8, 0x51, 0x49);
    p.dangerBorder = QColor(0xDA, 0x36, 0x33);
    p.dangerTint = QColor(0x3B, 0x1A, 0x1D);

    p.warningBg = QColor(0x34, 0x28, 0x0C);
    p.warningBorder = QColor(0x9E, 0x6A, 0x03);
    p.warningText = QColor(0xF2, 0xCC, 0x60);

    p.editorBg = QColor(0x0D, 0x11, 0x17);
    p.editorFg = QColor(0xE6, 0xED, 0xF3);
    p.editorMarginBg = QColor(0x16, 0x1B, 0x22);
    p.editorMarginFg = QColor(0x6E, 0x76, 0x81);
    p.editorCaretLineBg = QColor(0x16, 0x1B, 0x22);
    p.editorSelectionBg = QColor(0x26, 0x4F, 0x78);
    p.editorCaretFg = QColor(0x58, 0xA6, 0xFF);
    p.editorGhostFg = QColor(0x6E, 0x76, 0x81);
    p.editorGhostBoxBg = QColor(0x16, 0x1B, 0x22, 240);
    p.editorGhostBoxFg = QColor(0x8B, 0x94, 0x9E);
    p.syntaxKeyword = QColor(0xFF, 0x7B, 0x72);
    p.syntaxString = QColor(0xA5, 0xD6, 0xFF);
    p.syntaxComment = QColor(0x8B, 0x94, 0x9E);
    p.syntaxNumber = QColor(0x79, 0xC0, 0xFF);
    p.syntaxType = QColor(0xD2, 0xA8, 0xFF);
    p.syntaxProperty = QColor(0xFF, 0xA6, 0x57);
    p.syntaxOperator = QColor(0xE6, 0xED, 0xF3);

    p.diffDeleteBg = QColor(0x49, 0x1E, 0x21);
    p.diffDeleteFg = QColor(0xFF, 0xA1, 0x98);
    p.diffInsertBg = QColor(0x16, 0x3B, 0x22);
    p.diffInsertFg = QColor(0x7E, 0xE7, 0x87);

    p.iconInk = QColor(0xE6, 0xED, 0xF3);
    p.iconMuted = QColor(0x8B, 0x94, 0x9E);
    p.iconPageFill = QColor(0x16, 0x1B, 0x22);
    p.iconViolet = QColor(0xA3, 0x71, 0xF7);
    p.iconVioletTint = QColor(0x2A, 0x1F, 0x42);
    p.iconAmber = QColor(0xD2, 0x99, 0x22);
    p.iconAmberTint = QColor(0x3B, 0x2B, 0x0C);
    p.iconFolderFront = QColor(0x4D, 0x38, 0x10);
    return p;
}

ThemeManager::ThemeManager()
    : QObject(qApp), m_palette(ThemePalette::light()) {
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this,
        [this](Qt::ColorScheme colorScheme) {
            if (!m_settingColorScheme && m_selectedThemeId == QStringLiteral("system")) updateTheme(colorScheme);
        });
}

ThemeManager& ThemeManager::instance() {
    static QPointer<ThemeManager> manager;
    if (!manager) manager = new ThemeManager;
    return *manager;
}

void ThemeManager::setThemeById(const QString& themeId) {
    const auto selected = AppSettings::normalizeThemeId(themeId);
    const bool changed = m_selectedThemeId != selected;
    if (!changed && m_paletteApplied) return;
    m_selectedThemeId = selected;
    auto* hints = QGuiApplication::styleHints();
    {
        QScopedValueRollback<bool> changing(m_settingColorScheme, true);
        // 仅设置本应用的外观提示；Unknown 会移除覆盖，恢复系统跟随。
        hints->setColorScheme(selected == QStringLiteral("system") ? Qt::ColorScheme::Unknown
            : selected == QStringLiteral("dark") ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    }
    updateTheme(hints->colorScheme());
    if (changed) emit themePreferenceChanged(m_selectedThemeId);
}

void ThemeManager::updateTheme(Qt::ColorScheme colorScheme) {
    const bool dark = m_selectedThemeId == QStringLiteral("dark") ||
        (m_selectedThemeId == QStringLiteral("system") && colorScheme == Qt::ColorScheme::Dark);
    const auto next = dark ? ThemePalette::dark() : ThemePalette::light();
    if (m_paletteApplied && next.id == m_palette.id) return;
    m_palette = next;
    applyApplicationPalette();
    m_paletteApplied = true;
    emit themeChanged(m_palette);
}

void ThemeManager::applyApplicationPalette() {
    // 原生菜单、复选框和对话框共用应用调色板，避免与编辑器的深浅色混搭。
    QPalette palette;
    palette.setColor(QPalette::Window, m_palette.windowBg);
    palette.setColor(QPalette::WindowText, m_palette.textPrimary);
    palette.setColor(QPalette::Base, m_palette.windowBg);
    palette.setColor(QPalette::AlternateBase, m_palette.surfaceBg);
    palette.setColor(QPalette::Text, m_palette.textPrimary);
    palette.setColor(QPalette::PlaceholderText, m_palette.textMuted);
    palette.setColor(QPalette::Button, m_palette.surfaceBg);
    palette.setColor(QPalette::ButtonText, m_palette.textPrimary);
    palette.setColor(QPalette::ToolTipBase, m_palette.surfaceBg);
    palette.setColor(QPalette::ToolTipText, m_palette.textPrimary);
    palette.setColor(QPalette::Highlight, m_palette.accent);
    palette.setColor(QPalette::HighlightedText, m_palette.id == "dark" ? m_palette.windowBg : QColor(Qt::white));
    palette.setColor(QPalette::Link, m_palette.accent);
    palette.setColor(QPalette::LinkVisited, m_palette.iconViolet);
    palette.setColor(QPalette::Accent, m_palette.accent);
    palette.setColor(QPalette::Light, m_palette.surfaceHoverBg);
    palette.setColor(QPalette::Midlight, m_palette.border);
    palette.setColor(QPalette::Mid, m_palette.border);
    palette.setColor(QPalette::Dark, m_palette.textMuted);
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
        palette.setColor(QPalette::Disabled, role, m_palette.textDisabled);
    }
    palette.setColor(QPalette::Disabled, QPalette::Highlight, m_palette.surfaceHoverBg);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, m_palette.textMuted);
    QApplication::setPalette(palette);
}

QString ThemeManager::mainToolBarStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QToolBar { background: %1; border-bottom: 1px solid %2; spacing: 3px; padding: 3px 6px; }"
        "QToolButton { padding: 4px 6px; border: 1px solid transparent; border-radius: 5px; color: %3; }"
        "QToolBar#textStylesToolBar QToolButton[popupMode=\"1\"] { padding-right: 20px; }"
        "QToolBar#textStylesToolBar QToolButton::menu-button { width: 15px; border-left: 1px solid %2; }"
        "QToolBar#textStylesToolBar QToolButton::menu-button:hover { background: %5; }"
        "QToolButton:hover { background: %4; border-color: %2; }"
        "QToolButton:checked { background: %5; border-color: %6; color: %7; }")
        .arg(p.surfaceBg.name(), p.border.name(), p.textPrimary.name(),
             p.surfaceHoverBg.name(), p.accentTint.name(), p.accentBorder.name(), p.accent.name());
}

QString ThemeManager::tabWidgetStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QTabWidget::pane { border: none; border-top: 1px solid %1; }"
        "QTabBar { background: %2; }"
        "QTabBar::tab { background: %3; color: %4; border: 1px solid %1; border-bottom: none;"
        "  border-top-left-radius: 5px; border-top-right-radius: 5px; padding: 5px 10px; margin: 3px 2px 0 2px; }"
        "QTabBar::tab:selected { background: %5; color: %6; font-weight: 600; }"
        "QTabBar::tab:hover:!selected { background: %7; }")
        .arg(p.border.name(), p.surfaceBg.name(), p.tabInactiveBg.name(),
             p.textMuted.name(), p.windowBg.name(), p.textPrimary.name(), p.tabHoverBg.name());
}

QString ThemeManager::statusBarStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QStatusBar { background: %1; border-top: 1px solid %2; }"
        "QStatusBar QLabel { padding: 0 8px; color: %3; }")
        .arg(p.surfaceBg.name(), p.border.name(), p.textMuted.name());
}

QString ThemeManager::findBarStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "#FindReplaceBar { background: %1; border-bottom: 1px solid %2; }"
        "QLineEdit { background: %3; color: %4; border: 1px solid %2; border-radius: 4px; padding: 3px 6px; }"
        "QPushButton { padding: 3px 10px; border: 1px solid %2; border-radius: 4px; background: %3; color: %4; }"
        "QPushButton:hover { background: %5; }"
        "QPushButton:disabled, QLineEdit:disabled, QCheckBox:disabled { color: %6; background: %1; }")
        .arg(p.surfaceBg.name(), p.border.name(), p.windowBg.name(),
             p.textPrimary.name(), p.surfaceHoverBg.name(), p.textMuted.name());
}

QString ThemeManager::sidebarStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "#AiSidebar { background: %1; border-left: 1px solid %2; }"
        "QPushButton { padding: 4px 10px; border: 1px solid %2; border-radius: 4px; background: %3; color: %4; }"
        "QPushButton:hover { background: %5; }"
        "QPushButton:disabled { color: %6; background: %3; }")
        .arg(p.windowBg.name(), p.border.name(), p.surfaceBg.name(),
             p.textPrimary.name(), p.surfaceHoverBg.name(), p.textDisabled.name());
}

QString ThemeManager::stopButtonStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QPushButton { background: %1; border: 1px solid %2; color: %3; }"
        "QPushButton:disabled { background: %4; border: 1px solid %5; color: %6; }")
        .arg(p.dangerTint.name(), p.dangerBorder.name(), p.danger.name(),
             p.surfaceBg.name(), p.border.name(), p.textDisabled.name());
}

QString ThemeManager::primaryAccentButtonStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QPushButton { background: %1; color: %4; border: 1px solid %1; font-weight: 600; }"
        "QPushButton:hover { background: %2; }"
        "QPushButton:disabled { background: %3; border-color: %3; color: #ffffff; }")
        .arg(p.accent.name(), p.accentHover.name(), p.accentDisabled.name(),
             p.id == "dark" ? p.windowBg.name() : QStringLiteral("#ffffff"));
}

QString ThemeManager::primarySuccessButtonStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QPushButton { background: %1; color: #ffffff; border: 1px solid %2; font-weight: 600; }"
        "QPushButton:hover { background: %2; color: %4; }"
        "QPushButton:disabled { background: %3; color: #ffffff; border-color: %3; }")
        .arg(p.success.name(), p.successHover.name(), p.successDisabled.name(),
             p.id == "dark" ? p.windowBg.name() : QStringLiteral("#ffffff"));
}

QString ThemeManager::warningBannerStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QWidget { background: %1; border-bottom: 1px solid %2; }"
        "QLabel { color: %3; border: none; }"
        "QPushButton { padding: 2px 10px; background: %4; color: %5; border: 1px solid %2; border-radius: 4px; }")
        .arg(p.warningBg.name(), p.warningBorder.name(), p.warningText.name(),
             p.windowBg.name(), p.textPrimary.name());
}

QString ThemeManager::navListStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QListWidget { background: %1; border: 1px solid %2; border-radius: 6px; padding: 4px; }"
        "QListWidget::item { padding: 8px 10px; border-radius: 4px; margin-bottom: 2px; color: %3; }"
        "QListWidget::item:selected { background: %4; color: %5; font-weight: 600; }")
        .arg(p.surfaceBg.name(), p.border.name(), p.textPrimary.name(),
             p.accentTint.name(), p.accent.name());
}

QString ThemeManager::textPaneStyle() const {
    const auto& p = m_palette;
    return QStringLiteral("background: %1; color: %2; border: 1px solid %3; border-radius: 4px;")
        .arg(p.windowBg.name(), p.textPrimary.name(), p.border.name());
}

QString ThemeManager::mutedHintStyle() const {
    return QStringLiteral("color: %1; font-size: 11px;").arg(m_palette.textMuted.name());
}

QString ThemeManager::previewBoxStyle() const {
    const auto& p = m_palette;
    return QStringLiteral(
        "QPlainTextEdit { font-family: 'Cascadia Mono','Consolas','Microsoft YaHei UI',monospace;"
        " font-size: 12px; background: %1; color: %2; }")
        .arg(p.surfaceBg.name(), p.textPrimary.name());
}

} // namespace litetext
