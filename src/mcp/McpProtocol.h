#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>
#include <optional>

namespace PhotoCrap::Mcp
{
inline constexpr int MaxRequestBytes = 1024 * 1024;
inline constexpr int MaxResponseBytes = 8 * 1024 * 1024;
QString socketName();
int runStdioServer(int argc, char **argv, const QString &version);
QJsonArray tools();
QJsonObject adjustmentSchemas();
bool validate(const QJsonValue &value, const QJsonObject &schema, QString &error,
              const QString &path = QStringLiteral("arguments"));
bool validateTool(const QString &name, const QJsonObject &arguments, QString &error);
QJsonObject success(const QJsonObject &data);
QJsonObject failure(const QString &message);
QJsonObject callApplication(const QString &socket, const QString &tool, const QJsonObject &arguments);

class Session
{
public:
    using Handler = std::function<QJsonObject(const QString &, const QJsonObject &)>;
    explicit Session(const QString &version) : m_version(version) {}
    std::optional<QJsonObject> handle(const QJsonObject &request, const Handler &handler);
    static QJsonObject error(const QJsonValue &id, int code, const QString &message);

private:
    QString m_version;
    bool m_initialized = false, m_ready = false;
};
} // namespace PhotoCrap::Mcp
