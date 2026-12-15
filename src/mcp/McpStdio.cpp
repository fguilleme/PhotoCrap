#include "McpProtocol.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <iostream>
#include <limits>
#include <vector>

namespace PhotoCrap::Mcp
{
int runStdioServer(int argc, char **argv, const QString &version)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("photocrap-mcp");
    app.setApplicationVersion(version);
    auto args = app.arguments();
    args.removeAll(QStringLiteral("--mcp"));
    if (args.contains("--version")) {
        std::cout << "PhotoCrap MCP " << version.toStdString() << '\n';
        return 0;
    }
    QString socket = PhotoCrap::Mcp::socketName();
    if (args.size() == 3 && args[1] == "--socket" && !args[2].isEmpty())
        socket = args[2];
    else if (args.size() != 1) {
        std::cerr << "Usage: photocrap-mcp [--socket NAME | --version]\n";
        return 2;
    }
    PhotoCrap::Mcp::Session session(app.applicationVersion());
    const auto write = [](const QJsonObject &value) {
        std::cout << QJsonDocument(value).toJson(QJsonDocument::Compact).constData() << '\n' << std::flush;
    };
    std::vector<char> buffer(PhotoCrap::Mcp::MaxRequestBytes + 2);
    while (true) {
        std::cin.getline(buffer.data(), std::streamsize(buffer.size()));
        if (std::cin.bad() || (std::cin.eof() && std::cin.gcount() == 0))
            break;
        if (std::cin.fail() && !std::cin.eof()) {
            std::cin.clear();
            std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
            write(PhotoCrap::Mcp::Session::error(QJsonValue::Null, -32700, "Message too large"));
            continue;
        }
        const int length = int(std::cin.gcount()) - (std::cin.eof() ? 0 : 1);
        if (length > PhotoCrap::Mcp::MaxRequestBytes) {
            write(PhotoCrap::Mcp::Session::error(QJsonValue::Null, -32700, "Message too large"));
            continue;
        }
        const QByteArray line(buffer.data(), length);
        if (line.trimmed().isEmpty())
            continue;
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(line, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            write(PhotoCrap::Mcp::Session::error(QJsonValue::Null,
                  error.error != QJsonParseError::NoError ? -32700 : -32600, "Invalid JSON-RPC message"));
            continue;
        }
        const auto response = session.handle(document.object(), [&](const QString &tool, const QJsonObject &arguments) {
            return PhotoCrap::Mcp::callApplication(socket, tool, arguments);
        });
        if (response)
            write(*response);
    }
    return 0;
}

} // namespace PhotoCrap::Mcp
