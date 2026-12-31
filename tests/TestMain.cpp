#include "AiUnitTests.h"
#include "CoreUnitTests.h"
#include "IntegrationTests.h"
#include "PriorityRegressionTests.h"
#include "LanguageTests.h"
#include "LongLineTests.h"
#include "PhaseTwoTests.h"
#include "PhaseThreeTests.h"
#include "PhaseFourTests.h"
#include "FindBarTests.h"
#include "ThemeTests.h"
#include "core/storage/AppPaths.h"

#include "core/async/SerialTaskQueue.h"
#include <QScopeGuard>
#include <QApplication>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest/QtTest>

int main(int argc, char* argv[]) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    const auto args = app.arguments();
    // 草稿、标注、索引和配置均写入本次测试专用目录。
    QTemporaryDir profile;
    if (!profile.isValid()) return 1;
    litetext::AppPaths::setPortableBaseDir(profile.path());
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);

    QString onlySuite;
    QStringList qtArgs;
    qtArgs << args.first();
    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
        if (arg == QStringLiteral("--suite")) {
            if (!onlySuite.isEmpty() || i + 1 >= args.size() || args.at(i + 1).isEmpty()) return 2;
            onlySuite = args.at(++i).toLower();
        } else {
            qtArgs << arg;
        }
    }

    int status = 0;
    bool ran = false;
    const auto selected = [&](QLatin1StringView name) {
        if (!onlySuite.isEmpty() && onlySuite != name) return false;
        ran = true;
        return true;
    };
    if (selected(QLatin1StringView("core"))) {
        litetext::CoreUnitTests coreSuite;
        status |= QTest::qExec(&coreSuite, qtArgs);
    }
    if (selected(QLatin1StringView("ai"))) {
        litetext::AiUnitTests aiSuite;
        status |= QTest::qExec(&aiSuite, qtArgs);
    }
    if (selected(QLatin1StringView("integration"))) {
        litetext::IntegrationTests integrationSuite;
        status |= QTest::qExec(&integrationSuite, qtArgs);
    }
    if (selected(QLatin1StringView("priority"))) {
        litetext::PriorityRegressionTests prioritySuite;
        status |= QTest::qExec(&prioritySuite, qtArgs);
    }
    if (selected(QLatin1StringView("language"))) {
        litetext::LanguageTests languageSuite;
        status |= QTest::qExec(&languageSuite, qtArgs);
    }
    if (selected(QLatin1StringView("longline"))) {
        litetext::LongLineTests longLineSuite;
        status |= QTest::qExec(&longLineSuite, qtArgs);
    }
    if (selected(QLatin1StringView("findbar"))) {
        litetext::FindBarTests findBarSuite;
        status |= QTest::qExec(&findBarSuite, qtArgs);
    }
    if (selected(QLatin1StringView("theme"))) {
        litetext::ThemeTests themeSuite;
        status |= QTest::qExec(&themeSuite, qtArgs);
    }
    if (selected(QLatin1StringView("phase2"))) {
        litetext::PhaseTwoTests phaseTwoSuite;
        status |= QTest::qExec(&phaseTwoSuite, qtArgs);
    }
    if (selected(QLatin1StringView("phase3"))) {
        litetext::data::PhaseThreeTests phaseThreeSuite;
        status |= QTest::qExec(&phaseThreeSuite, qtArgs);
    }
    if (selected(QLatin1StringView("phase4"))) {
        litetext::PhaseFourTests phaseFourSuite;
        status |= QTest::qExec(&phaseFourSuite, qtArgs);
    }
    if (!ran) {
        qCritical() << "未知测试套件" << onlySuite;
        return 2;
    }
    return status;
}
