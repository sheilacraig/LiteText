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
    // 草稿、标注、索引和配置均写入本次测试专用目录。
    QTemporaryDir profile;
    if (!profile.isValid()) return 1;
    litetext::AppPaths::setPortableBaseDir(profile.path());
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);

    QString onlySuite;
    QStringList qtArgs;
    qtArgs << QString::fromLocal8Bit(argv[0]);
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("--suite") && i + 1 < argc) {
            onlySuite = QString::fromLocal8Bit(argv[++i]).toLower();
        } else {
            qtArgs << arg;
        }
    }

    int status = 0;
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("core")) {
        litetext::CoreUnitTests coreSuite;
        status |= QTest::qExec(&coreSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("ai")) {
        litetext::AiUnitTests aiSuite;
        status |= QTest::qExec(&aiSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("integration")) {
        litetext::IntegrationTests integrationSuite;
        status |= QTest::qExec(&integrationSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("priority")) {
        litetext::PriorityRegressionTests prioritySuite;
        status |= QTest::qExec(&prioritySuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("language")) {
        litetext::LanguageTests languageSuite;
        status |= QTest::qExec(&languageSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("longline")) {
        litetext::LongLineTests longLineSuite;
        status |= QTest::qExec(&longLineSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("findbar")) {
        litetext::FindBarTests findBarSuite;
        status |= QTest::qExec(&findBarSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("theme")) {
        litetext::ThemeTests themeSuite;
        status |= QTest::qExec(&themeSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("phase2")) {
        litetext::PhaseTwoTests phaseTwoSuite;
        status |= QTest::qExec(&phaseTwoSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("phase3")) {
        litetext::data::PhaseThreeTests phaseThreeSuite;
        status |= QTest::qExec(&phaseThreeSuite, qtArgs);
    }
    if (onlySuite.isEmpty() || onlySuite == QStringLiteral("phase4")) {
        litetext::PhaseFourTests phaseFourSuite;
        status |= QTest::qExec(&phaseFourSuite, qtArgs);
    }
    return status;
}
