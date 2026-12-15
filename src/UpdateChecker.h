#pragma once

#include <QDateTime>
#include <QNetworkAccessManager>
#include <QObject>
#include <QUrl>

class UpdateChecker : public QObject
{
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY changed)
    Q_PROPERTY(QUrl releaseUrl READ releaseUrl NOTIFY changed)
    Q_PROPERTY(QUrl downloadUrl READ downloadUrl NOTIFY changed)
    Q_PROPERTY(QString errorString READ errorString NOTIFY changed)
    Q_PROPERTY(bool automaticChecks READ automaticChecks WRITE setAutomaticChecks NOTIFY automaticChecksChanged)

public:
    enum State { Idle, Checking, UpToDate, UpdateAvailable, Error };
    Q_ENUM(State)

    explicit UpdateChecker(QObject *parent = nullptr, bool persist = true,
                           const QUrl &endpoint = QUrl(QStringLiteral(
                               "https://api.github.com/repos/fguilleme/PhotoCrap/releases/latest")),
                           int timeoutMs = 15000);
    State state() const { return m_state; }
    QString latestVersion() const { return m_latestVersion; }
    QUrl releaseUrl() const { return m_releaseUrl; }
    QUrl downloadUrl() const { return m_downloadUrl; }
    QString errorString() const { return m_error; }
    bool automaticChecks() const { return m_automaticChecks; }
    void setAutomaticChecks(bool enabled);
    Q_INVOKABLE void check();
    Q_INVOKABLE void checkAutomatically();

signals:
    void changed();
    void automaticChecksChanged();

private:
    void fail(const QString &message);
    bool applyRelease(const QByteArray &body);
    QNetworkAccessManager m_network;
    QUrl m_endpoint, m_releaseUrl, m_downloadUrl;
    QDateTime m_lastAttempt;
    QString m_latestVersion, m_error;
    State m_state = Idle;
    bool m_persist, m_automaticChecks = true;
    int m_timeoutMs;
};
