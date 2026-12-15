#include "UpdateChecker.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

namespace
{
class ReleaseServer
{
public:
    QTcpServer server;
    QByteArray body;
    int status = 200, requests = 0;
    bool stalled = false;

    ReleaseServer()
    {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (auto *socket = server.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    auto received = socket->property("request").toByteArray() + socket->readAll();
                    socket->setProperty("request", received);
                    if (!received.contains("\r\n\r\n") || socket->property("sent").toBool())
                        return;
                    socket->setProperty("sent", true);
                    ++requests;
                    if (stalled)
                        return;
                    socket->write("HTTP/1.1 " + QByteArray::number(status) + " Response\r\n"
                                  "Content-Type: application/json\r\nConnection: close\r\n"
                                  "Content-Length: " + QByteArray::number(body.size()) +
                                  "\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            }
        });
    }
    QUrl url() const
    {
        return QUrl(QStringLiteral("http://127.0.0.1:%1/releases/latest").arg(server.serverPort()));
    }
    void release(const QString &tag)
    {
        body = QJsonDocument(QJsonObject{{"tag_name", tag}, {"draft", false},
                                        {"prerelease", false}, {"assets", QJsonArray{}}})
                   .toJson(QJsonDocument::Compact);
    }
};
}

class UpdateCheckerTest : public QObject
{
    Q_OBJECT
    QTemporaryDir m_settings;

private slots:
    void initTestCase()
    {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("PhotoCrapUpdateTests");
        QCoreApplication::setApplicationName("UpdateChecker");
        QCoreApplication::setApplicationVersion("0.30.3");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.path());
    }
    void init() { QSettings().clear(); }

    void versionComparison_data()
    {
        QTest::addColumn<QString>("tag");
        QTest::addColumn<bool>("newer");
        QTest::newRow("equal") << "v0.30.3" << false;
        QTest::newRow("older") << "v0.29.99" << false;
        QTest::newRow("patch") << "v0.30.4" << true;
        QTest::newRow("numeric-not-lexical") << "v0.30.10" << true;
        QTest::newRow("minor") << "v0.31.0" << true;
        QTest::newRow("no-prefix") << "1.0.0" << true;
    }
    void versionComparison()
    {
        QFETCH(QString, tag);
        QFETCH(bool, newer);
        ReleaseServer server;
        QVERIFY(server.server.isListening());
        server.release(tag);
        UpdateChecker checker(nullptr, false, server.url());
        checker.check();
        QCOMPARE(checker.state(), UpdateChecker::Checking);
        QTRY_VERIFY(checker.state() != UpdateChecker::Checking);
        QCOMPARE(checker.state(), newer ? UpdateChecker::UpdateAvailable : UpdateChecker::UpToDate);
        QCOMPARE(server.requests, 1);
        QVERIFY(checker.errorString().isEmpty());
        QCOMPARE(checker.releaseUrl().toString(),
                 QStringLiteral("https://github.com/fguilleme/PhotoCrap/releases/tag/") + tag);
        QVERIFY(checker.downloadUrl().isEmpty()); // A missing package still offers the release page.
    }

    void selectsOfficialPackageForRunningArchitecture()
    {
        ReleaseServer server;
        QJsonArray assets;
        for (const auto &suffix : {"Darwin-arm64.dmg", "Darwin-x86_64.dmg", "Windows-AMD64.exe",
                                   "Linux-x86_64.AppImage"})
            assets.append(QJsonObject{{"name", QStringLiteral("PhotoCrap-0.31.0-") + suffix},
                                       {"state", "uploaded"},
                                       {"browser_download_url", "https://unrelated.invalid/file"}});
        server.body = QJsonDocument(QJsonObject{{"tag_name", "v0.31.0"}, {"assets", assets},
                                                 {"html_url", "https://unrelated.invalid/page"}})
                          .toJson();
        UpdateChecker checker(nullptr, false, server.url());
        checker.check();
        QTRY_COMPARE(checker.state(), UpdateChecker::UpdateAvailable);
        QString suffix;
#if defined(Q_OS_MACOS) && defined(Q_PROCESSOR_ARM_64)
        suffix = "Darwin-arm64.dmg";
#elif defined(Q_OS_MACOS) && defined(Q_PROCESSOR_X86_64)
        suffix = "Darwin-x86_64.dmg";
#elif defined(Q_OS_WIN) && defined(Q_PROCESSOR_X86_64)
        suffix = "Windows-AMD64.exe";
#elif defined(Q_OS_LINUX) && defined(Q_PROCESSOR_X86_64)
        suffix = "Linux-x86_64.AppImage";
#else
        QVERIFY(checker.downloadUrl().isEmpty());
        return;
#endif
        QCOMPARE(checker.downloadUrl().toString(),
                 QStringLiteral("https://github.com/fguilleme/PhotoCrap/releases/download/"
                                "v0.31.0/PhotoCrap-0.31.0-") + suffix);
    }

    void invalidResponses_data()
    {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("status");
        QTest::newRow("http-error") << QByteArray("{}") << 503;
        QTest::newRow("not-json") << QByteArray("<html>Service unavailable</html>") << 200;
        QTest::newRow("missing-version") << QByteArray("{}") << 200;
        QTest::newRow("draft") << QByteArray(R"({"tag_name":"v0.31.0","draft":true})") << 200;
        QTest::newRow("prerelease") << QByteArray(R"({"tag_name":"v0.31.0","prerelease":true})") << 200;
        QTest::newRow("suffix") << QByteArray(R"({"tag_name":"v0.31.0-beta.1"})") << 200;
        QTest::newRow("bad-tag") << QByteArray(R"({"tag_name":"../elsewhere"})") << 200;
        QTest::newRow("tag-newline") << QByteArray(R"({"tag_name":"v0.31.0\n"})") << 200;
        QTest::newRow("oversized") << QByteArray(1024 * 1024 + 128, 'x') << 200;
    }
    void invalidResponses()
    {
        QFETCH(QByteArray, body);
        QFETCH(int, status);
        ReleaseServer server;
        server.body = body;
        server.status = status;
        UpdateChecker checker(nullptr, false, server.url());
        checker.check();
        QTRY_COMPARE(checker.state(), UpdateChecker::Error);
        QVERIFY(!checker.errorString().isEmpty());
        QVERIFY(checker.downloadUrl().isEmpty());
        QVERIFY(checker.releaseUrl().isEmpty());
    }

    void timeoutCanBeRetried()
    {
        ReleaseServer server;
        server.stalled = true;
        server.release("v0.31.0");
        UpdateChecker checker(nullptr, false, server.url(), 100);
        checker.check();
        checker.check(); // A second click shares the request already in progress.
        QTRY_COMPARE(checker.state(), UpdateChecker::Error);
        QCOMPARE(server.requests, 1);
        server.stalled = false;
        checker.check();
        QTRY_COMPARE(checker.state(), UpdateChecker::UpdateAvailable);
        QCOMPARE(server.requests, 2);
    }

    void automaticChecksAreOptionalAndDaily()
    {
        ReleaseServer server;
        server.release("v0.30.3");
        UpdateChecker checker(nullptr, true, server.url());
        checker.setAutomaticChecks(false);
        checker.checkAutomatically();
        QCOMPARE(checker.state(), UpdateChecker::Idle);
        UpdateChecker restored(nullptr, true, server.url());
        QVERIFY(!restored.automaticChecks());
        checker.setAutomaticChecks(true);
        checker.checkAutomatically();
        QTRY_COMPARE(checker.state(), UpdateChecker::UpToDate);
        QCOMPARE(server.requests, 1);
        checker.checkAutomatically();
        QCOMPARE(checker.state(), UpdateChecker::UpToDate);
        UpdateChecker later(nullptr, true, server.url());
        later.checkAutomatically();
        QCOMPARE(later.state(), UpdateChecker::UpToDate);
        later.check(); // A manual check bypasses the daily limit.
        QTRY_COMPARE(later.state(), UpdateChecker::UpToDate);
        QCOMPARE(server.requests, 2);
    }

    void updateNoticeSurvivesRestartAndDisappearsAfterUpgrade()
    {
        ReleaseServer server;
        server.release("v0.31.0");
        UpdateChecker checker(nullptr, true, server.url());
        checker.check();
        QTRY_COMPARE(checker.state(), UpdateChecker::UpdateAvailable);
        UpdateChecker restarted(nullptr, true, server.url());
        restarted.checkAutomatically();
        QCOMPARE(restarted.state(), UpdateChecker::UpdateAvailable);
        QCOMPARE(restarted.latestVersion(), QStringLiteral("0.31.0"));
        QCOMPARE(server.requests, 1);
        QCoreApplication::setApplicationVersion("0.31.0");
        UpdateChecker upgraded(nullptr, true, server.url());
        QCoreApplication::setApplicationVersion("0.30.3");
        QCOMPARE(upgraded.state(), UpdateChecker::UpToDate);
        QSettings().setValue("updates/latestRelease", "not json");
        UpdateChecker corruptCache(nullptr, true, server.url());
        QCOMPARE(corruptCache.state(), UpdateChecker::Idle);
    }
};

QTEST_GUILESS_MAIN(UpdateCheckerTest)
#include "UpdateCheckerTest.moc"
