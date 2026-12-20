#pragma once

#include "IPreferencesPage.h"
#include "core/storage/AppSettings.h"

#include <QDialog>
#include <QVector>

class QListWidget;
class QStackedWidget;

namespace litetext {

// Extensible preferences shell hosting arbitrary registered IPreferencesPage plugins.
class PreferencesDialog : public QDialog {
    Q_OBJECT
public:
    explicit PreferencesDialog(const AppSettings& current, QWidget* parent = nullptr);

    void addPage(IPreferencesPage* page);
    AppSettings resultSettings() const;

signals:
    void applied(const AppSettings& settings);
    void openAiSettingsRequested();
    void openTemplateManagerRequested();

private:
    void populateAll(const AppSettings& settings);
    void applyTheme();

    AppSettings m_baseSettings;
    QListWidget* m_navList = nullptr;
    QStackedWidget* m_pagesStack = nullptr;
    QVector<IPreferencesPage*> m_pages;
};

} // namespace litetext
