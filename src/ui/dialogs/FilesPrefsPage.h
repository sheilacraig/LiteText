#pragma once

#include "IPreferencesPage.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace litetext {

class FilesPrefsPage final : public IPreferencesPage {
    Q_OBJECT
public:
    explicit FilesPrefsPage(QWidget* parent = nullptr);

    QString pageId() const override { return QStringLiteral("files"); }
    QString title() const override { return QStringLiteral("文件与保存"); }
    QIcon icon() const override;

    void loadFromSettings(const AppSettings& settings) override;
    void applyToSettings(AppSettings& settings) const override;

private slots:
    void onBrowseDefaultSaveDir();
    void onBrowseDraftDir();
    void onOpenDraftDir();
    void updatePathHints();

private:
    QLineEdit* m_defaultSaveDirEdit = nullptr;
    QLabel* m_defaultSaveHint = nullptr;
    QComboBox* m_defaultEolCombo = nullptr;
    QCheckBox* m_draftAutoSaveCheck = nullptr;
    QCheckBox* m_restoreWorkspace = nullptr;
    QLineEdit* m_customDraftDirEdit = nullptr;
    QPushButton* m_browseDraftBtn = nullptr;
    QLabel* m_draftDirHint = nullptr;
};

} // namespace litetext
