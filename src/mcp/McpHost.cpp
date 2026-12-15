#include "McpHost.h"
#include "McpProtocol.h"
#include "Document.h"
#include "DocumentManager.h"
#include <QBuffer>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QLockFile>
#include <QSettings>
#include <QTimer>

namespace
{
QString quoted(QString text)
{
#ifdef Q_OS_WIN
    return '\'' + text.replace("'", "''") + '\'';
#else
    return '\'' + text.replace("'", "'\\''") + '\'';
#endif
}
QJsonValue compactValue(const QJsonValue &value, int depth = 0)
{
    if (depth > 8 || (value.isString() && value.toString().size() > 4096) ||
        (value.isArray() && value.toArray().size() > 256))
        return QJsonObject{{"omitted", true}};
    if (value.isObject()) {
        QJsonObject result;
        const auto input = value.toObject();
        for (auto it = input.begin(); it != input.end(); ++it)
            if (!it.key().startsWith('_'))
                result.insert(it.key(), compactValue(it.value(), depth + 1));
        return result;
    }
    if (value.isArray()) {
        QJsonArray result;
        for (const auto &item : value.toArray())
            result.append(compactValue(item, depth + 1));
        return result;
    }
    return value;
}
bool busy(Document *document)
{
    return document->pixelEditBusy() || document->operationBusy() || document->rawLoading() ||
           document->denoiseRendering() || document->frequencyRetouchBusy() || document->selectionBusy();
}
}

McpHost::McpHost(DocumentManager *documents, QObject *parent, bool persist, const QString &socket)
    : QObject(parent), m_documents(documents),
      m_socket(socket.isEmpty() ? PhotoCrap::Mcp::socketName() : socket), m_persist(persist)
{
    track(documents->activeDocument());
    connect(documents, &DocumentManager::documentAdded, this, &McpHost::track);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    m_server.setMaxPendingConnections(8);
    connect(&m_server, &QLocalServer::newConnection, this, [this] {
        while (auto *client = m_server.nextPendingConnection()) {
            if (m_clients.size() >= 16) { client->deleteLater(); continue; }
            m_clients.insert(client);
            client->setReadBufferSize(PhotoCrap::Mcp::MaxRequestBytes + 1);
            connect(client, &QObject::destroyed, this, [this, client] { m_clients.remove(client); });
            connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
            QTimer::singleShot(15000, client, [client] { client->disconnectFromServer(); });
            connect(client, &QIODevice::readyRead, this, [this, client] {
                auto input = client->property("input").toByteArray() + client->readAll();
                if (client->property("answered").toBool())
                    return;
                const auto end = input.indexOf('\n');
                if (input.size() <= PhotoCrap::Mcp::MaxRequestBytes && end < 0) {
                    client->setProperty("input", input);
                    return;
                }
                client->setProperty("answered", true);
                QJsonObject result;
                if (input.size() > PhotoCrap::Mcp::MaxRequestBytes)
                    result = PhotoCrap::Mcp::failure("Request too large");
                else {
                    const auto request = QJsonDocument::fromJson(input.left(end));
                    const auto value = request.object();
                    if (!request.isObject() || !value.value("tool").isString() ||
                        !value.value("arguments").isObject())
                        result = PhotoCrap::Mcp::failure("Invalid command");
                    else
                        result = call(value.value("tool").toString(), value.value("arguments").toObject());
                }
                auto output = QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n';
                if (output.size() > PhotoCrap::Mcp::MaxResponseBytes)
                    output = QJsonDocument(PhotoCrap::Mcp::failure("Response too large"))
                                 .toJson(QJsonDocument::Compact) + '\n';
                client->write(output);
                client->disconnectFromServer();
            });
        }
    });
    if (m_persist && QSettings().value("mcp/enabled", false).toBool())
        setEnabled(true);
}

McpHost::~McpHost() { stop(); }
void McpHost::stop()
{
    m_server.close();
    const auto clients = m_clients;
    for (auto *client : clients)
        delete client;
    m_lock.reset();
    m_enabled = false;
}
void McpHost::setEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    m_error.clear();
    if (enabled) {
        const auto lockPath = QDir::temp().filePath(m_socket + ".lock");
        m_lock = std::make_unique<QLockFile>(lockPath);
        m_lock->setStaleLockTime(0);
        if (!m_lock->tryLock()) {
            if (m_lock->error() == QLockFile::LockFailedError)
                m_error = tr("Une autre instance de PhotoCrap utilise déjà le serveur MCP.");
            else
                m_error = tr("Impossible de créer le verrou MCP « %1 » (erreur %2).")
                              .arg(lockPath).arg(int(m_lock->error()));
        } else {
            QLocalServer::removeServer(m_socket);
            if (!m_server.listen(m_socket))
                m_error = tr("Impossible d’ouvrir le socket MCP « %1 » (%2).")
                              .arg(m_socket, m_server.errorString());
        }
        if (!m_error.isEmpty()) {
            m_lock.reset();
            emit changed();
            return;
        }
        m_enabled = true;
    } else
        stop();
    if (m_persist)
        QSettings().setValue("mcp/enabled", m_enabled);
    emit changed();
}

void McpHost::track(Document *document)
{
    const auto id = document->documentId();
    connect(document, &Document::errorOccurred, this, [this, id](const QString &message) {
        m_errorOrder.removeAll(id);
        m_errorOrder.append(id);
        m_errors[id] = message.left(4096);
        while (m_errorOrder.size() > 32)
            m_errors.remove(m_errorOrder.takeFirst());
    });
}

QString McpHost::helperPath() const
{
#ifdef Q_OS_LINUX
    const auto appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty() && QFileInfo(appImage).isAbsolute() && QFileInfo(appImage).isFile())
        return appImage;
#endif
#ifdef Q_OS_WIN
    return QDir(QCoreApplication::applicationDirPath()).filePath("photocrap-mcp.exe");
#else
    return QDir(QCoreApplication::applicationDirPath()).filePath("photocrap-mcp");
#endif
}
QStringList McpHost::helperArguments() const
{
#ifdef Q_OS_LINUX
    if (helperPath() == qEnvironmentVariable("APPIMAGE"))
        return {QStringLiteral("--mcp")};
#endif
    return {};
}
QString McpHost::claudeConfiguration() const
{
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"mcpServers", QJsonObject{{"photocrap",
        QJsonObject{{"command", helperPath()}, {"args", QJsonArray::fromStringList(helperArguments())}}}}}}).toJson(QJsonDocument::Indented));
}
QString McpHost::codexCommand() const
{
    QString command = "codex mcp add photocrap -- " + quoted(helperPath());
    for (const auto &argument : helperArguments())
        command += ' ' + quoted(argument);
    return command;
}
void McpHost::copyConfiguration(const QString &client)
{
    QGuiApplication::clipboard()->setText(client == "codex" ? codexCommand() : claudeConfiguration());
}

QJsonObject McpHost::state(Document *document) const
{
    QJsonArray layers;
    for (const auto &item : document->layerDetails(true)) {
        auto layer = QJsonObject::fromVariantMap(item.toMap());
        layer.remove("lightToCanvas");
        layer["parameters"] = compactValue(layer.value("parameters"));
        layers.append(layer);
    }
    return {{"documentId", document->documentId()}, {"name", document->name()},
            {"projectPath", document->projectUrl().toLocalFile()},
            {"width", document->width()}, {"height", document->height()},
            {"selection", QJsonObject{{"active", document->hasSelection()},
                {"x", document->selection().x()}, {"y", document->selection().y()},
                {"width", document->selection().width()}, {"height", document->selection().height()}}},
            {"channelBits", document->channelBits()}, {"modified", document->modified()},
            {"activeLayerId", document->layerIdentity(document->activeLayer())},
            {"layers", layers}, {"canUndo", document->canUndo()}, {"canRedo", document->canRedo()},
            {"busy", busy(document)}, {"operation", document->operationLabel()},
            {"progress", document->operationProgress()}, {"lastError", m_errors.value(document->documentId())}};
}

QJsonObject McpHost::call(const QString &tool, const QJsonObject &arguments)
{
    using namespace PhotoCrap::Mcp;
    QString why;
    if (!m_enabled)
        return failure("Local MCP is disabled in PhotoCrap");
    if (!validateTool(tool, arguments, why))
        return failure(why);
    m_lastTool = tool;
    emit changed();
    if (tool == "list_documents") {
        QJsonArray documents;
        for (const auto &item : m_documents->documents()) {
            auto info = item.toMap();
            info.remove("document");
            documents.append(QJsonObject::fromVariantMap(info));
        }
        return success({{"documents", documents}, {"activeDocumentId", m_documents->activeId()}});
    }
    if (tool == "get_adjustments") {
        QJsonArray definitions;
        const auto schemas = adjustmentSchemas();
        const auto requested = arguments.value("type").toString();
        const auto *document = m_documents->activeDocument();
        for (auto it = schemas.begin(); it != schemas.end(); ++it) {
            if (!requested.isEmpty() && requested != it.key())
                continue;
            const auto native = document->adjustmentDefaults(it.key());
            QJsonObject defaults;
            for (const auto &key : it.value().toObject().value("properties").toObject().keys())
                defaults.insert(key, QJsonValue::fromVariant(native.value(key)));
            definitions.append(QJsonObject{{"type", it.key()}, {"name", document->adjustmentName(it.key())},
                                           {"parameterSchema", it.value()}, {"defaults", defaults}});
        }
        return success({{"adjustments", definitions}});
    }
    const bool readOnly = tool == "get_document" || tool == "get_preview";
    if (!readOnly && (m_interactionBlocked || m_documents->property("activationBlocked").toBool()))
        return failure("PhotoCrap has an open dialog or an active editing gesture. Close it before editing via MCP.");
    Document *document = arguments.contains("document_id")
        ? m_documents->document(arguments.value("document_id").toString()) : m_documents->activeDocument();
    if (!document) {
        const auto error = m_errors.value(arguments.value("document_id").toString());
        return failure(error.isEmpty() ? "Document not found. Refresh list_documents." : error);
    }
    if (tool == "create_document" || tool == "open_document") {
        if (busy(m_documents->activeDocument()))
            return failure("The active document is busy; wait before opening another document.");
        bool ok = false;
        if (tool == "create_document")
            ok = m_documents->newDocument(arguments.value("width").toInt(), arguments.value("height").toInt(),
                                           arguments.value("transparent").toBool(true), arguments.value("bits").toInt(8));
        else {
            const auto path = arguments.value("path").toString();
            if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isFile())
                return failure("path must identify an existing absolute local image/project path");
            ok = m_documents->openFile(QUrl::fromLocalFile(path), arguments.value("denoise_raw").toBool(false));
        }
        if (!ok)
            return failure("PhotoCrap could not create or open the document");
        return success(state(m_documents->activeDocument()));
    }
    if (tool == "get_document")
        return success(state(document));
    if (tool == "activate_document") {
        if (busy(m_documents->activeDocument()) || !m_documents->activate(document->documentId()))
            return failure("PhotoCrap cannot activate this document while another operation is running");
        return success(state(document));
    }
    if (document->width() <= 0 || busy(document))
        return failure("The document is empty or busy. Poll get_document before retrying.");
    if (tool == "get_preview") {
        const int edge = arguments.value("max_size").toInt(1024);
        const auto image = document->composite().scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                               .convertToFormat(QImage::Format_ARGB32);
        if (image.isNull())
            return failure("No preview is available");
        QByteArray png;
        QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
            return failure("Cannot encode the preview");
        auto result = success({{"documentId", document->documentId()}, {"width", image.width()},
                                {"height", image.height()}});
        auto content = result.value("content").toArray();
        content.append(QJsonObject{{"type", "image"}, {"mimeType", "image/png"},
                                    {"data", QString::fromLatin1(png.toBase64())}});
        result["content"] = content;
        return result;
    }
    if (!m_documents->activate(document->documentId()))
        return failure("Cannot activate the target document");
    m_errors.remove(document->documentId());
    m_errorOrder.removeAll(document->documentId());
    if (tool == "add_adjustment") {
        const int count = document->layerDetails(true).size();
        document->addAdjustmentLayer(arguments.value("type").toString());
        if (document->layerDetails(true).size() != count + 1)
            return failure("PhotoCrap could not add this adjustment layer");
    } else if (tool == "set_layer" || tool == "set_adjustment") {
        const auto id = arguments.value("layer_id").toString();
        QVariantMap info;
        for (const auto &item : document->layerDetails(true))
            if (item.toMap().value("layerId").toString() == id) { info = item.toMap(); break; }
        if (info.isEmpty())
            return failure("Layer not found. Refresh get_document and use its stable layerId.");
        const auto property = arguments.value("property").toString();
        if (info.value("locked").toBool() && !(tool == "set_layer" && property == "locked"))
            return failure("This layer is locked");
        const int index = info.value("layerIndex").toInt();
        if (tool == "set_layer") {
            const auto value = arguments.value("value");
            if ((property == "visible" || property == "locked") && !value.isBool())
                return failure("visible and locked require a boolean");
            if (property == "opacity" && (!value.isDouble() || value.toDouble() < 0 || value.toDouble() > 1))
                return failure("opacity must be between 0 and 1");
            if (property == "name" && (!value.isString() || value.toString().trimmed().isEmpty() || value.toString().size() > 160))
                return failure("name must contain 1 to 160 characters");
            if (property == "visible") document->setLayerVisible(index, value.toBool());
            if (property == "locked") document->setLayerLocked(index, value.toBool());
            if (property == "opacity") document->setLayerOpacity(index, value.toDouble());
            if (property == "name") document->renameLayer(index, value.toString());
        } else {
            const auto type = info.value("adjustmentType").toString();
            const auto schemas = adjustmentSchemas();
            const auto parameters = arguments.value("parameters").toObject();
            if (info.value("kind").toString() != "adjustment" || !schemas.contains(type))
                return failure("This adjustment is not editable through MCP. Read get_adjustments.");
            if (parameters.isEmpty() || !validate(parameters, schemas.value(type).toObject(), why, "parameters"))
                return failure(parameters.isEmpty() ? "Provide at least one parameter" : why);
            auto merged = QJsonObject::fromVariantMap(info.value("parameters").toMap());
            for (auto it = parameters.begin(); it != parameters.end(); ++it) merged[it.key()] = it.value();
            if (type == "levels" && merged.value("inputBlack").toDouble() >= merged.value("inputWhite").toDouble())
                return failure("inputBlack must be lower than inputWhite");
            if (type == "curves" && parameters.contains("points")) {
                double previous = -1;
                for (const auto &point : parameters.value("points").toArray()) {
                    const double x = point.toObject().value("x").toDouble();
                    if (x <= previous) return failure("Curve point x coordinates must increase strictly");
                    previous = x;
                }
            }
            document->setActiveLayer(index);
            document->beginLayerPreview();
            if (type == "photoFilter" && parameters.contains("color"))
                document->previewLayerParameter("useCustomColor", true);
            for (auto it = parameters.begin(); it != parameters.end(); ++it)
                document->previewLayerParameter(it.key(), it.value().toVariant());
            document->finishLayerPreview(tr("Réglage par l’assistant"));
        }
    } else if (tool == "history") {
        const bool undo = arguments.value("action").toString() == "undo";
        if (undo ? !document->canUndo() : !document->canRedo())
            return failure(undo ? "Nothing to undo" : "Nothing to redo");
        if (undo) document->undo(); else document->redo();
    } else if (tool == "retouch_portrait")
        document->retouchPortrait();
    else if (tool == "save_project" || tool == "export_image") {
        const QString path = arguments.value("path").toString();
        const QFileInfo target(path);
        const auto suffix = target.suffix().toLower();
        if (!QDir::isAbsolutePath(path) || !target.dir().exists() || target.isDir())
            return failure("Use an absolute output file path in an existing directory");
        if (target.exists() && !arguments.value("overwrite").toBool(false))
            return failure("The output file exists. Choose a new path or explicitly set overwrite=true.");
        if (tool == "save_project") {
            if (suffix != "pcr") return failure("Editable projects must use the .pcr extension");
            document->requestSaveProject(QUrl::fromLocalFile(path));
        } else {
            if (!QStringList{"png", "jpg", "jpeg", "tif", "tiff", "webp"}.contains(suffix))
                return failure("Export supports PNG, JPEG, TIFF and WebP");
            document->requestExportImage(QUrl::fromLocalFile(path));
        }
    }
    if (!m_errors.value(document->documentId()).isEmpty())
        return failure(m_errors.value(document->documentId()));
    return success(state(document));
}
