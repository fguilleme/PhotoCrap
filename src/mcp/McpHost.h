#pragma once
#include <QJsonObject>
#include <QLocalServer>
#include <QMap>
#include <QObject>
#include <QSet>
#include <memory>

class Document;
class DocumentManager;
class QLocalSocket;
class QLockFile;

class McpHost final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    Q_PROPERTY(QString errorString READ errorString NOTIFY changed)
    Q_PROPERTY(QString lastTool READ lastTool NOTIFY changed)
    Q_PROPERTY(QString claudeConfiguration READ claudeConfiguration CONSTANT)
    Q_PROPERTY(QString codexCommand READ codexCommand CONSTANT)
    Q_PROPERTY(bool interactionBlocked MEMBER m_interactionBlocked)
public:
    explicit McpHost(DocumentManager *documents, QObject *parent = nullptr, bool persist = true,
                     const QString &socket = {});
    ~McpHost() override;
    bool enabled() const { return m_enabled; }
    QString errorString() const { return m_error; }
    QString lastTool() const { return m_lastTool; }
    QString claudeConfiguration() const;
    QString codexCommand() const;
    QString helperPath() const;
    QStringList helperArguments() const;
    void setEnabled(bool enabled);
    Q_INVOKABLE void copyConfiguration(const QString &client);
    QJsonObject call(const QString &tool, const QJsonObject &arguments);
signals:
    void changed();
private:
    void track(Document *document);
    void stop();
    QJsonObject state(Document *document) const;
    DocumentManager *m_documents;
    QLocalServer m_server;
    std::unique_ptr<QLockFile> m_lock;
    QSet<QLocalSocket *> m_clients;
    QMap<QString, QString> m_errors;
    QStringList m_errorOrder;
    QString m_socket, m_error, m_lastTool;
    bool m_persist, m_enabled = false, m_interactionBlocked = false;
};
