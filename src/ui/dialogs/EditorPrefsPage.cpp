#include "EditorPrefsPage.h"
#include "ui/icons/AppIcons.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFont>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QSpinBox>
#include <QVBoxLayout>

namespace litetext {

EditorPrefsPage::EditorPrefsPage(QWidget* parent)
    : IPreferencesPage(parent) {
    auto* editorLayout = new QVBoxLayout(this);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(10);

    auto* fontBox = new QGroupBox(QStringLiteral("字体与缩进"), this);
    auto* fontForm = new QFormLayout(fontBox);

    m_fontCombo = new QFontComboBox(fontBox);
    m_fontSizeSpin = new QSpinBox(fontBox);
    m_fontSizeSpin->setRange(7, 48);
    m_fontSizeSpin->setSuffix(QStringLiteral(" pt"));

    m_tabWidthSpin = new QSpinBox(fontBox);
    m_tabWidthSpin->setRange(1, 16);
    m_tabWidthSpin->setSuffix(QStringLiteral(" 格"));

    m_useSpacesCheck = new QCheckBox(QStringLiteral("按 Tab 键时插入空格而非制表符"), fontBox);

    fontForm->addRow(QStringLiteral("编辑区字体："), m_fontCombo);
    fontForm->addRow(QStringLiteral("字号大小："), m_fontSizeSpin);
    fontForm->addRow(QStringLiteral("Tab 缩进宽度："), m_tabWidthSpin);
    fontForm->addRow(QString(), m_useSpacesCheck);
    editorLayout->addWidget(fontBox);

    auto* viewBox = new QGroupBox(QStringLiteral("界面与显示"), this);
    auto* viewL = new QVBoxLayout(viewBox);
    m_themeCombo = new QComboBox(viewBox);
    m_themeCombo->setObjectName(QStringLiteral("themeModeCombo"));
    m_themeCombo->addItem(tr("跟随系统"), QStringLiteral("system"));
    m_themeCombo->addItem(tr("浅色"), QStringLiteral("light"));
    m_themeCombo->addItem(tr("深色"), QStringLiteral("dark"));
    auto* themeForm = new QFormLayout();
    themeForm->addRow(tr("主题："), m_themeCombo);
    viewL->addLayout(themeForm);
    m_defaultWrapCheck = new QCheckBox(QStringLiteral("新建标签默认开启自动换行（不修改原换行符）"), viewBox);
    m_showLineNumsCheck = new QCheckBox(QStringLiteral("编辑区左侧显示行号"), viewBox);
    m_highlightLineCheck = new QCheckBox(QStringLiteral("高亮光标所在当前行"), viewBox);
    m_toolbarLabelsCheck = new QCheckBox(QStringLiteral("主工具栏在图标下方显示文字标签"), viewBox);
    viewL->addWidget(m_defaultWrapCheck);
    viewL->addWidget(m_showLineNumsCheck);
    viewL->addWidget(m_highlightLineCheck);
    viewL->addWidget(m_toolbarLabelsCheck);
    editorLayout->addWidget(viewBox);
    editorLayout->addStretch();
}

QIcon EditorPrefsPage::icon() const {
    return AppIcons::get(IconId::WordWrap);
}

void EditorPrefsPage::loadFromSettings(const AppSettings& s) {
    m_fontCombo->setCurrentFont(QFont(s.fontFamily));
    m_fontSizeSpin->setValue(s.fontSizePt);
    m_tabWidthSpin->setValue(s.tabWidth);
    m_useSpacesCheck->setChecked(s.useSpacesForTab);
    m_defaultWrapCheck->setChecked(s.defaultWordWrap);
    m_showLineNumsCheck->setChecked(s.showLineNumbers);
    m_highlightLineCheck->setChecked(s.highlightCurrentLine);
    m_toolbarLabelsCheck->setChecked(s.showToolbarLabels);
    m_themeCombo->setCurrentIndex(m_themeCombo->findData(AppSettings::normalizeThemeId(s.themeId)));
}

void EditorPrefsPage::applyToSettings(AppSettings& s) const {
    s.fontFamily = m_fontCombo->currentFont().family();
    s.fontSizePt = m_fontSizeSpin->value();
    s.tabWidth = m_tabWidthSpin->value();
    s.useSpacesForTab = m_useSpacesCheck->isChecked();
    s.defaultWordWrap = m_defaultWrapCheck->isChecked();
    s.showLineNumbers = m_showLineNumsCheck->isChecked();
    s.highlightCurrentLine = m_highlightLineCheck->isChecked();
    s.showToolbarLabels = m_toolbarLabelsCheck->isChecked();
    s.themeId = m_themeCombo->currentData().toString();
}

} // namespace litetext
