#include "UpdateChecker.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QVersionNumber>

namespace
{
QVersionNumber stableVersion(QString text)
{
    static const QRegularExpression pattern(
        QStringLiteral("\\Av?(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\z"));
    if (!pattern.match(text).hasMatch())
        return {};
    if (text.startsWith('v'))
        text.remove(0, 1);
    const auto version = QVersionNumber::fromString(text);
    return version.segmentCount() == 3 ? version : QVersionNumber{};
}

QString packageName(const QString &version)
{
#if defined(Q_OS_MACOS) && defined(Q_PROCESSOR_ARM_64)
    return QStringLiteral("PhotoCrap-%1-Darwin-arm64.dmg").arg(version);
#elif defined(Q_OS_MACOS) && defined(Q_PROCESSOR_X86_64)
    return QStringLiteral("PhotoCrap-%1-Darwin-x86_64.dmg").arg(version);
#elif defined(Q_OS_WIN) && defined(Q_PROCESSOR_X86_64)
    return QStringLiteral("PhotoCrap-%1-Windows-AMD64.exe").arg(version);
#elif defined(Q_OS_LINUX) && defined(Q_PROCESSOR_X86_64)
    return QStringLiteral("PhotoCrap-%1-Linux-x86_64.AppImage").arg(version);
#else
    Q_UNUSED(version);
    return {};
#endif
}
}

UpdateChecker::UpdateChecker(QObject *parent, bool persist, const QUrl &endpoint, int timeoutMs)
    : QObject(parent), m_endpoint(endpoint), m_persist(persist), m_timeoutMs(timeoutMs)
{
    if (m_persist) {
        const QSettings settings;
        m_automaticChecks = settings.value("updates/automatic", true).toBool();
        m_lastAttempt = settings.value("updates/lastAttempt").toDateTime();
        applyRelease(settings.value("updates/latestRelease").toByteArray());
    }
}

void UpdateChecker::setAutomaticChecks(bool enabled)
{
    if (enabled == m_automaticChecks)
        return;
    m_automaticChecks = enabled;
    if (m_persist)
        QSettings().setValue("updates/automatic", enabled);
    emit automaticChecksChanged();
}

void UpdateChecker::checkAutomatically()
{
    if (!m_automaticChecks)
        return;
    const auto elapsed = m_lastAttempt.secsTo(QDateTime::currentDateTimeUtc());
    if (m_lastAttempt.isValid() && elapsed >= 0 && elapsed < 24 * 60 * 60)
        return;
    check();
}

void UpdateChecker::fail(const QString &message)
{
    m_error = message;
    m_state = Error;
    emit changed();
}

void UpdateChecker::check()
{
    if (m_state == Checking)
        return;
    m_state = Checking;
    m_latestVersion.clear();
    m_releaseUrl.clear();
    m_downloadUrl.clear();
    m_error.clear();
    m_lastAttempt = QDateTime::currentDateTimeUtc();
    if (m_persist)
        QSettings().setValue("updates/lastAttempt", m_lastAttempt);
    emit changed();

    QNetworkRequest request(m_endpoint);
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    request.setRawHeader("User-Agent", "PhotoCrap/" + QCoreApplication::applicationVersion().toUtf8());
    request.setTransferTimeout(m_timeoutMs);
    auto *reply = m_network.get(request);
    constexpr qint64 maximumResponse = 1024 * 1024;
    reply->setReadBufferSize(maximumResponse + 1);
    connect(reply, &QIODevice::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > maximumResponse) {
            reply->setProperty("responseTooLarge", true);
            reply->abort();
        }
    });
    // The transfer timeout only covers inactivity; also bound total request time.
    QTimer::singleShot(m_timeoutMs, reply, [reply] {
        if (!reply->isFinished())
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->property("responseTooLarge").toBool()) {
            fail(tr("Les informations de version reçues ne sont pas valides. Réessayez plus tard."));
            return;
        }
        if (reply->error() != QNetworkReply::NoError ||
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
            fail(tr("Impossible de vérifier les mises à jour. Réessayez lorsque la connexion sera disponible."));
            return;
        }
        const auto body = reply->readAll();
        if (!applyRelease(body)) {
            fail(tr("Les informations de version reçues ne sont pas valides. Réessayez plus tard."));
            return;
        }
        if (m_persist)
            QSettings().setValue("updates/latestRelease", body);
        emit changed();
    });
}

bool UpdateChecker::applyRelease(const QByteArray &body)
{
    if (body.size() > 1024 * 1024)
        return false;
    QJsonParseError error;
    const auto data = QJsonDocument::fromJson(body, &error);
    const auto release = data.object();
    const QString tag = release.value("tag_name").toString();
    const auto latest = stableVersion(tag);
    const auto current = stableVersion(QCoreApplication::applicationVersion());
    if (error.error != QJsonParseError::NoError || !data.isObject() || latest.isNull() ||
        current.isNull() || release.value("draft").toBool() ||
        release.value("prerelease").toBool())
        return false;
    m_latestVersion = latest.toString();
    // Build official URLs rather than opening arbitrary URLs from the response.
    m_releaseUrl = QUrl(QStringLiteral("https://github.com/fguilleme/PhotoCrap/releases/tag/") + tag);
    m_downloadUrl.clear();
    const auto package = packageName(m_latestVersion);
    for (const auto &value : release.value("assets").toArray()) {
        const auto asset = value.toObject();
        if (!package.isEmpty() && asset.value("name").toString() == package &&
            asset.value("state").toString() == QStringLiteral("uploaded")) {
            m_downloadUrl = QUrl(QStringLiteral("https://github.com/fguilleme/PhotoCrap/releases/download/") +
                                 tag + '/' + package);
            break;
        }
    }
    m_state = latest > current ? UpdateAvailable : UpToDate;
    return true;
}
