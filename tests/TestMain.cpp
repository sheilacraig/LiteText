#include "AiUnitTests.h"
#include "CoreUnitTests.h"
#include "IntegrationTests.h"

#include <QApplication>
#include <QStringList>
#include <QtTest/QtTest>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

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
    return status;
}
