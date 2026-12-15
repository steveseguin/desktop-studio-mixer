#include "versus/control/studio_mcp.h"
#include "versus/control/local_control_server.h"
#include "versus/control/studio_contract.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <windows.h>

namespace versus::control {
namespace {
using Object = QJsonObject;
using Array = QJsonArray;
using Value = QJsonValue;

const QString prefix = "desktop_studio_";
const QString currentProtocol = "2026-07-28";
const Array legacyProtocols{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
const QString instructions =
    "Use desktop_studio_capabilities first, then desktop_studio_status for stable scene and source IDs. "
    "If disconnected, ask the operator to enable File > Local AI / MCP, attach to an authorized instance, "
    "or launch a new private show. Single mode changes Program immediately. In studio mode select Preview, "
    "check desktop_studio_screenshot, then take. Confirm before going live, recording or quitting. "
    "Use desktop_studio_wait_for to verify asynchronous operations. Disconnecting leaves Studio running.";

struct Failure {
    QString message;
    int code = -32602;
    Object data{};
};

Object textContent(const QString &text) {
    return {{"type", "text"}, {"text", text}};
}

Object jsonResult(const Object &value) {
    return {{"content", Array{textContent(QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact)))}},
            {"structuredContent", value}};
}

Object input(const Object &properties = {}, const Array &required = {}) {
    return {{"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}};
}

Object choice(const Array &options) {
    return {{"type", "string"}, {"enum", options}};
}

struct Target {
    QUrl base;
    QByteArray token;
    qint64 pid = 0;
};

// Discovery stays on the local machine. Never include the file contents in an MCP response.
Target readTarget(const QString &filename) {
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly))
        throw Failure{"Studio is offline. Enable File > Local AI / MCP, attach to a running instance or launch a show."};
    const auto bytes = file.read(16385);
    const auto data = QJsonDocument::fromJson(bytes).object();
    const QUrl url(data["base_url"].toString(), QUrl::StrictMode);
    const auto token = data["token"].toString().toUtf8();
    const auto pid = data["pid"].toInteger();
    if (bytes.size() > 16384 || !url.isValid() || url.scheme() != "http" || url.host() != "127.0.0.1" ||
        url.port() <= 0 || !url.userInfo().isEmpty() || !url.path().isEmpty() || url.hasQuery() || url.hasFragment() ||
        pid < 1 || token.isEmpty() || token.size() > 1024 || token.contains('\r') || token.contains('\n'))
        throw Failure{"Invalid Studio discovery file."};
    return {url, token, pid};
}

class Studio {
    QNetworkAccessManager network;
    QString selected;
    Object get(const Target &target, const QString &path, const Object &body = {}, int timeoutMs = 15000,
               const QString &resource = {}) {
        QUrl url = target.base;
        url.setPath(path);
        if (!resource.isEmpty()) {
            QUrlQuery query;
            query.addQueryItem("resource", resource);
            url.setQuery(query);
        }
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        if (path != "/health") request.setRawHeader("Authorization", "Bearer " + target.token);
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        QNetworkReply *reply = body.isEmpty() ? network.get(request)
            : network.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, reply, &QNetworkReply::abort);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        timer.start(timeoutMs);
        if (!reply->isFinished()) loop.exec();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto data = QJsonDocument::fromJson(reply->readAll());
        reply->deleteLater();
        if (!status) throw Failure{"Studio did not respond. Check local control and the selected instance."};
        if (status != 200 || !data.isObject())
            throw Failure{data.object()["error"].toString(QString("Studio request failed (%1).").arg(status))};
        return data.object();
    }

    Object verify(const Target &target) {
        const auto health = get(target, "/health", {}, 3000);
        if (health["pid"].toInteger() != target.pid || health["schema"] != "video-mixer-local-control-v1")
            throw Failure{"Stale Studio connection. Reattach to the intended instance."};
        return health;
    }

public:
    explicit Studio(QString discovery) : selected(std::move(discovery)) {
        network.setProxy(QNetworkProxy::NoProxy);
    }

    Object request(const QString &route, const Object &body = {}) {
        const auto target = readTarget(selected);
        verify(target);
        return get(target, route, body);
    }

    Object state(const QString &resource = {}) {
        const auto target = readTarget(selected);
        verify(target);
        return get(target, "/studio/state", {}, 15000, resource);
    }

    Object capabilities() {
        const auto schema = studioSchema();
        Object result{{"connected", false}, {"adapterVersion", APP_VERSION}, {"schemaVersion", schema["version"]},
                      {"commands", Array::fromStringList(schema["commands"].toObject().keys())}};
        try {
            const auto target = readTarget(selected);
            result["appVersion"] = verify(target)["version"];
            const auto actual = get(target, "/studio/schema");
            result["pid"] = target.pid;
            result["connected"] = true;
            result["schemaVersion"] = actual["version"];
            result["commands"] = Array::fromStringList(actual["commands"].toObject().keys());
        } catch (const Failure &failure) {
            result["message"] = failure.message;
        }
        return result;
    }

    Object attach(const QString &path) {
        const auto target = readTarget(path);
        verify(target);
        get(target, "/studio/state");
        selected = QFileInfo(path).absoluteFilePath();
        return {{"attached", true}, {"pid", target.pid}};
    }

    Object launch(const Object &options) {
        QString executable = options["executable"].toString(qEnvironmentVariable("DESKTOP_STUDIO_EXECUTABLE"));
        if (executable.isEmpty()) executable = QCoreApplication::applicationFilePath();
        QFileInfo program(executable);
        if (!program.isFile() || program.fileName().compare("desktop-studio.exe", Qt::CaseInsensitive) != 0)
            throw Failure{"Choose a Desktop Studio executable (desktop-studio.exe)."};
        const auto windowState = options["windowState"].toString();
        const bool headless = options["headless"].toBool(windowState.isEmpty());
        if (headless && !windowState.isEmpty())
            throw Failure{"Choose headless or windowState, not both."};
        const auto root = QFileInfo(LocalControlServer::defaultDiscoveryPath()).absoluteDir();
        if (!root.mkpath("automation")) throw Failure{"Could not create the automation folder."};
        QTemporaryDir dir(root.filePath("automation/session-XXXXXX"));
        if (!dir.isValid()) throw Failure{"Could not create a private Studio session."};
        const QString filename = dir.filePath("control.json");
        QStringList args{"--local-control-port=0", "--local-control-discovery=" + filename};
        if (headless) args << "--studio-headless";
        if (!windowState.isEmpty()) args << "--studio-window=" + windowState;
        QString show = "current user show";
        if (options.contains("show")) {
            show = QFileInfo(options["show"].toString()).absoluteFilePath();
            args << "--studio-show=" + show;
        }
        QProcess app;
        app.setProgram(program.absoluteFilePath());
        app.setArguments(args);
        app.setStandardInputFile(QProcess::nullDevice());
        app.setStandardOutputFile(QProcess::nullDevice());
        app.setStandardErrorFile(QProcess::nullDevice());
        qint64 pid = 0;
        if (!app.startDetached(&pid)) throw Failure{"Could not launch Desktop Studio."};
        dir.setAutoRemove(false);
        QDeadlineTimer deadline(30000);
        const auto handle = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
        while (!deadline.hasExpired()) {
            if (handle && WaitForSingleObject(handle, 0) == WAIT_OBJECT_0) {
                CloseHandle(handle);
                throw Failure{"Studio closed during launch. Check the show path and whether it is already open."};
            }
            if (QFileInfo::exists(filename)) {
                try {
                    if (readTarget(filename).pid == pid) {
                        attach(filename);
                        if (handle) CloseHandle(handle);
                        return {{"pid", pid}, {"headless", headless}, {"discovery", filename}, {"show", show}};
                    }
                } catch (const Failure &) { /* The window may still be loading its show. */ }
            }
            QThread::msleep(100);
        }
        if (handle) CloseHandle(handle);
        throw Failure{"Studio startup timed out. Check the app before retrying. Discovery file: " + filename};
    }
};

const Array conditions{"recording.started", "recording.idle", "export.idle", "output.live", "output.idle",
                       "transition.idle", "source.frame", "replay.idle", "replay.buffered", "collection.idle", "chat.ready", "chat.shown", "chat.hidden"};

Object waitFor(Studio &studio, const Object &args) {
    const QString condition = args["condition"].toString();
    if ((condition == "source.frame") != args.contains("source"))
        throw Failure{"Supply a source ID only for source.frame."};
    if (args.contains("seconds") && condition != "replay.buffered")
        throw Failure{"Supply seconds only for replay.buffered."};
    QDeadlineTimer deadline(args["timeoutMs"].toInt(10000));
    do {
        const auto state = studio.state();
        const auto recording = state["recording"].toObject();
        const auto output = state["output"].toObject();
        const auto chat = state["chat"].toObject();
        if (condition == "source.frame") {
            Object source;
            for (const auto &item : state["sources"].toArray()) {
                if (item.toObject()["id"] == args["source"]) { source = item.toObject(); break; }
            }
            if (source.isEmpty()) throw Failure{"Source not found."};
            if (!source.contains("has_frame")) throw Failure{"Update Studio to wait for a source picture."};
            if (source["has_frame"].toBool()) return state;
            if (source["kind"] == "microphone" || source["kind"] == "desktop")
                throw Failure{"An audio-only source has no picture."};
        }
        if (condition == "replay.buffered") {
            const auto replay = state["replay"].toObject();
            const int seconds = args["seconds"].toInt(1);
            if (!replay["enabled"].toBool()) throw Failure{"Enable replay before waiting for buffered video."};
            if (seconds > replay["length"].toInt()) throw Failure{"Requested seconds exceed the configured replay length."};
            if (replay["seconds"].toDouble() >= seconds) return state;
        }
        if (condition == "recording.started") {
            if (recording["program_failed"].toBool())
                throw Failure{"Program recording failed: " + recording["status"].toString()};
            if (recording["program_active"].toBool() && recording["duration_ms"].toInteger() > 0) {
                // The encoder can submit frames before the muxer opens its
                // destination. Older Studio versions do not expose last_path.
                if (!recording.contains("last_path")) return state;
                const QFileInfo file(recording["last_path"].toString());
                if (file.isFile() && file.size() > 0) return state;
            }
        }
        const bool met =
            (condition == "recording.idle" && !recording["busy"].toBool()) ||
            (condition == "export.idle" && !recording["exporting"].toBool()) ||
            (condition == "output.live" && output["live"].toBool()) ||
            (condition == "output.idle" && !output["active"].toBool() && !output["starting"].toBool() && !output["stopping"].toBool()) ||
            (condition == "transition.idle" && !state["transitioning"].toBool()) ||
            (condition == "replay.idle" && !state["replay"].toObject()["saving"].toBool()) ||
            (condition == "collection.idle" && !state["show_collection"].toObject()["busy"].toBool()) ||
            (condition == "chat.ready" && chat["ready"].toBool()) ||
            (condition == "chat.shown" && chat["on_screen"].toBool() && chat["pending_show"].toString().isEmpty()) ||
            (condition == "chat.hidden" && !chat["on_screen"].toBool() && chat["pending_show"].toString().isEmpty());
        if (met) return state;
        QThread::msleep(150);
    } while (!deadline.hasExpired());
    throw Failure{"Timed out waiting for " + condition + ". Read status before retrying."};
}

struct Tool {
    QString name;
    QString description;
    Object schema;
    bool readOnly;
    std::function<Object(Studio &, const Object &)> invoke;
};

QMap<QString, Tool> catalog() {
    QMap<QString, Tool> tools;
    const Object path{{"type","string"},{"minLength",1},{"maxLength",4096}};
    const auto add = [&](Tool tool) {
        tool.name.prepend(prefix);
        tools.insert(tool.name, tool);
    };
    add({"capabilities", "Check connection, version and commands. Available before Studio starts.", input(), true,
        [](Studio &s, const Object &) { return jsonResult(s.capabilities()); }});
    add({"attach", "Select a running Studio window by its private discovery file.", input({{"discovery",path}}, {"discovery"}), false,
        [](Studio &s, const Object &args) { return jsonResult(s.attach(args["discovery"].toString())); }});
    add({"launch", "Start a separate Studio, headless by default. Set windowState for a desktop session without requesting focus, or headless=false alone for normal startup. Use a new absolute show path for isolation. Disconnect leaves Studio running.",
        input({{"executable",path}, {"show",path}, {"headless", Object{{"type","boolean"}}},
               {"windowState",choice({"tray","minimized","background"})}}), false,
        [](Studio &s, const Object &args) { return jsonResult(s.launch(args)); }});
    add({"status", "Read window visibility and focus, active show, source IDs, meters, recording and recovery paths, replay, chat and output state.", input(), true,
        [](Studio &s, const Object &) { return jsonResult(s.state()); }});
    add({"schema", "Read the connected app's complete Studio contract. Offline, use studio://schema.", input(), true,
        [](Studio &s, const Object &) { return jsonResult(s.request("/studio/schema")); }});
    add({"sources", "List local capture devices and IDs for adding sources.",
        input({{"kind",choice({"cameras","windows","spout","audio-inputs"})}}, {"kind"}), true,
        [](Studio &s, const Object &args) { return jsonResult(s.request("/sources/" + args["kind"].toString())); }});
    auto screenshot = studioSchema()["screenshot"].toObject();
    screenshot.remove("required"); // Default target is Program.
    add({"screenshot", "Return an app-rendered PNG of Program (default), Preview, Setup, Guests, Health, Encoders, Rundown (fresh read-only views) or the Studio window without showing or focusing it.",
        screenshot, true, [](Studio &s, Object args) {
            if (!args.contains("target")) args["target"] = "program";
            const auto image = s.request("/studio/screenshot", args);
            return Object{{"content",Array{Object{{"type","image"},{"mimeType",image["mime_type"]},{"data",image["data"]}}}}};
        }});
    add({"wait_for", "Wait and return status. recording.started checks for Program data on disk. source.frame requires a source ID. replay.buffered accepts a minimum seconds count (default 1). Check outcomes after idle. Default timeout is 10 seconds.",
        input({{"condition",choice(conditions)}, {"timeoutMs",Object{{"type","integer"},{"minimum",100},{"maximum",25000}}},
               {"source",Object{{"type","string"},{"minLength",1},{"maxLength",64}}},
               {"seconds",Object{{"type","integer"},{"minimum",1},{"maximum",60}}}}, {"condition"}), true,
        [](Studio &s, const Object &args) { return jsonResult(waitFor(s, args)); }});
    add({"quit", "Stop publishing, finalize recordings and exit the selected Studio instance.", input(), false,
        [](Studio &s, const Object &) { return jsonResult(s.request("/commands", {{"command","quit"}})); }});

    // Keep nested objects, unique arrays and every native field constraint intact.
    const auto commands = studioSchema()["commands"].toObject();
    for (auto it = commands.begin(); it != commands.end(); ++it) {
        const auto command = it.key();
        auto schema = it.value().toObject();
        auto properties = schema["properties"].toObject();
        properties.remove("command");
        schema["properties"] = properties;
        Array required;
        for (const auto &field : schema["required"].toArray())
            if (field != "command") required.append(field);
        schema["required"] = required;
        const QString description = schema.take("description").toString();
        add({QString(command).replace('.', '_'), description, schema,
             command == "chat.status" || command == "chat.messages",
             [command](Studio &s, Object args) {
                 args["command"] = command;
                 return jsonResult(s.request("/studio/command", args));
             }});
    }
    return tools;
}

const QMap<QString, QString> resources{
    {"state", "Current Studio state"}, {"schema", "Bundled Studio command contract"},
    {"scenes", "Preview, Program and scene layers"}, {"sources", "Sources in the show"},
    {"encoders", "Encoder comparison progress and recommendations"},
    {"preflight", "Advisory Program source, audio and destination checks"},
    {"health", "Live output warnings, drops and reconnects"}, {"rundown", "Planned segments and operator clock"},
    {"output", "Publishing and destination status"}, {"recording", "Recording and export status"},
    {"replay", "Replay buffer and clip status"}, {"chat", "Chat and featured comment status"}
};

Object readResource(Studio &studio, const QString &uri) {
    const auto key = uri.mid(9);
    if (!uri.startsWith("studio://") || !resources.contains(key)) throw Failure{"Unknown Studio resource."};
    if (key == "schema") return studioSchema();
    if (key == "state") return studio.state();
    // Older servers ignore the query and return the entire state. Keep the
    // projection here so both versions expose exactly the same MCP resource.
    const auto state = studio.state(key);
    if (key == "scenes") return {{"scenes",state["scenes"]},{"preview",state["preview"]},{"program",state["program"]},
        {"program_name",state["program_name"]},{"program_background",state["program_background"]},
        {"program_layers",state["program_layers"]},{"transitioning",state["transitioning"]}};
    if (key == "sources") return {{"sources",state["sources"]},{"selected_source",state["selected_source"]}};
    return state[key].toObject();
}

struct Prompt { QString description, message; };
const QMap<QString, Prompt> prompts{
    {"preflight", {"Check a show before going live.",
        "Read studio://preflight and studio://health. Inspect Preview and Program. Review source errors, audio meters, muted tracks, "
        "practice chat, private break, recording space and destination health. List any issues. Do not change the show."}},
    {"rehearse", {"Plan and verify a private recording.",
        "Inspect Setup and the configured recording tracks. Confirm the show, new MKV path and any extra tracks with me. "
        "Use desktop_studio_record_rehearse without publishing. Wait for recording.started, inspect Program, "
        "then wait up to 25000 ms for recording.idle. Report the files, duration, dropped frames and any errors. "
        "Leave existing recordings alone."}},
    {"review_scene", {"Compare the staged scene with Program.",
        "Check the workspace mode and compare Preview and Program screenshots. Review framing, crops, overlays "
        "and legibility. Explain the effect of a take and wait for my approval before switching."}}
};

class Server {
    Studio studio;
    const QMap<QString, Tool> tools = catalog();
    bool initialized = false;

    Object call(const Object &params) {
        const auto it = tools.constFind(params["name"].toString());
        if (it == tools.cend()) throw Failure{"Unknown Studio tool."};
        try {
            if (params.contains("arguments") && !params["arguments"].isObject())
                throw Failure{"Tool arguments must be an object."};
            const auto args = params["arguments"].toObject();
            const auto error = validateStudioRequest(args, it->schema, true);
            if (!error.isEmpty()) throw Failure{error};
            return it->invoke(studio, args);
        } catch (const Failure &failure) {
            return {{"isError", true}, {"content", Array{textContent(failure.message)}}};
        }
    }

    Object dispatch(const QString &method, const Object &params, bool modern) {
        const Object info{{"name","desktop-studio"}, {"version",APP_VERSION}};
        const Object features{{"tools",Object{}}, {"resources",Object{}}, {"prompts",Object{}}};
        if (method == "ping") return {};
        if (method == "server/discover") {
            return {{"supportedVersions",Array{currentProtocol}}, {"capabilities",features},
                    {"_meta",Object{{"io.modelcontextprotocol/serverInfo",info}}}, {"instructions",instructions}};
        }
        if (method == "initialize") {
            const auto version = params["protocolVersion"].toString();
            if (version.isEmpty()) throw Failure{"Missing protocolVersion."};
            initialized = true;
            return {{"protocolVersion",legacyProtocols.contains(version) ? version : legacyProtocols.first().toString()},
                    {"serverInfo",info}, {"capabilities",features}, {"instructions",instructions}};
        }
        if (!modern && !initialized) throw Failure{"Initialize the MCP client first.", -32600};
        if (method == "tools/list") {
            Array list;
            for (const auto &tool : tools) {
                const Object annotations{{"readOnlyHint",tool.readOnly}, {"destructiveHint",!tool.readOnly},
                                         {"openWorldHint",!tool.readOnly}};
                list.append(Object{{"name",tool.name},{"description",tool.description},
                                   {"inputSchema",tool.schema},{"annotations",annotations}});
            }
            return {{"tools",list}};
        }
        if (method == "tools/call") return call(params);
        if (method == "resources/list") {
            Array list;
            for (auto it = resources.begin(); it != resources.end(); ++it)
                list.append(Object{{"uri","studio://" + it.key()}, {"name",it.key()},
                                   {"description",it.value()}, {"mimeType","application/json"}});
            return {{"resources",list}};
        }
        if (method == "resources/templates/list") return {{"resourceTemplates",Array{}}};
        if (method == "resources/read") {
            const QString uri = params["uri"].toString();
            const auto data = readResource(studio, uri);
            const auto content = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
            return {{"contents",Array{Object{{"uri",uri},{"mimeType","application/json"},{"text",content}}}}};
        }
        if (method == "prompts/list") {
            Array list;
            for (auto it = prompts.begin(); it != prompts.end(); ++it)
                list.append(Object{{"name",it.key()}, {"description",it->description}});
            return {{"prompts",list}};
        }
        if (method == "prompts/get") {
            const auto it = prompts.constFind(params["name"].toString());
            if (it == prompts.cend()) throw Failure{"Unknown Studio prompt."};
            return {{"description",it->description}, {"messages",Array{Object{{"role","user"},{"content",textContent(it->message)}}}}};
        }
        throw Failure{"Method not found.", -32601};
    }

public:
    explicit Server(const QString &filename) : studio(filename) {}

    QByteArray handle(const QByteArray &line) {
        QJsonParseError parse;
        const auto request = QJsonDocument::fromJson(line, &parse).object();
        const auto id = request.value("id");
        const QString method = request["method"].toString();
        Object response{{"jsonrpc","2.0"}, {"id", id.isUndefined() ? Value(Value::Null) : id}};
        try {
            if (parse.error != QJsonParseError::NoError) throw Failure{"Parse error.", -32700};
            if (request["jsonrpc"] != "2.0" || method.isEmpty()) throw Failure{"Invalid request.", -32600};
            if (id.isUndefined()) return {}; // Notifications must never trigger tool actions.
            if (!id.isString() && !id.isDouble()) throw Failure{"Invalid request ID.", -32600};
            if (request.contains("params") && !request["params"].isObject()) throw Failure{"Expected object parameters."};
            const auto params = request["params"].toObject();
            const auto version = params["_meta"].toObject().value("io.modelcontextprotocol/protocolVersion");
            const bool modern = !version.isUndefined() || method == "server/discover";
            if (!version.isUndefined() && version != currentProtocol)
                throw Failure{"Unsupported protocol version", -32022, {{"supported",Array{currentProtocol}},{"requested",version}}};
            auto result = dispatch(method, params, modern);
            if (modern) {
                result["resultType"] = "complete";
                if (method.endsWith("/list") || method == "server/discover" || method == "resources/read" || method == "prompts/get") {
                    result["ttlMs"] = method == "resources/read" ? 0 : 60000;
                    result["cacheScope"] = "private";
                }
            }
            response["result"] = result;
        } catch (const Failure &failure) {
            Object error{{"code",failure.code},{"message",failure.message}};
            if (!failure.data.isEmpty()) error["data"] = failure.data;
            response["error"] = error;
        }
        return QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n';
    }
};
} // namespace

int runStudioMcp(int argc, char *argv[]) {
    QCoreApplication application(argc, argv);
    const auto args = application.arguments();
    auto target = qEnvironmentVariable("DESKTOP_STUDIO_DISCOVERY");
    if (args.size() == 4 && args[2] == "--discovery") target = args[3];
    else if (args.size() != 2) return 2;
    if (target.isEmpty()) target = LocalControlServer::defaultDiscoveryPath();
    Server server(target);
    // A Windows GUI executable has no console. Use the inherited pipe handles
    // directly and reserve stdout exclusively for newline-delimited JSON-RPC.
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
    char buffer[16384];
    QByteArray line;
    DWORD count = 0;
    while (ReadFile(in, buffer, sizeof(buffer), &count, nullptr) && count) {
        for (DWORD i = 0; i < count; ++i) {
            if (buffer[i] != '\n') {
                if (line.size() >= 2 * 1024 * 1024) return 2;
                line.append(buffer[i]);
                continue;
            }
            if (line.trimmed().isEmpty()) { line.clear(); continue; }
            const auto response = server.handle(line);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            line.clear();
            for (qsizetype sent = 0; sent < response.size();) {
                DWORD bytes = 0;
                if (!WriteFile(out, response.constData()+sent, DWORD(response.size()-sent), &bytes, nullptr) || !bytes) return 1;
                sent += bytes;
            }
        }
    }
    return 0;
}
} // namespace versus::control
