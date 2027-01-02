#include "FilesPrefsPage.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QMessageBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

namespace litetext {

FilesPrefsPage::FilesPrefsPage(QWidget* parent)
    : IPreferencesPage(parent) {
    auto* fileLayout = new QVBoxLayout(this);
    fileLayout->setContentsMargins(0, 0, 0, 0);
    fileLayout->setSpacing(10);

    auto* saveBox = new QGroupBox(QStringLiteral("文档保存设置"), this);
    auto* saveForm = new QFormLayout(saveBox);

    auto* saveDirRow = new QHBoxLayout();
    m_defaultSaveDirEdit = new QLineEdit(saveBox);
    m_defaultSaveDirEdit->setPlaceholderText(QStringLiteral("留空则使用系统「文档」目录"));
    auto* browseSaveBtn = new QPushButton(QStringLiteral("浏览..."), saveBox);
    auto* clearSaveBtn = new QPushButton(QStringLiteral("重置"), saveBox);
    saveDirRow->addWidget(m_defaultSaveDirEdit, 1);
    saveDirRow->addWidget(browseSaveBtn);
    saveDirRow->addWidget(clearSaveBtn);

    m_defaultSaveHint = new QLabel(saveBox);
    m_defaultSaveHint->setTextFormat(Qt::PlainText);
    m_defaultSaveHint->setWordWrap(true);
    m_defaultSaveHint->setStyleSheet(ThemeManager::instance().mutedHintStyle());

    m_defaultEolCombo = new QComboBox(saveBox);
    m_defaultEolCombo->addItem(QStringLiteral("Windows (CRLF)"), static_cast<int>(EolStyle::CRLF));
    m_defaultEolCombo->addItem(QStringLiteral("Unix / macOS (LF)"), static_cast<int>(EolStyle::LF));
    m_defaultEolCombo->addItem(QStringLiteral("经典 Mac (CR)"), static_cast<int>(EolStyle::CR));

    saveForm->addRow(QStringLiteral("默认保存路径："), saveDirRow);
    saveForm->addRow(QString(), m_defaultSaveHint);
    saveForm->addRow(QStringLiteral("新建默认换行符："), m_defaultEolCombo);
    fileLayout->addWidget(saveBox);

    m_restoreWorkspace = new QCheckBox(tr("启动时恢复工作区，并在本机暂存已打开文件的未保存修改"), this);
    m_restoreWorkspace->setToolTip(tr("保留标签顺序、固定状态、选区和滚动位置。异常退出后恢复副本不会自动写回原件。"));
    fileLayout->addWidget(m_restoreWorkspace);

    auto* draftBox = new QGroupBox(QStringLiteral("未命名草稿自动暂存"), this);
    auto* draftForm = new QFormLayout(draftBox);

    m_draftAutoSaveCheck = new QCheckBox(
        QStringLiteral("自动暂存未命名文档到临时目录（修改后立即保存、关闭软件免提醒、下次自动恢复）"), draftBox);

    auto* draftDirRow = new QHBoxLayout();
    m_customDraftDirEdit = new QLineEdit(draftBox);
    m_customDraftDirEdit->setPlaceholderText(QStringLiteral("留空则使用默认应用临时草稿目录"));
    m_browseDraftBtn = new QPushButton(QStringLiteral("浏览..."), draftBox);
    auto* openDraftBtn = new QPushButton(QStringLiteral("打开目录"), draftBox);
    draftDirRow->addWidget(m_customDraftDirEdit, 1);
    draftDirRow->addWidget(m_browseDraftBtn);
    draftDirRow->addWidget(openDraftBtn);

    m_draftDirHint = new QLabel(draftBox);
    m_draftDirHint->setTextFormat(Qt::PlainText);
    m_draftDirHint->setWordWrap(true);
    m_draftDirHint->setStyleSheet(ThemeManager::instance().mutedHintStyle());

    draftForm->addRow(QString(), m_draftAutoSaveCheck);
    draftForm->addRow(QStringLiteral("临时草稿目录："), draftDirRow);
    draftForm->addRow(QString(), m_draftDirHint);
    fileLayout->addWidget(draftBox);
    fileLayout->addStretch();

    connect(browseSaveBtn, &QPushButton::clicked, this, &FilesPrefsPage::onBrowseDefaultSaveDir);
    connect(clearSaveBtn, &QPushButton::clicked, this, [this]() {
        m_defaultSaveDirEdit->clear();
        updatePathHints();
    });
    connect(m_browseDraftBtn, &QPushButton::clicked, this, &FilesPrefsPage::onBrowseDraftDir);
    connect(openDraftBtn, &QPushButton::clicked, this, &FilesPrefsPage::onOpenDraftDir);
    connect(m_defaultSaveDirEdit, &QLineEdit::textChanged, this, &FilesPrefsPage::updatePathHints);
    connect(m_customDraftDirEdit, &QLineEdit::textChanged, this, &FilesPrefsPage::updatePathHints);
    connect(m_draftAutoSaveCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_customDraftDirEdit->setEnabled(on);
        m_browseDraftBtn->setEnabled(on);
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, [this]() {
        const auto style = ThemeManager::instance().mutedHintStyle();
        m_defaultSaveHint->setStyleSheet(style);
        m_draftDirHint->setStyleSheet(style);
    });
}

QIcon FilesPrefsPage::icon() const {
    return AppIcons::get(IconId::Save);
}

void FilesPrefsPage::loadFromSettings(const AppSettings& s) {
    m_defaultSaveDirEdit->setText(s.defaultSaveDir);
    const int eolIdx = m_defaultEolCombo->findData(static_cast<int>(s.defaultNewFileEol));
    m_defaultEolCombo->setCurrentIndex(eolIdx >= 0 ? eolIdx : 0);
    m_draftAutoSaveCheck->setChecked(s.draftAutoSaveEnabled);
    m_restoreWorkspace->setChecked(s.restoreWorkspace);
    m_customDraftDirEdit->setText(s.customDraftDir);
    m_customDraftDirEdit->setEnabled(s.draftAutoSaveEnabled);
    m_browseDraftBtn->setEnabled(s.draftAutoSaveEnabled);
    updatePathHints();
}

void FilesPrefsPage::applyToSettings(AppSettings& s) const {
    s.defaultSaveDir = m_defaultSaveDirEdit->text().trimmed();
    s.defaultNewFileEol = static_cast<EolStyle>(m_defaultEolCombo->currentData().toInt());
    s.draftAutoSaveEnabled = m_draftAutoSaveCheck->isChecked();
    s.restoreWorkspace = m_restoreWorkspace->isChecked();
    s.customDraftDir = m_customDraftDirEdit->text().trimmed();
}

void FilesPrefsPage::updatePathHints() {
    AppSettings preview;
    applyToSettings(preview);
    m_defaultSaveHint->setText(
        QStringLiteral("当前生效目录：%1").arg(QDir::toNativeSeparators(preview.effectiveDefaultSaveDir())));
    m_draftDirHint->setText(
        QStringLiteral("当前暂存目录：%1").arg(QDir::toNativeSeparators(preview.effectiveDraftDir())));
}

void FilesPrefsPage::onBrowseDefaultSaveDir() {
    AppSettings preview;
    applyToSettings(preview);
    const QString chosen = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择文档默认保存路径"), preview.effectiveDefaultSaveDir());
    if (!chosen.isEmpty()) {
        m_defaultSaveDirEdit->setText(QDir::toNativeSeparators(chosen));
    }
}

void FilesPrefsPage::onBrowseDraftDir() {
    AppSettings preview;
    applyToSettings(preview);
    const QString startDir = preview.effectiveDraftDir();
    const QString chosen = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择未命名草稿临时目录"), startDir);
    if (!chosen.isEmpty()) {
        m_customDraftDirEdit->setText(QDir::toNativeSeparators(chosen));
    }
}

void FilesPrefsPage::onOpenDraftDir() {
    AppSettings preview;
    applyToSettings(preview);
    const QString dir = preview.effectiveDraftDir();
    if (!QDir(dir).exists()) {
        QMessageBox::information(this, tr("草稿目录"), tr("目录尚不存在，请确认路径并保存设置。"));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

} // namespace litetext
