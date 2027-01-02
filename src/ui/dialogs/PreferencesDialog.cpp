#include "PreferencesDialog.h"
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QTemporaryFile>
#include "AiShortcutsPrefsPage.h"
#include "EditorPrefsPage.h"
#include "FilesPrefsPage.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QListWidget>
#include <QPushButton>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace litetext {

PreferencesDialog::PreferencesDialog(const AppSettings& current, QWidget* parent)
    : QDialog(parent), m_baseSettings(current) {
    setWindowTitle(QStringLiteral("LiteText 配置"));
    setWindowIcon(AppIcons::get(IconId::Preferences));
    resize(720, 480);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(10);

    auto* body = new QHBoxLayout();
    body->setSpacing(12);

    m_navList = new QListWidget(this);
    m_navList->setFixedWidth(160);
    m_navList->setIconSize(QSize(18, 18));
    m_navList->setStyleSheet(ThemeManager::instance().navListStyle());
    body->addWidget(m_navList);

    m_pagesStack = new QStackedWidget(this);
    body->addWidget(m_pagesStack, 1);
    root->addLayout(body, 1);

    auto* bottomRow = new QHBoxLayout();
    auto* resetBtn = new QPushButton(QStringLiteral("恢复默认"), this);
    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
    buttons->button(QDialogButtonBox::Apply)->setText(QStringLiteral("应用"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    bottomRow->addWidget(resetBtn);
    bottomRow->addStretch();
    bottomRow->addWidget(buttons);
    root->addLayout(bottomRow);

    connect(m_navList, &QListWidget::currentRowChanged, m_pagesStack, &QStackedWidget::setCurrentIndex);
    connect(resetBtn, &QPushButton::clicked, this, [this]() {
        m_baseSettings = AppSettings{};
        populateAll(m_baseSettings);
    });
    const auto apply = [this](bool closeAfter) {
        const auto settings = resultSettings();
        const QStringList paths = {
            settings.defaultSaveDir,
            settings.draftAutoSaveEnabled ? settings.customDraftDir : QString()
        };
        for (const auto& path : paths) {
            if (path.isEmpty()) continue;
            if (!QDir::isAbsolutePath(path) || (QFileInfo::exists(path) && !QFileInfo(path).isDir())) {
                m_navList->setCurrentRow(0);
                QMessageBox::warning(this, tr("目录不可用"), tr("请指定可以写入的绝对目录。\n%1").arg(path));
                return;
            }
        }
        for (const auto& path : paths) {
            if (path.isEmpty()) continue;
            QTemporaryFile probe(QDir(path).filePath(".litetext-XXXXXX"));
            if (!QDir().mkpath(path) || !QFileInfo(path).isDir() || !probe.open()) {
                m_navList->setCurrentRow(0);
                QMessageBox::warning(this, tr("目录不可用"), tr("请指定可以写入的绝对目录。\n%1").arg(path));
                return;
            }
        }
        emit applied(settings);
        if (closeAfter) accept();
    };
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [apply]() { apply(false); });
    connect(buttons, &QDialogButtonBox::accepted, this, [apply]() { apply(true); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    // Register built-in Phase 1 preference pages
    addPage(new FilesPrefsPage(this));
    addPage(new EditorPrefsPage(this));
    auto* aiPage = new AiShortcutsPrefsPage(this);
    connect(aiPage, &AiShortcutsPrefsPage::openAiSettingsRequested, this, &PreferencesDialog::openAiSettingsRequested);
    connect(aiPage, &AiShortcutsPrefsPage::openTemplateManagerRequested, this, &PreferencesDialog::openTemplateManagerRequested);
    addPage(aiPage);

    if (m_navList->count() > 0) {
        m_navList->setCurrentRow(0);
    }
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &PreferencesDialog::applyTheme);
}

void PreferencesDialog::applyTheme() {
    m_navList->setStyleSheet(ThemeManager::instance().navListStyle());
    for (int i = 0; i < m_pages.size(); ++i) m_navList->item(i)->setIcon(m_pages[i]->icon());
}

void PreferencesDialog::addPage(IPreferencesPage* page) {
    if (!page) return;
    page->setParent(m_pagesStack);
    page->loadFromSettings(m_baseSettings);
    m_pages.push_back(page);
    m_pagesStack->addWidget(page);
    m_navList->addItem(new QListWidgetItem(page->icon(), page->title()));
}

void PreferencesDialog::populateAll(const AppSettings& settings) {
    for (auto* page : m_pages) {
        page->loadFromSettings(settings);
    }
}

AppSettings PreferencesDialog::resultSettings() const {
    AppSettings result = m_baseSettings;
    for (auto* page : m_pages) {
        page->applyToSettings(result);
    }
    return result;
}

} // namespace litetext
