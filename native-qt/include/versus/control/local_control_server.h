#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QFutureWatcher>
#include <QString>

#include <functional>

class QImage;
class QTcpServer;
class QTcpSocket;

namespace versus::control {

struct LocalControlServerConfig {
    quint16 port = 0;
    QString token;
    QString discoveryPath;
    QString logPath;
    QString reportDir;
};

class LocalControlServer : public QObject {
    Q_OBJECT

  public:
    using DiagnosticsProvider = std::function<QByteArray()>;
    using SourcesProvider = std::function<QJsonArray()>;
    using StopCallback = std::function<void()>;
    using QuitCallback = std::function<void()>;
    using RefreshPeerTransportsCallback = std::function<int()>;
    // The GUI may return a shared screenshot snapshot for asynchronous encoding.
    using StudioProvider = std::function<QJsonObject(const QString &, const QJsonObject &, QImage &)>;

    explicit LocalControlServer(QObject *parent = nullptr);
    ~LocalControlServer() override;

    bool start(const LocalControlServerConfig &config);
    void stop();

    bool isRunning() const;
    bool hasDiscoveryFile() const { return discoveryFileWritten_; }
    quint16 port() const;
    QString token() const;
    QString discoveryPath() const;

    void setDiagnosticsProvider(DiagnosticsProvider provider);
    void setWindowSourcesProvider(SourcesProvider provider);
    // Camera/audio enumeration runs off the UI thread. Providers must own their
    // dependencies and remain safe if a client disconnects or this server stops.
    void setCameraSourcesProvider(SourcesProvider provider);
    void setSpoutSourcesProvider(SourcesProvider provider);
    void setAudioInputSourcesProvider(SourcesProvider provider);
    void setStopCallback(StopCallback callback);
    void setQuitCallback(QuitCallback callback);
    void setRefreshPeerTransportsCallback(RefreshPeerTransportsCallback callback);
    void setStudioProvider(StudioProvider provider) { studioProvider_ = std::move(provider); }

    static QString defaultDiscoveryPath();
    static QString defaultReportDir();
    static QString generateToken();

  private:
    struct HttpRequest {
        QByteArray method;
        QString path;
        QHash<QByteArray, QByteArray> headers;
        QByteArray body;
    };

    void handleReadyRead(QTcpSocket *socket);
    bool tryParseRequest(QTcpSocket *socket, HttpRequest &request);
    void routeRequest(QTcpSocket *socket, const HttpRequest &request);
    bool isAuthorized(const HttpRequest &request) const;
    void sendJson(QTcpSocket *socket, int status, const QByteArray &body);
    void sendError(QTcpSocket *socket, int status, const QString &message);
    QByteArray healthJson() const;
    QByteArray schemaJson() const;
    QByteArray sourcesJson(const SourcesProvider &provider) const;
    void sendScreenshot(QTcpSocket *socket, QImage image, const QJsonObject &request);
    void sendDeviceSources(QTcpSocket *socket, const QString &kind, const SourcesProvider &provider);
    QByteArray recentLogJson(int maxLines) const;
    QByteArray issueReportJson(const QByteArray &requestBody);
    bool writeDiscoveryFile();
    void removeDiscoveryFile();

    QTcpServer *server_ = nullptr;
    LocalControlServerConfig config_;
    DiagnosticsProvider diagnosticsProvider_;
    SourcesProvider windowSourcesProvider_;
    SourcesProvider cameraSourcesProvider_;
    SourcesProvider spoutSourcesProvider_;
    SourcesProvider audioInputSourcesProvider_;
    StopCallback stopCallback_;
    QuitCallback quitCallback_;
    RefreshPeerTransportsCallback refreshPeerTransportsCallback_;
    StudioProvider studioProvider_;
    bool screenshotPending_ = false;
    QHash<QTcpSocket*, QByteArray> buffers_;
    QHash<QString, QFutureWatcher<QJsonArray>*> deviceScans_;
    bool discoveryFileWritten_ = false;
    QByteArray discoveryFileContents_;
};

}  // namespace versus::control
