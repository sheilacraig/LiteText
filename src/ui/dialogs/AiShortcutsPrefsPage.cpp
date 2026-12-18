#include "AiShortcutsPrefsPage.h"
#include "ui/icons/AppIcons.h"

#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace litetext {

AiShortcutsPrefsPage::AiShortcutsPrefsPage(QWidget* parent)
    : IPreferencesPage(parent) {
    auto* aiLayout = new QVBoxLayout(this);
    aiLayout->setContentsMargins(0, 0, 0, 0);
    aiLayout->setSpacing(10);

    auto* aiBox = new QGroupBox(QStringLiteral("AI 模型、权限与模板"), this);
    auto* aiBoxL = new QVBoxLayout(aiBox);
    auto* aiDesc = new QLabel(
        QStringLiteral("为避免误授权限，AI 服务地址、API Key、行内补全快捷键与上下文授权在独立安全面板中集中管理："),
        aiBox);
    aiDesc->setWordWrap(true);
    aiBoxL->addWidget(aiDesc);

    auto* aiBtnRow = new QHBoxLayout();
    auto* openAiBtn = new QPushButton(AppIcons::get(IconId::AiSettings), QStringLiteral("打开 AI 模型与快捷键设置..."), aiBox);
    auto* openTplBtn = new QPushButton(AppIcons::get(IconId::AiTemplates), QStringLiteral("管理 AI 提示词模板..."), aiBox);
    aiBtnRow->addWidget(openAiBtn);
    aiBtnRow->addWidget(openTplBtn);
    aiBtnRow->addStretch();
    aiBoxL->addLayout(aiBtnRow);

    aiLayout->addWidget(aiBox);
    aiLayout->addStretch();

    connect(openAiBtn, &QPushButton::clicked, this, &AiShortcutsPrefsPage::openAiSettingsRequested);
    connect(openTplBtn, &QPushButton::clicked, this, &AiShortcutsPrefsPage::openTemplateManagerRequested);
}

QIcon AiShortcutsPrefsPage::icon() const {
    return AppIcons::get(IconId::AiSettings);
}

} // namespace litetext
