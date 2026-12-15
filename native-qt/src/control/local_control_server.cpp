#include "versus/control/local_control_server.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImage>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <utility>

#include <spdlog/spdlog.h>

namespace versus::control {

namespace {

constexpr qsizetype kMaxRequestBytes = 1024 * 1024;
constexpr qsizetype kMaxHeaderBytes = 16 * 1024;
constexpr qsizetype kMaxConnections = 32;
constexpr int kConnectionDeadlineMs = 10000;
constexpr int kDefaultLogLines = 250;

bool isHttpToken(const QByteArray &value) {
    return !value.isEmpty() && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || QByteArray("!#$%&'*+-.^_`|~").contains(c);
    });
}

QByteArray reasonPhrase(int status) {
    switch (status) {
        case 200:
            return "OK";
        case 201:
            return "Created";
        case 400:
            return "Bad Request";
        case 401:
            return "Unauthorized";
        case 404:
            return "Not Found";
        case 409:
            return "Conflict";
        case 500:
            return "Internal Server Error";
        default:
            return "Error";
    }
}

QString appDataPath(const QString &leaf) {
    if (!qEnvironmentVariable("VIDEO_MIXER_DATA_DIR").isEmpty()) {
        QDir dir(qEnvironmentVariable("VIDEO_MIXER_DATA_DIR"));dir.mkpath(".");return dir.filePath(leaf);
    }
#ifdef _WIN32
    const QString base = qEnvironmentVariable("LOCALAPPDATA");
    QDir dir(base.isEmpty() ? QDir::currentPath() : base);
#else
    QDir dir(QDir::homePath());
#endif
    if (!dir.exists("VideoMixer")) {
        dir.mkpath("VideoMixer");
    }
    dir.cd("VideoMixer");
    return dir.filePath(leaf);
}

bool ensureParentDir(const QString &path) {
    const QFileInfo info(path);
    const QDir parent = info.dir();
    return parent.exists() || QDir().mkpath(parent.absolutePath());
}

bool saveDocument(const QString &path, const QByteArray &bytes) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) &&
           file.write(bytes) == bytes.size() && file.commit();
}

QJsonDocument jsonDocumentFromBytes(const QByteArray &bytes) {
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError) {
        return {};
    }
    return doc;
}

QByteArray bearerValue(const QByteArray &value) {
    const QByteArray prefix = "Bearer ";
    if (value.size() >= prefix.size() &&
        value.left(prefix.size()).compare(prefix, Qt::CaseInsensitive) == 0) {
        return value.mid(prefix.size()).trimmed();
    }
    return {};
}

QString uniqueReportFileSuffix() {
    // Multiple requests (or publishers) can create reports in one millisecond.
    // Keep the readable timestamp without using it as the report's identity.
    return QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-zzz") +
           '-' + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QJsonArray readLogTail(const QString &path, int maxLines) {
    QJsonArray lines;
    if (path.isEmpty() || maxLines <= 0) {
        return lines;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return lines;
    }

    constexpr qint64 kReadChunkBytes = 64 * 1024;
    constexpr qint64 kMaximumTailBytes = 2 * 1024 * 1024;
    QByteArray tail;
    qint64 position = file.size();
    qsizetype newlineCount = 0;
    while (position > 0 && newlineCount <= maxLines && tail.size() < kMaximumTailBytes) {
        const qint64 remainingCapacity = kMaximumTailBytes - tail.size();
        const qint64 bytesToRead = std::min({position, kReadChunkBytes, remainingCapacity});
        position -= bytesToRead;
        if (!file.seek(position)) {
            return {};
        }
        const QByteArray chunk = file.read(bytesToRead);
        if (chunk.size() != bytesToRead) {
            return {};
        }
        newlineCount += chunk.count('\n');
        tail.prepend(chunk);
    }

    if (position > 0) {
        const qsizetype firstCompleteLine = tail.indexOf('\n');
        if (firstCompleteLine < 0) {
            return lines;
        }
        tail.remove(0, firstCompleteLine + 1);
    }

    QStringList tailLines = QString::fromUtf8(tail).split('\n');
    if (!tailLines.isEmpty() && tailLines.constLast().isEmpty()) {
        tailLines.removeLast();
    }
    const qsizetype firstLine = std::max<qsizetype>(0, tailLines.size() - maxLines);
    for (qsizetype i = firstLine; i < tailLines.size(); ++i) {
        QString line = tailLines.at(i);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        lines.append(line);
    }
    return lines;
}

}  // namespace

LocalControlServer::LocalControlServer(QObject *parent)
    : QObject(parent),
      server_(new QTcpServer(this)) {
    connect(server_, &QTcpServer::newConnection, this, [this]() {
        while (server_->hasPendingConnections()) {
            QTcpSocket *socket = server_->nextPendingConnection();
            if (buffers_.size() >= kMaxConnections) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            socket->setReadBufferSize(64 * 1024);
            buffers_.insert(socket, {});
            // An absolute deadline also bounds slow trickles and stalled readers.
            // The timer belongs to this socket and is canceled when it is deleted.
            QTimer::singleShot(kConnectionDeadlineMs, socket, [socket]() { socket->abort(); });
            connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                handleReadyRead(socket);
            });
            connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
                buffers_.remove(socket);
                socket->deleteLater();
            });
        }
    });
}

LocalControlServer::~LocalControlServer() {
    stop();
}

bool LocalControlServer::start(const LocalControlServerConfig &config) {
    if (server_->isListening()) {
        return true;
    }

    config_ = config;
    if (config_.token.isEmpty()) {
        config_.token = generateToken();
    }
    if (config_.discoveryPath.isEmpty()) {
        config_.discoveryPath = defaultDiscoveryPath();
    }
    if (config_.reportDir.isEmpty()) {
        config_.reportDir = defaultReportDir();
    }

    if (!server_->listen(QHostAddress::LocalHost, config_.port)) {
        spdlog::warn("[LocalControl] Failed to listen on 127.0.0.1:{} ({})",
                     config_.port,
                     server_->errorString().toStdString());
        return false;
    }

    discoveryFileWritten_ = writeDiscoveryFile();
    if (!discoveryFileWritten_) {
        spdlog::warn("[LocalControl] Started but failed to write discovery file");
    }
    spdlog::info("[LocalControl] Listening on http://127.0.0.1:{} discovery={}",
                 port(),
                 config_.discoveryPath.toStdString());
    return true;
}

void LocalControlServer::stop() {
    if (!server_) {
        return;
    }
    if (server_->isListening()) {
        server_->close();
    }
    const auto sockets = buffers_.keys();
    for (QTcpSocket *socket : sockets) {
        if (socket) {
            socket->abort();
        }
    }
    buffers_.clear();
    deviceScans_.clear();
    removeDiscoveryFile();
}

bool LocalControlServer::isRunning() const {
    return server_ && server_->isListening();
}

quint16 LocalControlServer::port() const {
    return server_ ? server_->serverPort() : 0;
}

QString LocalControlServer::token() const {
    return config_.token;
}

QString LocalControlServer::discoveryPath() const {
    return config_.discoveryPath;
}

void LocalControlServer::setDiagnosticsProvider(DiagnosticsProvider provider) {
    diagnosticsProvider_ = std::move(provider);
}

void LocalControlServer::setWindowSourcesProvider(SourcesProvider provider) {
    windowSourcesProvider_ = std::move(provider);
}

void LocalControlServer::setCameraSourcesProvider(SourcesProvider provider) {
    cameraSourcesProvider_ = std::move(provider);
}

void LocalControlServer::setSpoutSourcesProvider(SourcesProvider provider) {
    spoutSourcesProvider_ = std::move(provider);
}

void LocalControlServer::setAudioInputSourcesProvider(SourcesProvider provider) {
    audioInputSourcesProvider_ = std::move(provider);
}

void LocalControlServer::setStopCallback(StopCallback callback) {
    stopCallback_ = std::move(callback);
}

void LocalControlServer::setQuitCallback(QuitCallback callback) {
    quitCallback_ = std::move(callback);
}

void LocalControlServer::setRefreshPeerTransportsCallback(RefreshPeerTransportsCallback callback) {
    refreshPeerTransportsCallback_ = std::move(callback);
}

QString LocalControlServer::defaultDiscoveryPath() {
    return appDataPath("control.json");
}

QString LocalControlServer::defaultReportDir() {
    return appDataPath("reports");
}

QString LocalControlServer::generateToken() {
    QByteArray bytes;
    bytes.reserve(32);
    for (int i = 0; i < 4; ++i) {
        const quint64 value = QRandomGenerator::global()->generate64();
        bytes.append(QByteArray::number(static_cast<qulonglong>(value), 16).rightJustified(16, '0'));
    }
    return QString::fromLatin1(bytes);
}

void LocalControlServer::handleReadyRead(QTcpSocket *socket) {
    if (!socket) {
        return;
    }
    // Exactly one request per connection, including while an asynchronous
    // device query is pending. Additional input remains bounded by the socket.
    if (socket->property("controlRequestDispatched").toBool()) return;
    auto buffer = buffers_.find(socket);
    if (buffer == buffers_.end()) {
        return;
    }
    buffer->append(socket->read(kMaxRequestBytes - buffer->size() + 1));
    if (buffer->size() > kMaxRequestBytes) {
        sendError(socket, 400, "Request too large");
        return;
    }

    HttpRequest request;
    if (!tryParseRequest(socket, request)) {
        return;
    }
    socket->setProperty("controlRequestDispatched", true);
    routeRequest(socket, request);
}

bool LocalControlServer::tryParseRequest(QTcpSocket *socket, HttpRequest &request) {
    QByteArray &buffer = buffers_[socket];
    const qsizetype headerEnd = buffer.indexOf("\r\n\r\n");
    if (headerEnd > kMaxHeaderBytes || (headerEnd < 0 && buffer.size() > kMaxHeaderBytes)) {
        sendError(socket, 400, "Headers too large");
        return false;
    }
    if (headerEnd < 0) {
        return false;
    }

    const QByteArray headerBytes = buffer.left(headerEnd);
    QList<QByteArray> lines = headerBytes.split('\n');
    if (lines.empty()) {
        sendError(socket, 400, "Malformed HTTP request");
        return false;
    }

    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (i < lines.size() - 1) {
            if (!lines[i].endsWith('\r')) {
                sendError(socket, 400, "Malformed HTTP line ending");
                return false;
            }
            lines[i].chop(1);
        }
    }
    const QList<QByteArray> requestLine = lines[0].split(' ');
    if (requestLine.size() != 3 || !isHttpToken(requestLine[0]) ||
        !requestLine[1].startsWith('/') ||
        std::any_of(requestLine[1].begin(), requestLine[1].end(), [](unsigned char c) { return c <= 0x20 || c == 0x7f; }) ||
        (requestLine[2] != "HTTP/1.1" && requestLine[2] != "HTTP/1.0")) {
        sendError(socket, 400, "Malformed HTTP request line");
        return false;
    }

    request.method = requestLine[0];
    request.path = QString::fromUtf8(requestLine[1]);
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray &line = lines[i];
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0 || !isHttpToken(line.left(colon)) ||
            std::any_of(line.begin() + colon + 1, line.end(), [](unsigned char c) {
                return (c < 0x20 && c != '\t') || c == 0x7f;
            })) {
            sendError(socket, 400, "Malformed HTTP header");
            return false;
        }
        const QByteArray name = line.left(colon).toLower();
        if ((name == "content-length" || name == "authorization" || name == "x-video-mixer-token" || name == "host") &&
            request.headers.contains(name)) {
            sendError(socket, 400, "Duplicate HTTP framing or authentication header");
            return false;
        }
        request.headers.insert(name, line.mid(colon + 1).trimmed());
    }

    // This API accepts fixed-length bodies only. Never interpret unsupported
    // transfer coding or invalid lengths as an empty request body.
    if (request.headers.contains("transfer-encoding")) {
        sendError(socket, 400, "Transfer-Encoding is not supported");
        return false;
    }
    qint64 contentLength = 0;
    if (request.headers.contains("content-length")) {
        const QByteArray value = request.headers.value("content-length");
        bool valid = false;
        contentLength = value.toLongLong(&valid);
        if (!valid || value.isEmpty() ||
            !std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            sendError(socket, 400, "Invalid Content-Length");
            return false;
        }
    }
    if (contentLength > kMaxRequestBytes - headerEnd - 4) {
        sendError(socket, 400, "Request too large");
        return false;
    }
    const qsizetype totalNeeded = headerEnd + 4 + static_cast<qsizetype>(contentLength);
    if (buffer.size() < totalNeeded) {
        return false;
    }
    request.body = buffer.mid(headerEnd + 4, static_cast<qsizetype>(contentLength));
    buffer.remove(0, totalNeeded);
    return true;
}

void LocalControlServer::routeRequest(QTcpSocket *socket, const HttpRequest &request) {
    const QUrl url(request.path);
    const QString path = url.path();

    if (request.method == "GET" && path == "/health") {
        sendJson(socket, 200, healthJson());
        return;
    }

    if (!isAuthorized(request)) {
        sendError(socket, 401, "Missing or invalid local control token");
        return;
    }

    // Browser pages never need access to the native automation surface, even
    // if a token was accidentally pasted into a page. No CORS opt-in.
    if (request.headers.contains("origin") || request.headers.contains("sec-fetch-site")) {
        sendError(socket, 403, "Browser-originated control requests are not permitted");
        return;
    }
    if (path.startsWith("/studio/")) {
        const QString operation = path.mid(8);
        const bool read = operation == "state" || operation == "schema";
        if ((read && request.method != "GET") || (!read && request.method != "POST") ||
            (!read && operation != "command" && operation != "screenshot")) {
            sendError(socket, 400, "Unsupported studio operation or method"); return;
        }
        if (!studioProvider_) { sendError(socket, 409, "Mixer workspace is not running"); return; }
        const auto doc = QJsonDocument::fromJson(request.body);
        if (!read && !doc.isObject()) { sendError(socket, 400, "Expected a JSON object"); return; }
        if (operation == "screenshot" && screenshotPending_) {
            sendError(socket, 400, "Screenshot already in progress"); return;
        }
        QImage snapshot;
        auto fields = doc.object();
        if (operation == "state") {
            const QUrlQuery query(url);
            fields = QJsonObject{{"resource", query.queryItemValue("resource")}};
        }
        const auto result = studioProvider_(operation, fields, snapshot);
        if (!snapshot.isNull()) {
            sendScreenshot(socket, std::move(snapshot), doc.object());
            return;
        }
        sendJson(socket, result.contains("error") ? 400 : 200, QJsonDocument(result).toJson(QJsonDocument::Compact));
        return;
    }

    if (request.method == "GET" && path == "/diagnostics") {
        if (!diagnosticsProvider_) {
            sendError(socket, 500, "Diagnostics provider unavailable");
            return;
        }
        sendJson(socket, 200, diagnosticsProvider_());
        return;
    }

    if (request.method == "GET" && path == "/schema") {
        sendJson(socket, 200, schemaJson());
        return;
    }

    if (request.method == "GET" && path == "/sources/windows") {
        sendJson(socket, 200, sourcesJson(windowSourcesProvider_));
        return;
    }
    if (request.method == "GET" && path == "/sources/cameras") {
        sendDeviceSources(socket, path, cameraSourcesProvider_);
        return;
    }
    if (request.method == "GET" && path == "/sources/spout") {
        sendJson(socket, 200, sourcesJson(spoutSourcesProvider_));
        return;
    }
    if (request.method == "GET" && path == "/sources/audio-inputs") {
        sendDeviceSources(socket, path, audioInputSourcesProvider_);
        return;
    }
    if (request.method == "GET" && path == "/logs/recent") {
        const QUrlQuery query(url);
        const int lines = std::clamp(query.hasQueryItem("lines")
                                         ? query.queryItemValue("lines").toInt()
                                         : kDefaultLogLines,
                                     1,
                                     2000);
        sendJson(socket, 200, recentLogJson(lines));
        return;
    }
    if (request.method == "POST" && path == "/commands") {
        const QJsonDocument doc = jsonDocumentFromBytes(request.body);
        if (!doc.isObject()) {
            sendError(socket, 400, "Expected JSON object command body");
            return;
        }
        const QJsonObject body = doc.object();
        const QString command = body.value("command").toString().trimmed();
        if (command == "stop") {
            if (stopCallback_) {
                stopCallback_();
            }
            sendJson(socket, 200, R"({"ok":true,"command":"stop"})");
            return;
        }
        if (command == "quit") {
            sendJson(socket, 200, R"({"ok":true,"command":"quit"})");
            QTimer::singleShot(100, this, [this]() {
                if (quitCallback_) {
                    quitCallback_();
                } else {
                    QCoreApplication::quit();
                }
            });
            return;
        }
        if (command == "export_diagnostics") {
            if (!diagnosticsProvider_) {
                sendError(socket, 500, "Diagnostics provider unavailable");
                return;
            }
            QString pathOut = body.value("path").toString();
            if (pathOut.isEmpty()) {
                QDir().mkpath(config_.reportDir);
                pathOut = QDir(config_.reportDir).filePath(QString("diagnostics-%1.json").arg(uniqueReportFileSuffix()));
            }
            if (!ensureParentDir(pathOut)) {
                sendError(socket, 500, "Could not create diagnostics output directory");
                return;
            }
            if (!saveDocument(pathOut, diagnosticsProvider_() + '\n')) {
                sendError(socket, 500, "Could not write diagnostics file");
                return;
            }
            QJsonObject response{{"ok", true}, {"command", command}, {"path", pathOut}};
            sendJson(socket, 200, QJsonDocument(response).toJson(QJsonDocument::Compact));
            return;
        }
        if (command == "refresh_peer_transports") {
            if (!refreshPeerTransportsCallback_) {
                sendError(socket, 500, "Peer transport refresh callback unavailable");
                return;
            }
            const int acceptedPeerCount = refreshPeerTransportsCallback_();
            QJsonObject response{
                {"ok", acceptedPeerCount > 0},
                {"command", command},
                {"accepted_peer_count", acceptedPeerCount},
            };
            sendJson(socket,
                     acceptedPeerCount > 0 ? 200 : 409,
                     QJsonDocument(response).toJson(QJsonDocument::Compact));
            return;
        }
        if (command == "issue_report") {
            const QByteArray response = issueReportJson(request.body);
            const QJsonDocument responseDoc = jsonDocumentFromBytes(response);
            const bool created = responseDoc.isObject() && responseDoc.object().value("ok").toBool();
            sendJson(socket, created ? 201 : 500, response);
            return;
        }
        sendError(socket, 400, "Unknown command");
        return;
    }

    sendError(socket, 404, "Unknown local control endpoint");
}

bool LocalControlServer::isAuthorized(const HttpRequest &request) const {
    if (config_.token.isEmpty()) {
        return false;
    }
    const QByteArray authToken = bearerValue(request.headers.value("authorization"));
    if (QString::fromUtf8(authToken) == config_.token) {
        return true;
    }
    return QString::fromUtf8(request.headers.value("x-video-mixer-token")) == config_.token;
}

void LocalControlServer::sendScreenshot(QTcpSocket *socket, QImage image, const QJsonObject &request) {
    // Only the widget capture needs the GUI thread. Keep at most one snapshot
    // in flight and let the recorder keep receiving frames during PNG encoding.
    auto *watcher = new QFutureWatcher<QByteArray>(this);
    screenshotPending_ = true;
    connect(watcher, &QFutureWatcher<QByteArray>::finished, this,
            [this, watcher, client = QPointer<QTcpSocket>(socket)] {
        screenshotPending_ = false;
        watcher->deleteLater();
        if (!client || client->state() != QAbstractSocket::ConnectedState) return;
        try {
            const auto body = watcher->result();
            if (!body.isEmpty()) {
                sendJson(client, 200, body);
                return;
            }
        } catch (...) {
            // A failed worker must still complete the HTTP request.
        }
        sendError(client, 500, "Could not encode screenshot");
    });

    const int width = request["max_width"].toInt(1280);
    const auto target = request["target"].toString();
    watcher->setFuture(QtConcurrent::run([image = std::move(image), width, target]() mutable {
        if (image.width() > width) image = image.scaledToWidth(width, Qt::SmoothTransformation);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG", 30)) return QByteArray{};
        const QJsonObject reply{{"mime_type", "image/png"}, {"width", image.width()}, {"height", image.height()},
                                {"target", target}, {"data", QString::fromLatin1(bytes.toBase64())}};
        return QJsonDocument(reply).toJson(QJsonDocument::Compact);
    }));
}

void LocalControlServer::sendJson(QTcpSocket *socket, int status, const QByteArray &body) {
    // Exactly one request per connection, including while a response drains.
    disconnect(socket, &QTcpSocket::readyRead, this, nullptr);
    buffers_[socket].clear();
    const QByteArray response =
        "HTTP/1.1 " + QByteArray::number(status) + " " + reasonPhrase(status) + "\r\n"
        "Content-Type: application/json; charset=utf-8\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" +
        body;
    socket->write(response);
    socket->disconnectFromHost();
}

void LocalControlServer::sendError(QTcpSocket *socket, int status, const QString &message) {
    QJsonObject error{{"ok", false}, {"error", message}};
    sendJson(socket, status, QJsonDocument(error).toJson(QJsonDocument::Compact));
}

QByteArray LocalControlServer::healthJson() const {
    QJsonObject health{
        {"ok", true},
        {"schema", "video-mixer-local-control-v1"},
        {"pid", QCoreApplication::applicationPid()},
        {"version", QString(APP_VERSION)},
        {"port", static_cast<int>(port())},
        {"auth", "bearer"},
    };
    return QJsonDocument(health).toJson(QJsonDocument::Compact);
}

QByteArray LocalControlServer::schemaJson() const {
    QJsonObject root;
    root["ok"] = true;
    root["schema"] = "video-mixer-local-control-v1";
    root["studio"] = QJsonObject{{"version", 1}, {"schema", "/studio/schema"},
        {"state", "/studio/state"}, {"command", "/studio/command"}, {"screenshot", "/studio/screenshot"}};
    root["transport"] = "http-json-loopback";
    root["auth"] = "Authorization: Bearer <token>";
    root["notes"] = "Local control is opt-in, bound to 127.0.0.1, and intended for same-user automation.";
    root["endpoints"] = QJsonArray{
        QJsonObject{{"method", "GET"}, {"path", "/health"}, {"auth_required", false}},
        QJsonObject{{"method", "GET"}, {"path", "/schema"}, {"auth_required", true}},
        QJsonObject{{"method", "GET"}, {"path", "/diagnostics"}, {"auth_required", true}},
        QJsonObject{{"method", "GET"}, {"path", "/sources/windows"}, {"auth_required", true}},
        QJsonObject{{"method", "GET"}, {"path", "/sources/cameras"}, {"auth_required", true}},
        QJsonObject{{"method", "GET"}, {"path", "/sources/spout"}, {"auth_required", true}},
        QJsonObject{{"method", "GET"}, {"path", "/sources/audio-inputs"}, {"auth_required", true}},
        QJsonObject{{"method", "GET"}, {"path", "/logs/recent?lines=250"}, {"auth_required", true}},
        QJsonObject{{"method", "POST"}, {"path", "/commands"}, {"auth_required", true}},
    };
    root["commands"] = QJsonArray{
        QJsonObject{
            {"command", "stop"},
            {"description", "Stop the active stream and capture without closing the app."},
            {"body", QJsonObject{{"command", "stop"}}},
        },
        QJsonObject{
            {"command", "quit"},
            {"description", "Stop capture/stream state through the app callback, then quit the process."},
            {"body", QJsonObject{{"command", "quit"}}},
        },
        QJsonObject{
            {"command", "export_diagnostics"},
            {"description", "Write the current diagnostics JSON to the provided path or the default reports folder."},
            {"body", QJsonObject{{"command", "export_diagnostics"}, {"path", "<optional-path>"}}},
        },
        QJsonObject{
            {"command", "refresh_peer_transports"},
            {"description", "Rebuild each active peer transport while preserving its logical VDO.Ninja peer session."},
            {"body", QJsonObject{{"command", "refresh_peer_transports"}}},
        },
        QJsonObject{
            {"command", "issue_report"},
            {"description", "Write diagnostics, recent logs, and optional notes to a report JSON file."},
            {"body", QJsonObject{{"command", "issue_report"}, {"notes", "<optional-notes>"}}},
        },
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QByteArray LocalControlServer::sourcesJson(const SourcesProvider &provider) const {
    QJsonObject root{{"ok", true}, {"sources", provider ? provider() : QJsonArray{}}};
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

void LocalControlServer::sendDeviceSources(QTcpSocket *socket, const QString &kind, const SourcesProvider &provider) {
    // Concurrent clients share an in-flight scan. There can be at most one
    // camera and one microphone enumeration, with no stale device-list cache.
    auto *watcher = deviceScans_.value(kind);
    const bool startScan = !watcher;
    if (startScan) {
        watcher = new QFutureWatcher<QJsonArray>(this);
        deviceScans_.insert(kind, watcher);
        connect(watcher, &QFutureWatcher<QJsonArray>::finished, this, [this, watcher, kind] {
            if (deviceScans_.value(kind) == watcher) deviceScans_.remove(kind);
            watcher->deleteLater();
        });
    }
    connect(watcher, &QFutureWatcher<QJsonArray>::finished, this, [this, watcher, client = QPointer<QTcpSocket>(socket)] {
        if (!client || client->state() != QAbstractSocket::ConnectedState) return;
        try {
            sendJson(client, 200, QJsonDocument(QJsonObject{{"ok", true}, {"sources", watcher->result()}}).toJson(QJsonDocument::Compact));
        } catch (...) {
            sendError(client, 500, "Device enumeration failed");
        }
    });
    if (startScan) watcher->setFuture(QtConcurrent::run([provider] { return provider ? provider() : QJsonArray{}; }));
}

QByteArray LocalControlServer::recentLogJson(int maxLines) const {
    QJsonObject root{
        {"ok", true},
        {"path", config_.logPath},
        {"lines", readLogTail(config_.logPath, maxLines)},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QByteArray LocalControlServer::issueReportJson(const QByteArray &requestBody) {
    const QJsonDocument commandDoc = jsonDocumentFromBytes(requestBody);
    const QJsonObject command = commandDoc.isObject() ? commandDoc.object() : QJsonObject{};
    if (!QDir(config_.reportDir).exists() && !QDir().mkpath(config_.reportDir)) {
        QJsonObject error{{"ok", false}, {"error", "Could not create issue report directory"}, {"path", config_.reportDir}};
        return QJsonDocument(error).toJson(QJsonDocument::Compact);
    }
    const QString reportPath = QDir(config_.reportDir).filePath(QString("issue-report-%1.json").arg(uniqueReportFileSuffix()));

    QJsonObject report;
    report["schema"] = "video-mixer-issue-report-v1";
    report["generated_utc"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    report["notes"] = command.value("notes").toString();
    report["log_path"] = config_.logPath;
    report["log_tail"] = readLogTail(config_.logPath, kDefaultLogLines);

    if (diagnosticsProvider_) {
        const QJsonDocument diagnosticsDoc = jsonDocumentFromBytes(diagnosticsProvider_());
        report["diagnostics"] = diagnosticsDoc.isObject() ? diagnosticsDoc.object() : QJsonObject{};
    }

    QFile file(reportPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QJsonObject error{{"ok", false}, {"error", "Could not write issue report"}, {"path", reportPath}};
        return QJsonDocument(error).toJson(QJsonDocument::Compact);
    }
    const QByteArray reportBytes = QJsonDocument(report).toJson(QJsonDocument::Indented);
    if (file.write(reportBytes) != reportBytes.size() ||
        file.write("\n") != 1 ||
        !file.flush()) {
        file.close();
        QFile::remove(reportPath);
        QJsonObject error{{"ok", false}, {"error", "Could not write issue report"}, {"path", reportPath}};
        return QJsonDocument(error).toJson(QJsonDocument::Compact);
    }

    QJsonObject response{{"ok", true}, {"command", "issue_report"}, {"path", reportPath}};
    return QJsonDocument(response).toJson(QJsonDocument::Compact);
}

bool LocalControlServer::writeDiscoveryFile() {
    if (config_.discoveryPath.isEmpty() || !ensureParentDir(config_.discoveryPath)) {
        return false;
    }
    // Serialize replacement and ownership-checked cleanup across app instances.
    QLockFile lock(config_.discoveryPath + ".lock");
    if (!lock.tryLock(100)) {
        return false;
    }
    QJsonObject root{
        {"schema", "video-mixer-local-control-v1"},
        {"pid", QCoreApplication::applicationPid()},
        {"version", QString(APP_VERSION)},
        {"host", "127.0.0.1"},
        {"port", static_cast<int>(port())},
        {"base_url", QString("http://127.0.0.1:%1").arg(port())},
        {"token", config_.token},
        {"auth_header", "Authorization: Bearer <token>"},
        {"created_utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"endpoints", QJsonArray{
            "/health",
            "/diagnostics",
            "/schema",
            "/sources/windows",
            "/sources/cameras",
            "/sources/spout",
            "/sources/audio-inputs",
            "/logs/recent",
            "/commands",
        }},
        {"commands", QJsonArray{"stop", "quit", "export_diagnostics", "refresh_peer_transports", "issue_report"}},
    };
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented) + '\n';
    if (!saveDocument(config_.discoveryPath, bytes)) {
        return false;
    }
    discoveryFileContents_ = bytes;
    return true;
}

void LocalControlServer::removeDiscoveryFile() {
    if (config_.discoveryPath.isEmpty() || !discoveryFileWritten_) {
        return;
    }
    discoveryFileWritten_ = false;
    QLockFile lock(config_.discoveryPath + ".lock");
    if (!lock.tryLock(100)) {
        return;
    }
    QFile file(config_.discoveryPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    const bool ownsFile = file.readAll() == discoveryFileContents_;
    file.close();
    if (ownsFile) {
        QFile::remove(config_.discoveryPath);
    }
}

}  // namespace versus::control
