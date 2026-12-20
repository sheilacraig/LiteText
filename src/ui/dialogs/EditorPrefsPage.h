#pragma once

#include "IPreferencesPage.h"

class QCheckBox;
class QComboBox;
class QFontComboBox;
class QSpinBox;

namespace litetext {

class EditorPrefsPage final : public IPreferencesPage {
    Q_OBJECT
public:
    explicit EditorPrefsPage(QWidget* parent = nullptr);

    QString pageId() const override { return QStringLiteral("editor"); }
    QString title() const override { return QStringLiteral("编辑与显示"); }
    QIcon icon() const override;

    void loadFromSettings(const AppSettings& settings) override;
    void applyToSettings(AppSettings& settings) const override;

private:
    QFontComboBox* m_fontCombo = nullptr;
    QSpinBox* m_fontSizeSpin = nullptr;
    QSpinBox* m_tabWidthSpin = nullptr;
    QCheckBox* m_useSpacesCheck = nullptr;
    QCheckBox* m_defaultWrapCheck = nullptr;
    QCheckBox* m_showLineNumsCheck = nullptr;
    QCheckBox* m_highlightLineCheck = nullptr;
    QCheckBox* m_toolbarLabelsCheck = nullptr;
    QComboBox* m_themeCombo = nullptr;
};

} // namespace litetext
