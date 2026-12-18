#pragma once

#include "core/storage/AppSettings.h"

#include <QIcon>
#include <QString>
#include <QWidget>

namespace litetext {

// Extensible preference page contract (Phase 2-5 settings categories plug in via PreferencesDialog::addPage).
class IPreferencesPage : public QWidget {
    Q_OBJECT
public:
    explicit IPreferencesPage(QWidget* parent = nullptr) : QWidget(parent) {}
    ~IPreferencesPage() override = default;

    virtual QString pageId() const = 0;
    virtual QString title() const = 0;
    virtual QIcon icon() const = 0;

    virtual void loadFromSettings(const AppSettings& settings) = 0;
    virtual void applyToSettings(AppSettings& settings) const = 0;
};

} // namespace litetext
