#include "DocumentManager.h"
#include "ai/AiSettings.h"
#include "mcp/McpHost.h"
#include "mcp/McpProtocol.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

using namespace PhotoCrap::Mcp;
namespace
{
QJsonObject request(const QString &method, const QJsonObject &params = {}, int id = 1)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
}
QJsonObject init()
{
    return request("initialize", {{"protocolVersion", "2025-11-25"},
        {"capabilities", QJsonObject{}}, {"clientInfo", QJsonObject{{"name", "test"}, {"version", "1"}}}});
}
void ready(Session &session)
{
    session.handle(init(), {});
    session.handle({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, {});
}
QJsonObject data(const QJsonObject &result) { return result.value("structuredContent").toObject(); }
QString testSocket()
{
    const auto name = "photocrap-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
#ifdef Q_OS_WIN
    return name;
#elif defined(Q_OS_MACOS)
    // Qt 6.8 resolves the macOS temp directory through /private/var/folders.
    // Adding the UUID there can exceed the 104-byte sun_path, including NUL.
    return QStringLiteral("/private/tmp/") + name;
#else
    // Qt versions can resolve relative socket names in different temporary directories.
    return QDir::temp().filePath(name);
#endif
}
}

class McpTest : public QObject
{
    Q_OBJECT
private slots:
    void protocolLifecycleAndErrors()
    {
        Session session("0.30.3");
        auto response = session.handle(request("tools/list"), {});
        QCOMPARE(response->value("error").toObject().value("code").toInt(), -32000);
        auto initialize = init();
        auto params = initialize.value("params").toObject();
        params["protocolVersion"] = "2099-01-01";
        initialize["params"] = params;
        response = session.handle(initialize, {});
        QCOMPARE(response->value("result").toObject().value("protocolVersion").toString(), "2025-11-25");
        QVERIFY(!session.handle({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, {}));
        response = session.handle(request("tools/list"), {});
        QCOMPARE(response->value("result").toObject().value("tools").toArray().size(), 14);
        response = session.handle(request("not_a_method"), {});
        QCOMPARE(response->value("error").toObject().value("code").toInt(), -32601);
        response = session.handle(request("tools/call", {{"name", "not_a_tool"}}), {});
        QCOMPARE(response->value("error").toObject().value("code").toInt(), -32602);
        bool called = false;
        response = session.handle(request("tools/call", {{"name", "list_documents"}}),
            [&](const QString &tool, const QJsonObject &) {
                called = tool == "list_documents";
                return success({{"count", 0}});
            });
        QVERIFY(called);
        QVERIFY(response->value("result").toObject().contains("structuredContent"));
        QVERIFY(!session.handle({{"jsonrpc", "2.0"}, {"method", "tools/call"}}, {}));
        response = session.handle(init(), {});
        QVERIFY(response->contains("error"));
    }

    void schemasRejectMalformedAndOutOfRangeArguments()
    {
        QString error;
        QVERIFY(!validateTool("create_document", {{"width", 0}, {"height", 64}}, error));
        QVERIFY(!validateTool("create_document", {{"width", 16.5}, {"height", 64}}, error));
        QVERIFY(!validateTool("create_document", {{"width", 64}, {"height", 64}, {"bits", 32}}, error));
        QVERIFY(!validateTool("get_preview", {{"max_size", 2048}}, error));
        QVERIFY(!validateTool("list_documents", {{"execute", "anything"}}, error));
        QVERIFY(!validateTool("set_adjustment", {{"parameters", QJsonObject{}}}, error));
        QVERIFY(validateTool("create_document", {{"width", 64}, {"height", 64}, {"bits", 16}}, error));
        const auto schema = adjustmentSchemas().value("exposure").toObject();
        QVERIFY(!validate(QJsonObject{{"gamma", 0}}, schema, error));
        QVERIFY(!validate(QJsonObject{{"exposure", "one"}}, schema, error));
        QVERIFY(!validate(QJsonObject{{"_internal", 7}}, schema, error));
        QVERIFY(validate(QJsonObject{{"exposure", -1.5}, {"gamma", 1.2}}, schema, error));
    }

    void optInAndExclusiveOwnership()
    {
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        const auto socket = testSocket();
        McpHost first(&documents, nullptr, false, socket), second(&documents, nullptr, false, socket);
        QVERIFY(!first.enabled());
        QVERIFY(first.call("list_documents", {}).value("isError").toBool());
        first.setEnabled(true);
        QVERIFY2(first.enabled(), qPrintable(first.errorString()));
        second.setEnabled(true);
        QVERIFY(!second.enabled());
        QCOMPARE(second.errorString(), McpHost::tr("Une autre instance de PhotoCrap utilise déjà le serveur MCP."));
        QVERIFY(!first.call("list_documents", {}).value("isError").toBool());
        first.setEnabled(false);
        second.setEnabled(true);
        QVERIFY2(second.enabled(), qPrintable(second.errorString()));
        auto configuration = QJsonDocument::fromJson(second.claudeConfiguration().toUtf8()).object();
        QVERIFY(configuration.value("mcpServers").toObject().contains("photocrap"));
        QVERIFY(second.codexCommand().contains("codex mcp add photocrap --"));
    }

#ifdef Q_OS_MACOS
    void socketListenFailureReleasesLock()
    {
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        const auto socket = testSocket() + QString(80, 'x');
        McpHost host(&documents, nullptr, false, socket);
        host.setEnabled(true);
        QVERIFY(!host.enabled());
        QVERIFY2(host.errorString().contains(socket), qPrintable(host.errorString()));
        QVERIFY(!QFile::exists(socket + ".lock"));
    }
#endif

    void stableLayersAdjustmentsPreviewAndUndo()
    {
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        McpHost host(&documents, nullptr, false, testSocket());
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        auto result = host.call("create_document", {{"width", 64}, {"height", 48}, {"transparent", false}});
        QVERIFY(!result.value("isError").toBool());
        const auto id = data(result).value("documentId").toString();
        QVERIFY(!id.isEmpty());
        result = host.call("add_adjustment", {{"document_id", id}, {"type", "exposure"}});
        QVERIFY(!result.value("isError").toBool());
        const auto layer = data(result).value("activeLayerId").toString();
        result = host.call("add_adjustment", {{"type", "grain"}});
        QVERIFY(!result.value("isError").toBool());
        const int before = documents.activeDocument()->historyIndex();
        result = host.call("set_adjustment", {{"layer_id", layer},
            {"parameters", QJsonObject{{"exposure", -1.0}, {"gamma", 1.0}}}});
        QVERIFY2(!result.value("isError").toBool(), qPrintable(QJsonDocument(result).toJson()));
        QCOMPARE(documents.activeDocument()->historyIndex(), before + 1);
        const auto corrected = documents.activeDocument()->composite();
        QVERIFY(corrected.pixelColor(0, 0).red() < 250);
        result = host.call("get_preview", {{"max_size", 64}});
        QVERIFY(!result.value("isError").toBool());
        const auto imageBlock = result.value("content").toArray().last().toObject();
        QCOMPARE(imageBlock.value("mimeType").toString(), "image/png");
        const auto image = QImage::fromData(QByteArray::fromBase64(imageBlock.value("data").toString().toLatin1()));
        QCOMPARE(image.size(), QSize(64, 48));
        QCOMPARE(image.pixelColor(0, 0).rgb(), corrected.pixelColor(0, 0).rgb());
        result = host.call("history", {{"action", "undo"}});
        QVERIFY(!result.value("isError").toBool());
        QCOMPARE(documents.activeDocument()->historyIndex(), before);
        QVERIFY(documents.activeDocument()->composite() != corrected);
        host.call("history", {{"action", "redo"}});
        QCOMPARE(documents.activeDocument()->composite(), corrected);
        const int valid = documents.activeDocument()->historyIndex();
        result = host.call("set_adjustment", {{"layer_id", layer}, {"parameters", QJsonObject{{"gamma", 0}}}});
        QVERIFY(result.value("isError").toBool());
        QCOMPARE(documents.activeDocument()->historyIndex(), valid);
        QVERIFY(host.call("set_layer", {{"layer_id", layer}, {"property", "opacity"}, {"value", 20}}).value("isError").toBool());
        host.call("set_layer", {{"layer_id", layer}, {"property", "locked"}, {"value", true}});
        QVERIFY(host.call("set_adjustment", {{"layer_id", layer}, {"parameters", QJsonObject{{"exposure", 1}}}})
                    .value("isError").toBool());
        host.setProperty("interactionBlocked", true);
        QVERIFY(host.call("add_adjustment", {{"type", "exposure"}}).value("isError").toBool());
        QVERIFY(!host.call("get_document", {}).value("isError").toBool());
    }

    void adjustmentCatalogHasUsableNativeDefaults()
    {
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        McpHost host(&documents, nullptr, false, testSocket());
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        const auto catalog = data(host.call("get_adjustments", {})).value("adjustments").toArray();
        QVERIFY(!catalog.isEmpty());
        for (const auto &entry : catalog) {
            const auto adjustment = entry.toObject();
            const auto type = adjustment.value("type").toString();
            QVERIFY2(!adjustment.value("name").toString().isEmpty(), qPrintable(type));
            const auto schema = adjustment.value("parameterSchema").toObject();
            const auto defaults = adjustment.value("defaults").toObject();
            QCOMPARE(defaults.keys(), schema.value("properties").toObject().keys());
            QString error;
            QVERIFY2(validate(defaults, schema, error), qPrintable(type + " " + error));
        }
    }

    void blackWhiteMixesColorRangesIndependently()
    {
        QTemporaryDir directory;
        const auto path = directory.filePath("colors.png");
        QImage colors(2, 1, QImage::Format_RGB32);
        colors.setPixel(0, 0, qRgb(255, 0, 0));
        colors.setPixel(1, 0, qRgb(0, 0, 255));
        QVERIFY(colors.save(path));
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        McpHost host(&documents, nullptr, false, testSocket());
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        auto *document = documents.activeDocument();
        QVERIFY(document->openFile(QUrl::fromLocalFile(path)));
        const auto added = data(host.call("add_adjustment", {{"type", "blackWhite"}}));
        const auto id = added.value("activeLayerId").toString();
        QVERIFY(!id.isEmpty());
        const auto gray = document->composite();
        QVERIFY(gray.allGray());
        const auto edit = [&](const QJsonObject &parameters) {
            return host.call("set_adjustment", {{"layer_id", id}, {"parameters", parameters}})
                .value("isError").toBool();
        };
        QVERIFY(!edit({{"reds", 65}}));
        const auto mixed = document->composite();
        QVERIFY(mixed.allGray());
        QVERIFY(qRed(mixed.pixel(0, 0)) > qRed(gray.pixel(0, 0)));
        QCOMPARE(mixed.pixel(1, 0), gray.pixel(1, 0));
        QVERIFY(edit({{"blues", 301}}));
        QVERIFY(edit({{"tintEnabled", true}, {"tintColor", "invalid"}}));
        QCOMPARE(document->composite(), mixed);
        QVERIFY(!edit({{"tintEnabled", true}, {"tintColor", "#d6aa78"}}));
        QVERIFY(!document->composite().allGray());
        host.call("history", {{"action", "undo"}});
        QCOMPARE(document->composite(), mixed);
    }

    void collapsedGroupsAreVisibleWithoutChangingTheUI()
    {
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        McpHost host(&documents, nullptr, false, testSocket());
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        QVERIFY(documents.newDocument(32, 24, true));
        auto *document = documents.activeDocument();
        document->addLayer();
        document->addLayer();
        document->selectLayer(1);
        document->selectLayer(2, true);
        document->groupSelectedLayers();
        int group = -1;
        for (const auto &item : document->layerDetails(true))
            if (item.toMap().value("kind").toString() == "group")
                group = item.toMap().value("layerIndex").toInt();
        QVERIFY(group >= 0);
        document->toggleGroupCollapsed(group);
        const auto ui = document->layers();
        QVERIFY(ui.size() < document->layerDetails(true).size());
        const auto result = host.call("get_document", {});
        QCOMPARE(data(result).value("layers").toArray().size(), document->layerDetails(true).size());
        QCOMPARE(document->layers(), ui);
    }

    void saveAndExportDoNotOverwriteImplicitly()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        McpHost host(&documents, nullptr, false, testSocket());
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        host.call("create_document", {{"width", 32}, {"height", 24}});
        const auto image = directory.filePath("image.png"), project = directory.filePath("image.pcr");
        QFile sentinel(image);
        QVERIFY(sentinel.open(QIODevice::WriteOnly));
        sentinel.write("preserve");
        sentinel.close();
        QVERIFY(host.call("export_image", {{"path", image}}).value("isError").toBool());
        QVERIFY(sentinel.open(QIODevice::ReadOnly));
        QCOMPARE(sentinel.readAll(), QByteArray("preserve"));
        sentinel.close();
        auto result = host.call("export_image", {{"path", image}, {"overwrite", true}});
        QVERIFY(!result.value("isError").toBool());
        QTRY_VERIFY(!documents.activeDocument()->operationBusy());
        QCOMPARE(QImage(image).size(), QSize(32, 24));
        result = host.call("save_project", {{"path", project}});
        QVERIFY(!result.value("isError").toBool());
        QTRY_VERIFY(!documents.activeDocument()->operationBusy());
        QVERIFY(QFileInfo(project).size() > 0);
        QVERIFY(host.call("save_project", {{"path", project}}).value("isError").toBool());
        QVERIFY(host.call("export_image", {{"path", directory.filePath("bad.exe")}}).value("isError").toBool());
    }

    void realStdioProcessTalksToRunningApplication()
    {
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        const auto socket = testSocket();
        McpHost host(&documents, nullptr, false, socket);
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        QVERIFY(documents.newDocument(48, 32, true));
        QProcess process;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("QT_QPA_PLATFORM", "nonexistent"); // The helper must never create a GUI.
        process.setProcessEnvironment(environment);
        process.start(QStringLiteral(PHOTOCRAP_MCP_HELPER), {"--socket", socket});
        QVERIFY(process.waitForStarted());
        const auto send = [&](const QJsonObject &message) {
            process.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
        };
        send(init());
        QTRY_VERIFY(process.canReadLine());
        auto response = QJsonDocument::fromJson(process.readLine()).object();
        QVERIFY(response.value("result").isObject());
        send({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
        send(request("tools/call", {{"name", "get_document"}}, 2));
        QTRY_VERIFY(process.canReadLine());
        response = QJsonDocument::fromJson(process.readLine()).object();
        QVERIFY(!response.value("result").toObject().value("isError").toBool());
        QCOMPARE(data(response.value("result").toObject()).value("width").toInt(), 48);
        host.setEnabled(false);
        send(request("tools/call", {{"name", "list_documents"}}, 3));
        QTRY_VERIFY(process.canReadLine());
        response = QJsonDocument::fromJson(process.readLine()).object();
        QVERIFY(response.value("result").toObject().value("isError").toBool());
        send(request("tools/list", {}, 4)); // Discovery remains usable while PhotoCrap is unavailable.
        QTRY_VERIFY(process.canReadLine());
        QVERIFY(QJsonDocument::fromJson(process.readLine()).object().value("result").isObject());
        process.closeWriteChannel();
        QTRY_COMPARE(process.state(), QProcess::NotRunning);
        QCOMPARE(process.exitCode(), 0);
        QVERIFY2(process.readAllStandardError().isEmpty(), "stdio diagnostics must stay separate from protocol output");
    }

    void failedAsynchronousOpenReportsItsError()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("invalid.png");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("not an image");
        file.close();
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        McpHost host(&documents, nullptr, false, testSocket());
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        const auto opened = host.call("open_document", {{"path", path}});
        const auto id = data(opened).value("documentId").toString();
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(!documents.document(id) || !documents.document(id)->operationBusy());
        QTest::qWait(20);
        const auto result = host.call("get_document", {{"document_id", id}});
        if (result.value("isError").toBool()) {
            const auto text = result.value("content").toArray().first().toObject().value("text").toString();
            QVERIFY(!text.isEmpty());
            QVERIFY(!text.startsWith("Document not found"));
        } else
            QVERIFY(!data(result).value("lastError").toString().isEmpty());
    }

    void officialSdkWhenRequested()
    {
        const auto python = qEnvironmentVariable("PHOTOCRAP_MCP_SDK_PYTHON");
        if (python.isEmpty())
            QSKIP("Set PHOTOCRAP_MCP_SDK_PYTHON to a Python with the official mcp v2 SDK installed.");
        AiSettings settings(nullptr, false);
        DocumentManager documents(&settings);
        const auto socket = testSocket();
        McpHost host(&documents, nullptr, false, socket);
        host.setEnabled(true);
        QVERIFY2(host.enabled(), qPrintable(host.errorString()));
        QVERIFY(documents.newDocument(48, 32, false));
        QProcess process;
        const auto helper = qEnvironmentVariable("PHOTOCRAP_MCP_SDK_HELPER", QStringLiteral(PHOTOCRAP_MCP_HELPER));
        process.start(python, {QStringLiteral(PHOTOCRAP_MCP_SDK_SCRIPT), helper, socket});
        QVERIFY(process.waitForStarted());
        QTRY_COMPARE_WITH_TIMEOUT(process.state(), QProcess::NotRunning, 25000);
        const auto output = process.readAllStandardOutput() + process.readAllStandardError();
        QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, output.constData());
        QVERIFY(output.contains("Official MCP SDK:"));
    }
};

QTEST_MAIN(McpTest)
#include "McpTest.moc"
