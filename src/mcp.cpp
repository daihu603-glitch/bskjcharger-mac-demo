#include "runtime_log.h"
#include "transport.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>

namespace {

const QString Modern = QStringLiteral("2026-07-28");
const QString Legacy = QStringLiteral("2025-11-25");
const QJsonArray Versions{Modern, Legacy, QStringLiteral("2025-06-18"), QStringLiteral("2025-03-26")};
const QJsonObject Server{{"name", "chargestudio"}, {"version", "0.1.0"}};
const QJsonObject Capabilities{{"tools", QJsonObject()}};

QJsonObject error(QJsonValue id, int code, const QString &message, QJsonObject data = {})
{
    QJsonObject body{{"code", code}, {"message", message}};
    if (!data.isEmpty())
        body.insert("data", data);
    return {{"jsonrpc", "2.0"}, {"id", id.isUndefined() ? QJsonValue(QJsonValue::Null) : id}, {"error", body}};
}

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties = {})
{
    const QJsonObject schema{{"type", "object"}, {"properties", properties},
                             {"additionalProperties", false}};
    return {{"name", name}, {"description", description}, {"inputSchema", schema},
            {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", false}}}};
}

QJsonObject toolResult(const QJsonObject &data, bool modern, bool failed = false)
{
    const QJsonObject text{{"type", "text"},
        {"text", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact))}};
    QJsonObject result{{"content", QJsonArray{text}}, {"isError", failed}};
    if (modern)
        result.insert("resultType", "complete");
    if (!failed)
        result.insert("structuredContent", data);
    return result;
}

QJsonObject reply(const QJsonObject &request, bool &initialized)
{
    const auto id = request.value("id");
    const auto method = request.value("method").toString();
    if (request.value("jsonrpc").toString() != QStringLiteral("2.0") || method.isEmpty() ||
        (!id.isUndefined() && !id.isString() && !id.isDouble()))
        return error(QJsonValue(QJsonValue::Null), -32600, QStringLiteral("Invalid request"));
    if (id.isUndefined())
        return {};

    const auto params = request.value("params").toObject();
    const auto meta = params.value("_meta").toObject();
    const auto protocol = meta.value("io.modelcontextprotocol/protocolVersion").toString();
    const bool modern = !protocol.isEmpty() || method == QStringLiteral("server/discover");
    if (modern && protocol != Modern) {
        if (protocol.isEmpty())
            return error(id, -32602, QStringLiteral("Missing per-request protocolVersion"));
        return error(id, -32022, QStringLiteral("Unsupported protocol version"),
                     {{"supported", Versions}, {"requested", protocol}});
    }
    if (modern && !meta.value("io.modelcontextprotocol/clientCapabilities").isObject())
        return error(id, -32602, QStringLiteral("Missing per-request clientCapabilities"));

    QJsonObject result;
    if (method == "initialize" && !modern) {
        auto requested = params.value("protocolVersion");
        if (!requested.isString())
            return error(id, -32602, QStringLiteral("Missing protocolVersion"));
        if (requested == QJsonValue(Modern) || !Versions.contains(requested))
            requested = Legacy;
        initialized = true;
        result = {{"protocolVersion", requested}, {"capabilities", Capabilities}, {"serverInfo", Server}};
    } else if (method == "server/discover") {
        result = {{"resultType", "complete"}, {"supportedVersions", Versions}, {"capabilities", Capabilities}};
    } else if (method == "ping") {
        result = QJsonObject();
    } else if (!modern && !initialized) {
        return error(id, -32002, QStringLiteral("Server is not initialized"));
    } else if (method == "tools/list") {
        result = {{"tools", QJsonArray{
            tool(QStringLiteral("device_status"), QStringLiteral("List detected ChargeStudio APP/Boot USB devices. Only enumerates USB IDs.")),
            tool(QStringLiteral("read_runtime_log"), QStringLiteral("Read recent local ChargeStudio runtime events."),
                 {{"lines", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}, {"default", 25}}}})
        }}};
    } else if (method == "tools/call") {
        const auto name = params.value("name").toString();
        if (params.contains("arguments") && !params.value("arguments").isObject())
            return error(id, -32602, QStringLiteral("Tool arguments must be an object"));
        const auto args = params.value("arguments").toObject();
        if (name == "device_status" && args.isEmpty()) {
            try {
                const auto transport = ota::usbTransport();
                QJsonArray devices;
                for (const auto &device : transport->devices()) {
                    const bool app = device.mode == ota::Mode::App;
                    devices.append(QJsonObject{{"mode", app ? "app" : "boot"},
                                               {"vid", "FFFF"}, {"pid", app ? "0449" : "0448"}});
                }
                result = toolResult({{"devices", devices}}, modern);
            } catch (const std::exception &) {
                result = toolResult({{"error", "USB enumeration unavailable"}}, modern, true);
            }
        } else if (name == "read_runtime_log") {
            const auto lines = args.value("lines");
            const int count = lines.isUndefined() ? 25 : lines.toInt(-1);
            if (count < 1 || count > 100 || args.size() > int(args.contains("lines")))
                return error(id, -32602, QStringLiteral("Expected a line count from 1 to 100"));
            result = toolResult({{"lines", QJsonArray::fromStringList(studio::recentLog(count))}}, modern);
        } else {
            return error(id, -32602, QStringLiteral("Unknown tool or invalid arguments"));
        }
    } else {
        return error(id, -32601, QStringLiteral("Unknown method"));
    }

    if (modern)
        result.insert("_meta", QJsonObject{{"io.modelcontextprotocol/serverInfo", Server}});
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QFile input, output;
    if (!input.open(stdin, QIODevice::ReadOnly) || !output.open(stdout, QIODevice::WriteOnly))
        return 1;
    bool initialized = false;
    constexpr qint64 limit = 64 * 1024;
    while (true) {
        const auto line = input.readLine(limit + 1);
        if (line.isEmpty())
            break;
        QJsonObject response;
        if (line.size() >= limit && !line.endsWith('\n')) {
            QByteArray remainder;
            do { remainder = input.readLine(limit + 1); } while (!remainder.isEmpty() && !remainder.endsWith('\n'));
            response = error(QJsonValue(QJsonValue::Null), -32700, QStringLiteral("Message too large"));
        } else {
            QJsonParseError parse;
            const auto message = QJsonDocument::fromJson(line, &parse);
            if (parse.error != QJsonParseError::NoError)
                response = error(QJsonValue(QJsonValue::Null), -32700, QStringLiteral("Invalid JSON"));
            else
                response = reply(message.object(), initialized);
        }
        if (!response.isEmpty()) {
            const auto bytes = QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n';
            if (output.write(bytes) != bytes.size() || !output.flush())
                return 1;
        }
    }
    return 0;
}
