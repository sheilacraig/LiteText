#pragma once
#include "ui/icons/AppIcons.h"
#include <QPixmapCache>

#include "core/storage/AppPaths.h"
#include "core/storage/AppSettings.h"
#include "ui/MainWindow.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/dialogs/PreferencesDialog.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/theme/ThemeManager.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QAction>
#include <QActionGroup>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QMenuBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

class ThemeTests : public QObject {
    Q_OBJECT
private:
    QString m_originalMode;
    QString m_originalPortableDir;
    std::unique_ptr<QTemporaryDir> m_directory;

    static int sciColor(const QColor& color) {
        return color.red() | (color.green() << 8) | (color.blue() << 16);
    }

private slots:
    void test_icons_rebuild_after_platform_cache_cleanup() {
        ThemeManager::instance().setThemeById("light");
        const auto retained = AppIcons::get(IconId::Copy);
        const auto light = retained.pixmap(20).toImage();
        ThemeManager::instance().setThemeById("dark");
        QVERIFY(retained.pixmap(20).toImage() != light);
        QCOMPARE(retained.pixmap(20).toImage(), AppIcons::get(IconId::Copy).pixmap(20).toImage());
        QCOMPARE(ThemeManager::instance().parent(), static_cast<QObject*>(qApp));
        const auto logo = AppIcons::appIcon().pixmap(48).toImage();
        const auto eye = AppIcons::get(IconId::PreviewEye).pixmap(16).toImage();
        QVERIFY(!logo.isNull() && !eye.isNull());
        QPixmapCache::clear();
        QCOMPARE(AppIcons::appIcon().pixmap(48).toImage(), logo);
        QCOMPARE(AppIcons::get(IconId::PreviewEye).pixmap(16).toImage(), eye);
    }

    void init() {
        m_originalMode = ThemeManager::instance().selectedThemeId();
        m_originalPortableDir = AppPaths::portableBaseDir();
        m_directory = std::make_unique<QTemporaryDir>();
        QVERIFY(m_directory->isValid());
        AppPaths::setPortableBaseDir(m_directory->path());
    }

    void cleanup() {
        auto& manager = ThemeManager::instance();
        manager.setThemeById(QStringLiteral("light"));
        manager.setThemeById(m_originalMode);
        AppPaths::setPortableBaseDir(m_originalPortableDir);
        m_directory.reset();
    }

    void test_defaults_legacy_settings_and_invalid_mode() {
        QCOMPARE(AppSettings{}.themeId, QStringLiteral("system"));
        const auto path = m_directory->filePath(QStringLiteral("settings.json"));
        QCOMPARE(AppSettingsStore::load(path).themeId, QStringLiteral("system"));
        for (const auto& id : {QStringLiteral("light"), QStringLiteral("dark"),
                              QStringLiteral("system"), QStringLiteral("invalid"), QString()}) {
            {
                QFile file(path);
                QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
                QVERIFY(file.write(QJsonDocument(QJsonObject{{QStringLiteral("themeId"), id}}).toJson()) > 0);
            }
            QCOMPARE(AppSettingsStore::load(path).themeId,
                id == QStringLiteral("light") || id == QStringLiteral("dark") ? id : QStringLiteral("system"));
        }
        AppSettings settings;
        QVERIFY(AppSettingsStore::save(settings, path));
        QCOMPARE(AppSettingsStore::load(path).themeId, QStringLiteral("system"));
    }

    void test_system_notifications_and_manual_override() {
        auto& manager = ThemeManager::instance();
        manager.setThemeById(QStringLiteral("system"));
        auto* hints = QGuiApplication::styleHints();
        // 模拟 Qt 平台发出的系统主题通知，不修改用户的 Windows 外观设置。
        hints->colorSchemeChanged(Qt::ColorScheme::Dark);
        QCOMPARE(manager.currentThemeId(), QStringLiteral("dark"));
        QCOMPARE(manager.selectedThemeId(), QStringLiteral("system"));
        QCOMPARE(QApplication::palette().color(QPalette::Window), ThemePalette::dark().windowBg);
        QCOMPARE(QApplication::palette().color(QPalette::HighlightedText), ThemePalette::dark().windowBg);
        const auto foreground = QStringLiteral("color: ") + ThemePalette::dark().windowBg.name();
        QVERIFY(manager.primaryAccentButtonStyle().contains(foreground));
        QVERIFY(manager.primarySuccessButtonStyle().contains(foreground));
        hints->colorSchemeChanged(Qt::ColorScheme::Light);
        QCOMPARE(manager.currentThemeId(), QStringLiteral("light"));
        QSignalSpy colors(&manager, &ThemeManager::themeChanged);
        QSignalSpy preference(&manager, &ThemeManager::themePreferenceChanged);
        manager.setThemeById(QStringLiteral("light"));
        QCOMPARE(colors.count(), 0);
        QCOMPARE(preference.count(), 1);
        hints->colorSchemeChanged(Qt::ColorScheme::Dark);
        QCOMPARE(manager.currentThemeId(), QStringLiteral("light"));
        manager.setThemeById(QStringLiteral("dark"));
        hints->colorSchemeChanged(Qt::ColorScheme::Light);
        QCOMPARE(manager.currentThemeId(), QStringLiteral("dark"));
        manager.setThemeById(QStringLiteral("system"));
        QCOMPARE(manager.currentThemeId(), hints->colorScheme() == Qt::ColorScheme::Dark
            ? QStringLiteral("dark") : QStringLiteral("light"));
        hints->colorSchemeChanged(Qt::ColorScheme::Dark);
        hints->colorSchemeChanged(Qt::ColorScheme::Light);
        QCOMPARE(manager.currentThemeId(), QStringLiteral("light"));
        QVERIFY(!QFile::exists(AppSettingsStore::configFilePath()));
    }

    void test_menu_choices_are_exclusive_and_survive_restart() {
        MainWindow window(false);
        auto settings = window.appSettings();
        settings.draftAutoSaveEnabled = false;
        window.setAppSettings(settings);
        auto* commands = window.commandRegistry();
        QCOMPARE(commands->action(CommandId::ViewThemeSystem)->actionGroup()->checkedAction(),
            commands->action(CommandId::ViewThemeSystem));
        const auto verify = [&](CommandId chosen, const QString& expected) {
            commands->action(chosen)->trigger();
            QCOMPARE(window.appSettings().themeId, expected);
            QCOMPARE(AppSettingsStore::load().themeId, expected);
            QCOMPARE(ThemeManager::instance().selectedThemeId(), expected);
            int checked = 0;
            for (const auto id : {CommandId::ViewThemeSystem, CommandId::ViewThemeLight, CommandId::ViewThemeDark}) {
                checked += commands->action(id)->isChecked();
                QCOMPARE(commands->action(id)->isChecked(), id == chosen);
            }
            QCOMPARE(checked, 1);
            QCOMPARE(commands->action(chosen)->actionGroup()->checkedAction(), commands->action(chosen));
            MainWindow restarted(true);
            QCOMPARE(restarted.appSettings().themeId, expected);
            QVERIFY(restarted.commandRegistry()->action(chosen)->isChecked());
        };
        verify(CommandId::ViewThemeDark, QStringLiteral("dark"));
        verify(CommandId::ViewThemeLight, QStringLiteral("light"));
        verify(CommandId::ViewThemeSystem, QStringLiteral("system"));
    }

    void test_preferences_apply_and_cancel_and_live_palette() {
        MainWindow window(false);
        window.show();
        PreferencesDialog dialog(window.appSettings(), &window);
        connect(&dialog, &PreferencesDialog::applied, &window,
            [&](const AppSettings& settings) { window.setAppSettings(settings, true); });
        auto* combo = dialog.findChild<QComboBox*>(QStringLiteral("themeModeCombo"));
        auto* buttons = dialog.findChild<QDialogButtonBox*>();
        QVERIFY(combo);
        QVERIFY(buttons);
        QCOMPARE(combo->count(), 3);
        QCOMPARE(combo->currentData().toString(), QStringLiteral("system"));
        dialog.findChild<QListWidget*>()->setCurrentRow(1);
        dialog.show();
        for (const auto& id : {QStringLiteral("light"), QStringLiteral("dark"), QStringLiteral("system")}) {
            combo->setCurrentIndex(combo->findData(id));
            buttons->button(QDialogButtonBox::Apply)->click();
            QCoreApplication::processEvents();
            QCOMPARE(window.appSettings().themeId, id);
            QCOMPARE(AppSettingsStore::load().themeId, id);
            const auto chosen = id == QStringLiteral("system") ? CommandId::ViewThemeSystem
                : id == QStringLiteral("dark") ? CommandId::ViewThemeDark : CommandId::ViewThemeLight;
            auto* action = window.commandRegistry()->action(chosen);
            QCOMPARE(action->actionGroup()->checkedAction(), action);
            action->trigger();
            QVERIFY(action->isChecked());
            QCOMPARE(window.appSettings().themeId, id);
            QCOMPARE(dialog.palette().color(QPalette::Window), ThemeManager::instance().palette().windowBg);
            QCOMPARE(combo->palette().color(QPalette::Text), ThemeManager::instance().palette().textPrimary);
            QVERIFY(dialog.grab().save(m_directory->path() +
                QStringLiteral("/theme-settings-%1.png").arg(id)));
        }
        const auto saved = window.appSettings().themeId;
        combo->setCurrentIndex(combo->findData(QStringLiteral("dark")));
        buttons->button(QDialogButtonBox::Cancel)->click();
        QCOMPARE(window.appSettings().themeId, saved);
        QCOMPARE(AppSettingsStore::load().themeId, saved);
    }

    void test_theme_changes_keep_editing_and_find_state() {
        MainWindow window(false);
        window.resize(1100, 650);
        window.show();
        auto* view = window.currentScintillaView();
        const auto text = QStringLiteral("{\"主题\":\"中文高亮\",\"选择\":\"浅色或深色\"}\n中文高亮\n").toUtf8();
        view->setInitialContent(text, true);
        view->document()->setLanguage(TextLanguage::Json);
        view->insertUtf8AtCaret(" ");
        auto* bar = window.findReplaceBar();
        bar->openFind(QStringLiteral("中文"));
        bar->findNextAction();
        bar->countMatchesAction();
        QTRY_COMPARE_WITH_TIMEOUT(bar->cachedMatchCount(), 2LL, 2000);
        const auto version = view->document()->contentVersion();
        const auto selected = view->document()->selection();
        const auto content = view->document()->allBytes();
        const auto scans = bar->matchScanDispatchCount();
        for (const auto& id : {QStringLiteral("light"), QStringLiteral("dark"), QStringLiteral("system")}) {
            const auto command = id == QStringLiteral("system") ? CommandId::ViewThemeSystem
                : id == QStringLiteral("dark") ? CommandId::ViewThemeDark : CommandId::ViewThemeLight;
            window.commandRegistry()->action(command)->trigger();
            QTest::qWait(50);
            const auto& palette = ThemeManager::instance().palette();
            QCOMPARE(window.palette().color(QPalette::Window), palette.windowBg);
            QCOMPARE(window.menuBar()->palette().color(QPalette::WindowText), palette.textPrimary);
            QCOMPARE(bar->palette().color(QPalette::Text), palette.textPrimary);
            QCOMPARE(view->send(SCI_STYLEGETBACK, STYLE_DEFAULT), sciColor(palette.editorBg));
            QCOMPARE(view->send(SCI_INDICGETFORE, ScintillaEditorView::kSearchMatchIndicator), sciColor(palette.warningBorder));
            QVERIFY(view->send(SCI_INDICATORVALUEAT, ScintillaEditorView::kCurrentSearchMatchIndicator, selected.startByte));
            QCOMPARE(bar->cachedMatchCount(), 2LL);
            QCOMPARE(bar->matchScanDispatchCount(), scans);
            QCOMPARE(view->document()->contentVersion(), version);
            QCOMPARE(view->document()->allBytes(), content);
            QCOMPARE(view->document()->selection().startByte, selected.startByte);
            QVERIFY(view->document()->isModified());
            QVERIFY(view->document()->canUndo());
            QVERIFY(window.grab().save(m_directory->path() +
                QStringLiteral("/theme-main-%1.png").arg(id)));
        }
    }
};

} // namespace litetext
