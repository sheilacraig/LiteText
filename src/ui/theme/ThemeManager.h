#pragma once

#include "ThemePalette.h"

#include <QObject>
#include <QString>

namespace litetext {

// Centralized theme registry and QSS builder (eliminates hardcoded colors scattered across widgets).
class ThemeManager : public QObject {
    Q_OBJECT
public:
    static ThemeManager& instance();

    const ThemePalette& palette() const { return m_palette; }
    QString currentThemeId() const { return m_palette.id; }
    QString selectedThemeId() const { return m_selectedThemeId; }
    void setThemeById(const QString& themeId);

    // Reusable QSS stylesheets derived strictly from active ThemePalette
    QString mainToolBarStyle() const;
    QString tabWidgetStyle() const;
    QString statusBarStyle() const;
    QString findBarStyle() const;
    QString sidebarStyle() const;
    QString stopButtonStyle() const;
    QString primaryAccentButtonStyle() const;
    QString primarySuccessButtonStyle() const;
    QString warningBannerStyle() const;
    QString navListStyle() const;
    QString textPaneStyle() const;
    QString mutedHintStyle() const;
    QString previewBoxStyle() const;

signals:
    void themeChanged(const ThemePalette& palette);
    void themePreferenceChanged(const QString& themeId);

private:
    ThemeManager();
    void updateTheme(Qt::ColorScheme colorScheme);
    void applyApplicationPalette();
    ThemePalette m_palette;
    QString m_selectedThemeId = QStringLiteral("system");
    bool m_settingColorScheme = false;
    bool m_paletteApplied = false;
};

} // namespace litetext
