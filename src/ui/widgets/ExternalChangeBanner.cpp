#include "ExternalChangeBanner.h"
#include "ui/theme/ThemeManager.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

namespace litetext {

ExternalChangeBanner::ExternalChangeBanner(QWidget* parent)
    : QWidget(parent) {
    setAttribute(Qt::WA_StyledBackground);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(10, 5, 10, 5);

    m_label = new QLabel(QStringLiteral("磁盘上的原文件已被外部程序修改。"), this);
    m_label->setTextFormat(Qt::PlainText);
    auto* reloadBtn = new QPushButton(QStringLiteral("重新加载"), this);
    auto* ignoreBtn = new QPushButton(QStringLiteral("忽略"), this);

    layout->addWidget(m_label, 1);
    layout->addWidget(reloadBtn);
    layout->addWidget(ignoreBtn);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &ExternalChangeBanner::applyTheme);
    connect(reloadBtn, &QPushButton::clicked, this, &ExternalChangeBanner::reloadRequested);
    connect(ignoreBtn, &QPushButton::clicked, this, &ExternalChangeBanner::ignoreRequested);
    hide();
}

void ExternalChangeBanner::applyTheme() {
    setStyleSheet(ThemeManager::instance().warningBannerStyle());
}

void ExternalChangeBanner::showForDocument(const QString& displayName) {
    m_label->setText(QStringLiteral("外部变更提示：「%1」已在磁盘上被其他程序修改。").arg(displayName));
    show();
}

} // namespace litetext
