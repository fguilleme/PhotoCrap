#include "McpProtocol.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QRegularExpression>
#include <cmath>

namespace PhotoCrap::Mcp
{
namespace
{
QJsonObject string(const QString &description, int maximum = 4096)
{
    return {{"type", "string"}, {"description", description}, {"minLength", 1}, {"maxLength", maximum}};
}
QJsonObject number(double minimum, double maximum, bool integer = false)
{
    return {{"type", integer ? "integer" : "number"}, {"minimum", minimum}, {"maximum", maximum}};
}
QJsonObject object(const QJsonObject &properties, const QJsonArray &required = {})
{
    return {{"type", "object"}, {"properties", properties}, {"required", required},
            {"additionalProperties", false}};
}
QJsonObject enumeration(const QStringList &values)
{
    return {{"type", "string"}, {"enum", QJsonArray::fromStringList(values)}};
}
}

QString socketName()
{
    return QStringLiteral("photocrap-mcp-") + QString::fromLatin1(
        QCryptographicHash::hash(QDir::homePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
}

static QJsonObject buildAdjustmentSchemas()
{
    const auto tone = number(-100, 100), percent = number(0, 100);
    const auto point = object({{"x", number(0, 255)}, {"y", number(0, 255)}}, {"x", "y"});
    const QJsonObject boolean{{"type", "boolean"}};
    const QJsonObject rgb{{"type", "string"}, {"description", "RGB color in #RRGGBB format"},
                          {"minLength", 7}, {"maxLength", 7}, {"pattern", "^#[0-9a-fA-F]{6}$"}};
    QJsonObject blackWhite{{"tintEnabled", boolean}, {"tintColor", rgb}};
    for (const auto *key : {"reds", "yellows", "greens", "cyans", "blues", "magentas"})
        blackWhite.insert(key, number(-200, 300, true));

    QJsonObject mixer{{"monochrome", boolean}};
    for (const auto *output : {"red", "green", "blue", "mono"})
        for (const auto *input : {"Red", "Green", "Blue", "Constant"})
            mixer.insert(QLatin1String(output) + QLatin1String(input), number(-200, 200, true));
    QJsonObject selective{{"relative", boolean}};
    for (const auto *range : {"reds", "yellows", "greens", "cyans", "blues", "magentas",
                              "whites", "neutrals", "blacks"})
        for (const auto *component : {"CyanRed", "MagentaGreen", "YellowBlue", "Black"})
            selective.insert(QLatin1String(range) + QLatin1String(component), tone);
    return {
        {"blackWhite", object(blackWhite)},
        {"channelMixer", object(mixer)},
        {"selectiveColor", object(selective)},
        {"solidColor", object({{"color", rgb}})},
        {"photoFilter", object({{"color", rgb}, {"density", percent}, {"preserveLuminosity", boolean}})},
        {"colorLookup", object({{"preset", number(0, 5, true)}, {"strength", percent},
                                {"preserveLuminosity", boolean}})},
        {"invert", object({})},
        {"posterize", object({{"levels", number(2, 255, true)}})},
        {"threshold", object({{"level", number(0, 255, true)}})},
        {"gradientMap", object({{"shadowColor", rgb}, {"highlightColor", rgb}})},
        {"gaussianBlur", object({{"radius", number(0.1, 100)}})},
        {"boxBlur", object({{"radius", number(1, 100, true)}})},
        {"motionBlur", object({{"distance", number(1, 200)}, {"angle", number(-180, 180)}})},
        {"unsharpMask", object({{"amount", number(0, 300)}, {"radius", number(0.5, 20)},
                                {"threshold", number(0, 255, true)}})},
        {"highPass", object({{"radius", number(0.5, 100)}})},
        {"mosaic", object({{"cellSize", number(2, 200, true)}})},
        {"noise", object({{"amount", percent}})},
        {"light", object({{"exposure", number(-10, 10)}, {"contrast", tone}, {"highlights", tone},
                          {"shadows", tone}, {"whites", tone}, {"blacks", tone}})},
        {"exposure", object({{"exposure", number(-20, 20)}, {"offset", number(-0.5, 0.5)},
                             {"gamma", number(0.01, 10)}})},
        {"levels", object({{"inputBlack", number(0, 255)}, {"inputWhite", number(0, 255)},
                           {"outputBlack", number(0, 255)}, {"outputWhite", number(0, 255)},
                           {"gamma", number(0.01, 10)}})},
        {"curves", object({{"points", QJsonObject{{"type", "array"}, {"items", point},
                                                    {"minItems", 2}, {"maxItems", 32}}}})},
        {"color", object({{"temperature", tone}, {"tint", tone}, {"vibrance", tone},
                          {"saturation", tone}})},
        {"hueSaturation", object({{"hue", number(-180, 180)}, {"saturation", tone}, {"lightness", tone}})},
        {"colorBalance", object({{"cyanRed", tone}, {"magentaGreen", tone}, {"yellowBlue", tone},
                                 {"black", tone}})},
        {"clarityDehaze", object({{"clarity", tone}, {"dehaze", tone}, {"radius", number(1, 200)}})},
        {"grain", object({{"amount", percent}, {"size", number(0.1, 10)}, {"roughness", percent}})},
        {"texture", object({{"amount", tone}, {"radius", number(0.1, 200)}})},
        {"brightnessContrast", object({{"brightness", number(-150, 150)}, {"contrast", tone}})},
        {"vibrance", object({{"vibrance", tone}, {"saturation", tone}})},
        {"splitToning", object({{"shadowHue", number(0, 360)}, {"shadowSaturation", percent},
                                {"highlightHue", number(0, 360)}, {"highlightSaturation", percent},
                                {"balance", tone}})}
    };
}

QJsonObject adjustmentSchemas()
{
    static const auto schemas = buildAdjustmentSchemas();
    return schemas;
}

QJsonArray tools()
{
    const auto doc = string("Stable document id from list_documents; omit for the active document.", 128);
    const auto layer = string("Stable layerId from get_document, including layers inside collapsed groups.", 128);
    const auto path = string("Absolute local file path.");
    QJsonArray result;
    const auto add = [&](const char *name, const char *description, QJsonObject properties,
                         QJsonArray required = {}, bool readOnly = false, bool writesFile = false) {
        result.append(QJsonObject{{"name", name}, {"description", description},
                                   {"inputSchema", object(properties, required)},
                                   {"annotations", QJsonObject{{"readOnlyHint", readOnly},
                                                                {"destructiveHint", writesFile},
                                                                {"openWorldHint", false}}}});
    };
    add("list_documents", "List open PhotoCrap documents and their stable ids.", {}, {}, true);
    add("get_document", "Inspect dimensions, every layer, editable parameters, history and busy/error state. "
        "Poll until busy is false after asynchronous operations. Layer ids survive reordering.",
        {{"document_id", doc}}, {}, true);
    add("get_preview", "Return a PNG composite preview. Wait for busy=false before judging a render.",
        {{"document_id", doc}, {"max_size", number(64, 1024, true)}}, {}, true);
    const auto adjustmentType = enumeration(adjustmentSchemas().keys());
    add("get_adjustments", "Get defaults and parameter schemas for one adjustment or all supported types.",
        {{"type", adjustmentType}}, {}, true);
    add("create_document", "Create and activate a document. Existing documents remain open.",
        {{"width", number(1, 16384, true)}, {"height", number(1, 16384, true)},
         {"transparent", QJsonObject{{"type", "boolean"}}},
         {"bits", QJsonObject{{"type", "integer"}, {"enum", QJsonArray{8, 16}}}}}, {"width", "height"});
    add("open_document", "Open and activate an image, RAW, PSD or PCR. Loading can be asynchronous; "
        "poll get_document. Existing open files are activated instead of duplicated.",
        {{"path", path}, {"denoise_raw", QJsonObject{{"type", "boolean"}}}}, {"path"});
    add("activate_document", "Activate an open document without closing other tabs.",
        {{"document_id", doc}}, {"document_id"});
    add("add_adjustment", "Add an editable adjustment layer using native defaults and the current selection. "
        "For black and white, grayscale or monochrome conversion, use blackWhite for six independent color ranges. "
        "Pass the returned activeLayerId to set_adjustment to tune the result.",
        {{"document_id", doc}, {"type", adjustmentType}}, {"type"});
    add("set_adjustment", "Change parameters of a supported existing adjustment layer in one undo step. "
        "Read get_adjustments for valid keys/ranges. Omitted parameters stay unchanged.",
        {{"document_id", doc}, {"layer_id", layer}, {"parameters", QJsonObject{{"type", "object"}}}},
        {"layer_id", "parameters"});
    add("set_layer", "Change one layer property. opacity uses 0..1. Names must be nonempty. "
        "Use a boolean for visible/locked and a number for opacity.",
        {{"document_id", doc}, {"layer_id", layer},
         {"property", enumeration({"visible", "opacity", "name", "locked"})},
         {"value", QJsonObject{}}}, {"layer_id", "property", "value"});
    add("history", "Undo or redo one edit in the target document.",
        {{"document_id", doc}, {"action", enumeration({"undo", "redo"})}}, {"action"});
    add("retouch_portrait", "Create the application's automatic portrait retouch layers and masks. "
        "Work can be asynchronous. Poll get_document and inspect get_preview before further edits.",
        {{"document_id", doc}});
    for (bool project : {true, false})
        add(project ? "save_project" : "export_image",
            project ? "Save an editable .pcr project asynchronously. Poll get_document for completion/errors. "
                      "An existing file requires overwrite=true."
                    : "Export a composite PNG, JPEG, TIFF or WebP asynchronously. Poll get_document. "
                      "An existing file requires overwrite=true.",
            {{"document_id", doc}, {"path", path}, {"overwrite", QJsonObject{{"type", "boolean"}}}},
            {"path"}, false, true);
    return result;
}

bool validate(const QJsonValue &value, const QJsonObject &schema, QString &error, const QString &path)
{
    const QString type = schema.value("type").toString();
    const auto reject = [&](const QString &why) { error = path + ": " + why; return false; };
    if ((!type.isEmpty()) && !(
            (type == "object" && value.isObject()) || (type == "array" && value.isArray()) ||
            (type == "string" && value.isString()) || (type == "boolean" && value.isBool()) ||
            ((type == "number" || type == "integer") && value.isDouble() && std::isfinite(value.toDouble()))))
        return reject("expected " + type);
    if (schema.contains("enum") && !schema.value("enum").toArray().contains(value))
        return reject("unsupported value");
    if (value.isDouble()) {
        const auto n = value.toDouble();
        if ((type == "integer" && std::floor(n) != n) ||
            (schema.contains("minimum") && n < schema.value("minimum").toDouble()) ||
            (schema.contains("maximum") && n > schema.value("maximum").toDouble()))
            return reject("number outside the allowed range");
    }
    if (value.isString()) {
        const auto length = value.toString().size();
        if ((schema.contains("minLength") && length < schema.value("minLength").toInt()) ||
            (schema.contains("maxLength") && length > schema.value("maxLength").toInt()))
            return reject("invalid string length");
        if (schema.contains("pattern") &&
            !QRegularExpression(schema.value("pattern").toString()).match(value.toString()).hasMatch())
            return reject("expected a #RRGGBB color");
    }
    if (type == "object") {
        const auto input = value.toObject(), properties = schema.value("properties").toObject();
        for (const auto &key : schema.value("required").toArray())
            if (!input.contains(key.toString()))
                return reject("missing " + key.toString());
        for (auto it = input.begin(); it != input.end(); ++it) {
            if (!properties.contains(it.key())) {
                if (schema.contains("additionalProperties") && !schema.value("additionalProperties").toBool())
                    return reject("unknown parameter " + it.key());
            } else if (!validate(it.value(), properties.value(it.key()).toObject(), error, path + '.' + it.key()))
                return false;
        }
    }
    if (type == "array") {
        const auto array = value.toArray();
        if ((schema.contains("minItems") && array.size() < schema.value("minItems").toInt()) ||
            (schema.contains("maxItems") && array.size() > schema.value("maxItems").toInt()))
            return reject("invalid array size");
        for (int i = 0; i < array.size(); ++i)
            if (!validate(array[i], schema.value("items").toObject(), error, path + '[' + QString::number(i) + ']'))
                return false;
    }
    return true;
}

bool validateTool(const QString &name, const QJsonObject &arguments, QString &error)
{
    for (const auto &value : tools()) {
        const auto tool = value.toObject();
        if (tool.value("name").toString() == name)
            return validate(arguments, tool.value("inputSchema").toObject(), error);
    }
    error = "Unknown tool: " + name;
    return false;
}

QJsonObject success(const QJsonObject &data)
{
    return {{"content", QJsonArray{QJsonObject{{"type", "text"},
              {"text", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))}}}},
            {"structuredContent", data}, {"isError", false}};
}
QJsonObject failure(const QString &message)
{
    return {{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", message}}}}, {"isError", true}};
}

QJsonObject Session::error(const QJsonValue &id, int code, const QString &message)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

std::optional<QJsonObject> Session::handle(const QJsonObject &request, const Handler &handler)
{
    const auto id = request.value("id");
    const auto method = request.value("method").toString();
    if (request.value("jsonrpc").toString() != "2.0" || method.isEmpty() ||
        (request.contains("id") && !id.isString() && !id.isDouble()))
        return error(QJsonValue::Null, -32600, "Invalid JSON-RPC request");
    if (!request.contains("id")) {
        if (method == "notifications/initialized" && m_initialized)
            m_ready = true;
        return std::nullopt;
    }
    if (request.contains("params") && !request.value("params").isObject())
        return error(id, -32602, "params must be an object");
    const auto params = request.value("params").toObject();
    const auto reply = [&](const QJsonObject &result) -> std::optional<QJsonObject> {
        return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
    };
    if (method == "initialize") {
        if (m_initialized || !params.value("protocolVersion").isString() ||
            !params.value("capabilities").isObject() || !params.value("clientInfo").isObject())
            return error(id, -32602, "Invalid or repeated initialization");
        const auto requested = params.value("protocolVersion").toString();
        const QStringList supported{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
        m_initialized = true;
        return reply({{"protocolVersion", supported.contains(requested) ? requested : supported.first()},
                      {"capabilities", QJsonObject{{"tools", QJsonObject{{"listChanged", false}}}}},
                      {"serverInfo", QJsonObject{{"name", "photocrap"}, {"version", m_version}}},
                      {"instructions", "PhotoCrap must be running with local MCP enabled in Settings > Assistants (MCP). "
                       "Inspect documents/layers and preview before editing. Use stable ids. "
                       "Prefer dedicated adjustment layers. For black and white use add_adjustment with "
                       "type blackWhite and tune its color ranges instead of desaturating a color layer. Close modal "
                       "dialogs before edits. Poll get_document until busy=false after opening, retouching "
                       "or saving, and check lastError. Only save/export when the user requests it."}});
    }
    if (method == "ping")
        return reply({});
    if (method != "tools/list" && method != "tools/call")
        return error(id, -32601, "Method not found");
    if (!m_ready)
        return error(id, -32000, "Initialize the MCP session first");
    if (method == "tools/list") {
        if (params.contains("cursor"))
            return error(id, -32602, "This server does not paginate tools");
        return reply({{"tools", tools()}});
    }
    if (method == "tools/call") {
        if (!params.value("name").isString() ||
            (params.contains("arguments") && !params.value("arguments").isObject()))
            return error(id, -32602, "Invalid tool call");
        QString why;
        const auto name = params.value("name").toString();
        const auto arguments = params.value("arguments").toObject();
        if (!validateTool(name, arguments, why))
            return error(id, -32602, why);
        return reply(handler(name, arguments));
    }
    return error(id, -32601, "Method not found");
}

QJsonObject callApplication(const QString &name, const QString &tool, const QJsonObject &arguments)
{
    QLocalSocket socket;
    socket.connectToServer(name);
    if (!socket.waitForConnected(1500))
        return failure("Open PhotoCrap and enable local MCP in Settings > Assistants (MCP), then close any modal dialogs.");
    const auto request = QJsonDocument(QJsonObject{{"tool", tool}, {"arguments", arguments}})
                             .toJson(QJsonDocument::Compact) + '\n';
    if (request.size() > MaxRequestBytes)
        return failure("Tool request too large");
    socket.write(request);
    if (!socket.waitForBytesWritten(1500) && socket.bytesToWrite() > 0)
        return failure("Cannot send the command to PhotoCrap");
    QElapsedTimer timer;
    timer.start();
    QByteArray response;
    while (timer.elapsed() < 30000) {
        response += socket.readAll();
        if (response.size() > MaxResponseBytes)
            return failure("PhotoCrap response too large");
        const auto end = response.indexOf('\n');
        if (end >= 0) {
            const auto value = QJsonDocument::fromJson(response.left(end));
            if (!value.isObject() || !value.object().value("content").isArray())
                return failure("Invalid response from PhotoCrap");
            return value.object();
        }
        if (socket.state() == QLocalSocket::UnconnectedState)
            break;
        socket.waitForReadyRead(qMax(1, 30000 - int(timer.elapsed())));
    }
    return failure("PhotoCrap did not finish responding. Inspect its state before retrying an edit.");
}
} // namespace PhotoCrap::Mcp
