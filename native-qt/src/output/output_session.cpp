#include "versus/output/output_session.h"
#include "matroska_stream.h"
#include "versus/mixer/process_worker.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QJsonArray>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include "versus/webrtc/media_clock.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace versus::output {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t kMaximumQueueBytes = 8 * 1024 * 1024;
constexpr int64_t kMaximumQueueAge100ns = 10000000;
struct OutputError : std::runtime_error {
    bool permanent, fresh;
    OutputError(const char *message, bool permanent = false, bool fresh = false)
        : std::runtime_error(message), permanent(permanent), fresh(fresh) {}
};
struct Packet {
    enum class Kind { Video, Opus, Pcm } kind;
    QByteArray data;
    int64_t pts = 0;
    int width = 0, height = 0;
    bool keyframe = false;
    int audioTrack = 0;
};
bool sameOrigin(const QUrl &a, const QUrl &b) {
    return a.scheme() == b.scheme() && a.host().compare(b.host(), Qt::CaseInsensitive) == 0 &&
        a.port(a.scheme() == "https" ? 443 : 80) == b.port(b.scheme() == "https" ? 443 : 80);
}
bool allowedHttpUrl(const QUrl &url) {
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty() && !url.hasFragment() &&
        (url.scheme() == "http" || url.scheme() == "https");
}
struct HttpResult {
    int status = 0;
    bool oversized = false;
    QByteArray body, contentType, links;
    QUrl url, location;
    QNetworkReply::NetworkError networkError = QNetworkReply::NoError;
};

std::vector<webrtc::IceServerConfig> iceServers(const QByteArray &links) {
    std::vector<webrtc::IceServerConfig> result;
    const QString text = QString::fromUtf8(links);
    auto matches = QRegularExpression("<([^>]+)>([^<]*)").globalMatch(text);
    while (matches.hasNext() && result.size() < 16) {
        const auto match = matches.next();
        const auto attributes = match.captured(2);
        const auto attribute = [&](const QString &name) {
            const auto pattern = QString("(?:^|;)\\s*%1\\s*=\\s*(?:\"((?:\\\\.|[^\"])*)\"|([^\\s;,]+))").arg(name);
            const auto parsed = QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption).match(attributes);
            auto value = parsed.captured(1).isNull() ? parsed.captured(2) : parsed.captured(1);
            value.replace(QRegularExpression("\\\\(.)"), "\\1");
            return value;
        };
        if (!attribute("rel").toLower().split(QRegularExpression("\\s+")).contains("ice-server")) continue;
        const auto url = match.captured(1);
        if (!url.startsWith("stun:") && !url.startsWith("stuns:") &&
            !url.startsWith("turn:") && !url.startsWith("turns:")) continue;
        result.push_back({url.toStdString(), attribute("username").toStdString(),
                          attribute("credential").toStdString(), !url.contains("transport=tcp")});
    }
    return result;
}
bool hasTurnServer(const std::vector<webrtc::IceServerConfig> &servers) {
    return std::any_of(servers.begin(), servers.end(), [](const auto &server) {
        return server.url.rfind("turn:", 0) == 0 || server.url.rfind("turns:", 0) == 0;
    });
}
} // namespace

struct Session::Impl {
    Config config;
    MediaConfig media;
    std::function<void()> requestKeyframe;
    std::atomic<bool> stopping{true}, restartRequested{false};
    std::atomic<bool> suspended{false};
    std::thread worker;
    mutable std::mutex mutex;
    std::condition_variable ready;
    bool finishing = false; // mutex, recording only
    bool paired = false; // Set before either destination starts.
    bool retryFailed = false; // mutex, explicit operator retry only
    std::deque<Packet> queue;
    size_t queuedBytes = 0;
    std::string queueFailure = "Output stalled; reconnecting with fresh media.";
    Status current;
    std::vector<webrtc::IceServerConfig> cachedIceServers;

    Impl(Config config, MediaConfig media, std::function<void()> request)
        : config(std::move(config)), media(std::move(media)), requestKeyframe(std::move(request)) {}

    void setState(State state, const std::string &message) {
        std::lock_guard lock(mutex);
        current.state = state; current.message = message;
        if (finishing && state == State::Error) ready.notify_all();
    }
    void clearQueue() {
        std::lock_guard lock(mutex);
        queue.clear(); queuedBytes = 0;
        if (finishing) ready.notify_all();
    }
    bool push(Packet packet) {
        if (stopping.load() || suspended.load() || packet.data.isEmpty()) return false;
        std::lock_guard lock(mutex);
        if (finishing || stopping.load() || current.state == State::Error) return false;
        if (queuedBytes + size_t(packet.data.size()) > kMaximumQueueBytes ||
            (!queue.empty() && packet.pts - queue.front().pts > kMaximumQueueAge100ns)) {
            queueFailure = "Output queue exceeded its bound (" + std::to_string(queuedBytes/1024) + " KiB, " +
                std::to_string(queue.size()) + " packets, " + std::to_string(queue.empty() ? 0 : (packet.pts-queue.front().pts)/10000) + " ms).";
            queue.clear(); queuedBytes = 0;
            restartRequested.store(true);
            ready.notify_one();
            return false;
        }
        queuedBytes += size_t(packet.data.size()); queue.push_back(std::move(packet));
        ready.notify_one();
        return true;
    }
    bool pop(Packet &packet, int timeoutMs = 10) {
        std::unique_lock lock(mutex);
        ready.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            return stopping.load() || restartRequested.load() || !queue.empty();
        });
        if (stopping.load()) return false;
        if (restartRequested.load()) throw OutputError(queueFailure.c_str());
        if (queue.empty()) return false;
        packet = std::move(queue.front()); queue.pop_front(); queuedBytes -= size_t(packet.data.size());
        if (finishing && queue.empty()) ready.notify_all();
        return true;
    }
    void count(const Packet &packet) {
        std::lock_guard lock(mutex);
        if (packet.kind == Packet::Kind::Video) { ++current.videoPackets; current.videoBytes += packet.data.size(); }
        else { ++current.audioPackets; current.audioBytes += packet.data.size(); }
    }
    bool pause(int milliseconds) {
        std::unique_lock lock(mutex);
        ready.wait_for(lock, std::chrono::milliseconds(milliseconds), [&] { return stopping.load() || suspended.load(); });
        return !stopping.load();
    }

    HttpResult http(QNetworkAccessManager &network, QByteArray method, QUrl url,
                    const QByteArray &body, const QUrl &credentialOrigin, bool cleanup = false) {
        const auto started = Clock::now();
        for (int redirects = 0; redirects <= 5; ++redirects) {
            if (!allowedHttpUrl(url)) throw OutputError("WHIP returned an invalid HTTP destination.", true);
            QNetworkRequest request(url);
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
            request.setHeader(QNetworkRequest::ContentTypeHeader, "application/sdp");
            request.setRawHeader("Accept", "application/sdp");
            if (method == "OPTIONS") {
                request.setRawHeader("Access-Control-Request-Method", "POST");
                request.setRawHeader("Access-Control-Request-Headers", "Link");
            }
            if (!config.bearerToken.empty() && sameOrigin(url, credentialOrigin))
                request.setRawHeader("Authorization", "Bearer " + QByteArray::fromStdString(config.bearerToken));
            auto *reply = network.sendCustomRequest(request, method, body);
            reply->setReadBufferSize(1024 * 1024 + 1);
            QEventLoop loop;
            QTimer timer; timer.setInterval(25);
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
                if ((!cleanup && stopping.load()) ||
                    Clock::now() - started > std::chrono::milliseconds(cleanup ? 1500 : 10000) ||
                    reply->bytesAvailable() > 1024 * 1024) { reply->abort(); loop.quit(); }
            });
            timer.start();
            if (!reply->isFinished()) loop.exec();
            timer.stop();
            HttpResult result;
            result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            result.networkError = reply->error();
            result.body = reply->readAll(); result.url = url;
            result.contentType = reply->rawHeader("Content-Type");
            result.location = url.resolved(QUrl(QString::fromUtf8(reply->rawHeader("Location"))));
            if (!reply->hasRawHeader("Location")) result.location = {};
            for (const auto &header : reply->rawHeaderPairs())
                if (header.first.toLower() == "link") result.links += header.second + ',';
            delete reply;
            result.oversized = result.body.size() > 1024 * 1024;
            if (result.oversized) return result;
            if ((result.status == 307 || result.status == 308) && method != "DELETE") {
                if (url.scheme() == "https" && result.location.scheme() != "https")
                    throw OutputError("WHIP refused a redirect from HTTPS to an insecure endpoint.", true);
                url = result.location;
                continue;
            }
            return result;
        }
        throw OutputError("WHIP exceeded the redirect limit.", true);
    }

    void runWhip() {
        QEventLoop dispatcher;
        QNetworkAccessManager network;
        const QUrl endpoint(QString::fromStdString(config.url));
        QUrl resource, resourceCredentialOrigin = endpoint;
        webrtc::WebRtcClient client;
        auto cleanup = [&] {
            client.prepareForShutdown(); client.shutdown();
            if (!resource.isEmpty()) {
                try { http(network, "DELETE", resource, {}, resourceCredentialOrigin, true); } catch (...) {}
                resource = {};
            }
        };
        try {
            const auto options = http(network, "OPTIONS", endpoint, {}, endpoint);
            if (stopping.load()) return;
            if (options.oversized) throw OutputError("WHIP response exceeded the size limit.", true);
            webrtc::PeerConfig peer;
            peer.enableDataChannel = false; peer.initialVideo = true; peer.initialAudio = media.audioEnabled;
            peer.audioChannels = media.audioChannels;
            peer.audioRed = config.whipAudioRed;
            peer.videoBitrateKbps = media.videoBitrateKbps;
            peer.recoveryHistoryMs = config.whipHistoryMs; peer.playoutDelayMs = config.whipPlayoutMs;
            peer.iceMode = media.iceMode;
            peer.videoWidth = media.width; peer.videoHeight = media.height; peer.videoFps = media.fps;
            peer.iceServers = iceServers(options.links);
            if (peer.iceServers.empty() || (peer.iceMode == webrtc::IceMode::Relay &&
                !hasTurnServer(peer.iceServers) && hasTurnServer(cachedIceServers)))
                peer.iceServers = cachedIceServers;
            const bool discoverTurn = peer.iceMode == webrtc::IceMode::Relay && !hasTurnServer(peer.iceServers);
            peer.allowRelayDiscovery = discoverTurn;
            client.setKeyframeRequestCallback([this](uint64_t) { if (!stopping.load()) requestKeyframe(); });
            if (!client.initialize(peer) || client.createOffer().empty()) throw OutputError("WHIP could not create a WebRTC offer.");
            const auto gatheringStart = Clock::now();
            while (!stopping.load() && !client.iceGatheringComplete()) {
                if (Clock::now() - gatheringStart > std::chrono::seconds(10)) throw OutputError("WHIP ICE gathering timed out.");
                pause(25);
            }
            if (stopping.load()) { cleanup(); return; }
            // libdatachannel supports only multiplexed RTP/RTCP. Advertise the
            // stricter WHIP requirement without altering ordinary VDO offers.
            auto offer = QByteArray::fromStdString(client.localDescriptionWithCandidates());
            offer.replace("a=rtcp-mux\r\n", "a=rtcp-mux\r\na=rtcp-mux-only\r\n");
            const auto answer = http(network, "POST", endpoint, offer, endpoint);
            if (answer.status == 201) resource = answer.location;
            // Some HTTPS reverse proxies return their HTTP-facing scheme in
            // Location. Keep a same-host session on the original secure origin;
            // never follow a downgrade or rewrite another host/service port.
            if (answer.url.scheme() == "https" && resource.scheme() == "http" &&
                resource.host().compare(answer.url.host(), Qt::CaseInsensitive) == 0 &&
                (resource.port(80) == answer.url.port(443) ||
                 (resource.port(80) == 80 && answer.url.port(443) == 443))) {
                resource.setScheme("https");
                resource.setPort(answer.url.port(-1));
            }
            if (answer.status == 201 && (resource.isEmpty() || !allowedHttpUrl(resource) ||
                (answer.url.scheme() == "https" && resource.scheme() != "https"))) {
                // An invalid/insecure Location must not be followed by cleanup.
                resource = {};
                throw OutputError("WHIP did not return a valid secure session location.", true);
            }
            if (answer.oversized) throw OutputError("WHIP response exceeded the size limit.", true);
            if (answer.status == 401 || answer.status == 403) throw OutputError("WHIP authentication failed. Check the endpoint and bearer token.", true);
            if (answer.status == 404) throw OutputError("WHIP endpoint was not found. Check the complete endpoint URL.", true);
            if (answer.status == 400 || answer.status == 422) throw OutputError("WHIP server rejected H.264/Opus negotiation.", true);
            if (answer.networkError == QNetworkReply::SslHandshakeFailedError)
                throw OutputError("WHIP TLS certificate validation failed.", true);
            if (stopping.load()) { cleanup(); return; }
            if (answer.status != 201) throw OutputError("WHIP connection failed. Check the endpoint and network.");
            // Servers may advertise TURN only on the first successful POST.
            // Keep those credentials for a fresh session if direct ICE fails.
            const auto advertisedServers = iceServers(answer.links);
            if (!advertisedServers.empty()) cachedIceServers = advertisedServers;
            if (discoverTurn) {
                // Never apply this answer or send media until a fresh peer has
                // gathered using the endpoint's TURN configuration.
                if (hasTurnServer(cachedIceServers))
                    throw OutputError("WHIP TURN configuration received; establishing a relayed session.");
                throw OutputError("Relay Only requires a TURN server advertised by the WHIP endpoint.", true);
            }
            // A resource on another origin receives no bearer credential. The
            // server can use an opaque signed session URL for that resource.
            if (!answer.contentType.toLower().startsWith("application/sdp") ||
                !client.setRemoteDescription(answer.body.toStdString(), "answer"))
                throw OutputError("WHIP returned an invalid SDP answer.", true);
            const auto connectStart = Clock::now();
            while (!stopping.load() && (!client.hasActiveVideoTrack() || (media.audioEnabled && !client.hasActiveAudioTrack()))) {
                if (client.connectionState() == webrtc::ConnectionState::Failed ||
                    Clock::now() - connectStart > std::chrono::seconds(15)) throw OutputError("WHIP media connection timed out.");
                pause(25);
            }
            clearQueue(); restartRequested.store(false); requestKeyframe();
            if (!stopping.load()) setState(State::Live, "Publishing to " + destinationLabel(config));
            bool haveKeyframe = false;
            auto lastFeedbackCheck = Clock::now(), lastMediaSent = Clock::now(), lastVideoSent = Clock::now();
            while (!stopping.load()) {
                if (Clock::now()-lastVideoSent > std::chrono::seconds(10)) throw OutputError("Video encoder stopped producing frames.");
                const auto state = client.connectionState();
                if (state == webrtc::ConnectionState::Failed || state == webrtc::ConnectionState::Closed || state == webrtc::ConnectionState::Disconnected)
                    throw OutputError("WHIP connection was lost.");
                if (Clock::now() - lastFeedbackCheck >= std::chrono::milliseconds(500)) {
                    lastFeedbackCheck = Clock::now();
                    const auto feedback = client.receiverFeedback();
                    {
                        std::lock_guard lock(mutex);
                        current.receiverReports = feedback.reports;
                        current.videoPlayoutMs = feedback.videoPlayoutMs;
                        current.videoNack = feedback.videoNack; current.videoPli = feedback.videoPli;
                        current.videoRtx = feedback.videoRtx; current.audioRed = feedback.audioRed;
                        current.retransmitted = feedback.retransmitted; current.repairMisses = feedback.repairMisses;
                        current.receiverReportAgeMs = feedback.ageMs;
                        current.receiverReportTimeoutMs = feedback.timeoutMs;
                        current.icePath = webrtc::selectedIcePathName(client.selectedIcePath());
                    }
                    if (feedback.timeoutMs && feedback.ageMs > feedback.timeoutMs &&
                        Clock::now() - lastMediaSent < std::chrono::seconds(3))
                        throw OutputError("WHIP receiver feedback stopped; reconnecting.");
                }
                Packet packet;
                if (!pop(packet)) continue;
                bool sent = false;
                const std::vector<uint8_t> data(packet.data.begin(), packet.data.end());
                if (packet.kind == Packet::Kind::Video) {
                    if (!haveKeyframe && !packet.keyframe) continue;
                    sent = client.sendVideo({data, packet.pts, packet.keyframe});
                    if (sent) lastVideoSent = Clock::now();
                    if (sent && packet.keyframe) haveKeyframe = true;
                } else if (packet.kind == Packet::Kind::Opus) {
                    size_t bytes = 0;
                    sent = client.sendAudio({data, packet.pts, 48000, uint16_t(media.audioChannels), false}, &bytes);
                    if (!bytes) continue;
                }
                if (!sent) throw OutputError("WHIP media send failed.");
                lastMediaSent = Clock::now();
                count(packet);
            }
            cleanup();
        } catch (...) { cleanup(); throw; }
    }

    void runMux(bool allowStartupRefresh) {
        QProcess process;
        bool launched = false;
#ifdef _WIN32
        process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
            args->flags |= CREATE_NO_WINDOW;
        });
#endif
        const auto cleanup = [&] {
            if (process.state() != QProcess::NotRunning) {
                process.closeWriteChannel();
                if (!process.waitForFinished(2500)) {
                    process.kill(); process.waitForFinished(1000);
                }
            }
            if (launched && config.protocol == Protocol::Recording &&
                (process.exitStatus() == QProcess::CrashExit || process.exitCode() != 0))
                setState(State::Error, "Recording muxer exited unexpectedly. The existing file was preserved.");
            std::lock_guard lock(mutex); current.processId = 0;
        };
        try {
            requestKeyframe();
            Packet first;
            std::deque<Packet> initialAudio;
            std::vector<QByteArray> units;
            QByteArray codec;
            const auto keyframeStart = Clock::now();
            while (!stopping.load()) {
                if (Clock::now() - keyframeStart > std::chrono::seconds(10)) throw OutputError("Output did not receive an H.264 keyframe.");
                if (!pop(first)) continue;
                if (first.kind == Packet::Kind::Pcm) {
                    initialAudio.push_back(first);
                    while (initialAudio.size() > 30*std::max<size_t>(1,media.audioTrackNames.size())) initialAudio.pop_front();
                } else if (first.kind == Packet::Kind::Video && first.keyframe) {
                    units = detail::MatroskaStream::nals(std::vector<uint8_t>(first.data.begin(), first.data.end()));
                    codec = detail::MatroskaStream::codecPrivate(units);
                    if (!codec.isEmpty()) break;
                }
            }
            if (codec.isEmpty() || (stopping.load() && config.protocol != Protocol::Recording)) return;
            while (!initialAudio.empty() && initialAudio.front().pts < first.pts - 2000000) initialAudio.pop_front();
            int64_t epoch = first.pts;
            if (!initialAudio.empty()) epoch = std::min(epoch, initialAudio.front().pts);
            QStringList args{"-hide_banner", "-loglevel", "error", "-nostdin", "-probesize", "65536", "-analyzeduration", "100000",
                "-f", "matroska", "-i", "pipe:0", "-map", "0:v:0", "-c:v", "copy"};
            if (media.audioEnabled) args << "-map" << (config.protocol == Protocol::Recording ? "0:a" : "0:a:0") << "-c:a" << "aac" << "-b:a"
                << QString::number(config.aacBitrateKbps) + 'k' << "-ar" << "48000" << "-ac" << QString::number(media.audioChannels);
            else args << "-an";
            args << "-max_interleave_delta" << "100000" << "-flush_packets" << "1" << "-stats_period" << "0.5"
                 << "-progress" << "pipe:1" << "-rw_timeout" << "5000000";
            // Flush short MKV clusters so an abrupt app/writer exit does not
            // discard an entire GOP still buffered inside the muxer. This is
            // not an fsync/power-loss guarantee; the OS still caches disk I/O.
            if (config.protocol == Protocol::Recording) args << "-n" << "-f" << "matroska" << "-cluster_time_limit" << "250";
            else if (config.protocol == Protocol::Srt || config.protocol == Protocol::Udp || config.protocol == Protocol::Rist) args << "-f" << "mpegts" << "-mpegts_flags" << "+resend_headers" << "-muxdelay" << "0" << "-muxpreload" << "0";
            else if (isRtsp(config.protocol)) args << "-f" << "rtsp" << "-rtsp_transport"
                << (config.protocol == Protocol::RtspUdp ? "udp" : "tcp") << "-muxdelay" << "0" << "-pkt_size" << "1200";
            else {
                args << "-f" << "flv" << "-flvflags" << "no_duration_filesize";
                if (QUrl(QString::fromStdString(config.url)).scheme() == "rtmps") args << "-tls_verify" << "1";
            }
            if (config.protocol == Protocol::Rist)
                args << "-rist_profile" << "main" << "-buffer_size" << QString::number(config.latencyMs) << "-pkt_size" << "1316";
            args << QString::fromStdString(destinationUrl(config));
            const auto muxStarted = Clock::now();
            process.start(QString::fromStdString(media.ffmpegPath), args, QIODevice::ReadWrite);
            if (!process.waitForStarted(2000)) throw OutputError("Output FFmpeg could not start. Check the FFmpeg path.", true);
            launched = true;
            { std::lock_guard lock(mutex); current.processId = process.processId(); }
            detail::MatroskaStream mux;
            auto write = [&](const QByteArray &data) {
                if (process.state() == QProcess::NotRunning) throw OutputError("Output connection closed. Check server availability and credentials.");
                if (process.bytesToWrite() + data.size() > qint64(kMaximumQueueBytes)) throw OutputError(
                    config.protocol == Protocol::Recording ? "Recording writer is blocked. Check disk speed and free space."
                    : "Output is blocked or cannot connect. Check server availability, credentials and bandwidth.");
                if (process.write(data) != data.size()) throw OutputError("Output FFmpeg input failed.");
                process.waitForBytesWritten(5);
                // FFmpeg can echo full output URLs on failure. Keep stderr out
                // of application logs and drain it to prevent buffer growth.
                process.readAllStandardError();
            };
            write(mux.header(codec, first.width, first.height, media.fps, media.audioChannels, media.audioEnabled,media.audioTrackNames));
            const int bytesPerAudioFrame = media.audioChannels * int(sizeof(float));
            struct AudioProgress { int64_t end, silenceThrough; Clock::time_point lastReal; };
            std::vector<AudioProgress> audioProgress(std::max<size_t>(1, media.audioTrackNames.size()),
                AudioProgress{epoch, epoch, Clock::now()});
            auto writeAudio = [&](const Packet &audio) {
                write(mux.audio(audio.data, audio.pts - epoch, audio.audioTrack));
                auto &track = audioProgress.at(size_t(audio.audioTrack));
                track.end = std::max(track.end, audio.pts + int64_t(audio.data.size() / bytesPerAudioFrame) * 10000000 / 48000);
                count(audio);
            };
            for (const auto &audio : initialAudio) writeAudio(audio);
            const QByteArray silentAudio(480 * bytesPerAudioFrame, char(0)); // 10 ms at 48 kHz.
            auto fillMissingAudio = [&](int64_t videoPts) {
                if (!media.audioEnabled) return;
                for (size_t index = 0; index < audioProgress.size(); ++index) {
                    auto &track = audioProgress[index];
                    if (Clock::now() - track.lastReal < std::chrono::milliseconds(250)) continue;
                    {
                        std::lock_guard lock(mutex);
                        // A blocked pipe can leave real audio queued. Drain it first.
                        if (std::any_of(queue.begin(), queue.end(), [index](const Packet &p) {
                            return p.kind == Packet::Kind::Pcm && size_t(p.audioTrack) == index;
                        })) continue;
                    }
                    // FFmpeg waits for every declared track. A missing/unplugged
                    // input must not stall video or select a different microphone.
                    // Bound catch-up work, and never advance beyond live video.
                    track.end = std::max(track.end, videoPts - 10000000);
                    while (!stopping.load() && track.end + 100000 <= videoPts) {
                        Packet silence{Packet::Kind::Pcm, silentAudio, track.end};
                        silence.audioTrack = int(index);
                        writeAudio(silence);
                        track.silenceThrough = track.end;
                    }
                }
            };
            write(mux.video(units, first.pts - epoch, true)); count(first);
            auto lastProgress = Clock::now(), lastVideoInput = Clock::now();
            qint64 lastFrame = 0, lastOutputTime = -1;
            bool checkedStartup = false;
            QByteArray progress;
            while (!stopping.load()) {
                // This worker has no Qt event loop. Pump the child's output
                // explicitly, including when the input pipe drains instantly.
                // PCM contributes 100 packets/second per track. Sleeping even
                // 1 ms for every packet throttles a 17-track recording below
                // real time. Pump without waiting; pop() sleeps when idle.
                process.waitForReadyRead(0);
                progress += process.readAllStandardOutput();
                if (progress.size() > 65536) throw OutputError("Output FFmpeg returned excessive progress data.");
                for (qsizetype end; (end = progress.indexOf('\n')) >= 0;) {
                    const auto line = progress.left(end).trimmed(); progress.remove(0, end + 1);
                    bool advanced = false;
                    if (line.startsWith("frame=")) {
                        const auto frame = line.mid(6).toLongLong();
                        advanced = frame > lastFrame; lastFrame = std::max(lastFrame, frame);
                    } else if (line.startsWith("out_time_us=")) {
                        bool valid = false;
                        const auto time = line.mid(12).toLongLong(&valid);
                        advanced = valid && time > lastOutputTime && lastFrame > 0;
                        if (valid) lastOutputTime = std::max(lastOutputTime, time);
                    }
                    if (!checkedStartup && line.startsWith("progress=") && lastFrame > 0 && lastOutputTime >= 0) {
                        checkedStartup = true;
                        const auto ageMs = (webrtc::mediaTime100ns() - epoch - lastOutputTime*10)/10000;
                        const auto startupMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-muxStarted).count();
                        // A blocked SRT handshake can anchor the receiver to old
                        // input even after FFmpeg catches up. Establish a fresh
                        // session once the endpoint is reachable. Limit this to
                        // one refresh, including on deliberately high-latency links.
                        if (config.protocol == Protocol::Srt && allowStartupRefresh &&
                            std::max(ageMs, int64_t(startupMs)) > std::max(1500, config.latencyMs + 750))
                            throw OutputError("SRT connected with stale startup media; refreshing the live session.", false, true);
                    }
                    if (advanced) {
                        lastProgress = Clock::now();
                        setState(State::Live, "Publishing to " + destinationLabel(config));
                    }
                }
                if (Clock::now() - lastProgress > std::chrono::seconds(10)) throw OutputError("Output stopped making progress.");
                if (Clock::now() - lastVideoInput > std::chrono::seconds(10)) throw OutputError("Video encoder stopped producing frames.");
                process.readAllStandardError();
                if (process.state() == QProcess::NotRunning) throw OutputError("Output connection closed. Check server availability and credentials.");
                Packet packet;
                if (!pop(packet)) { process.waitForBytesWritten(5); continue; }
                if (packet.kind == Packet::Kind::Video) {
                    if (packet.width != first.width || packet.height != first.height) throw OutputError("Source size changed; reconnecting output.");
                    units = detail::MatroskaStream::nals(std::vector<uint8_t>(packet.data.begin(), packet.data.end()));
                    const auto nextCodec = detail::MatroskaStream::codecPrivate(units);
                    if (!nextCodec.isEmpty() && nextCodec != codec) throw OutputError("Video configuration changed; reconnecting output.");
                    fillMissingAudio(packet.pts);
                    write(mux.video(units, packet.pts - epoch, packet.keyframe));
                    lastVideoInput = Clock::now();
                } else if (packet.kind == Packet::Kind::Pcm) {
                    auto &track = audioProgress.at(size_t(packet.audioTrack));
                    track.lastReal = Clock::now();
                    // On recovery, do not replay samples already replaced by
                    // silence or create backwards/overlapping audio timestamps.
                    if (packet.pts < track.silenceThrough) {
                        const int64_t trimFrames = std::min<int64_t>(packet.data.size() / bytesPerAudioFrame,
                            ((track.silenceThrough - packet.pts) * 48000 + 9999999) / 10000000);
                        packet.data.remove(0, qsizetype(trimFrames * bytesPerAudioFrame));
                        packet.pts += trimFrames * 10000000 / 48000;
                    }
                    if (!packet.data.isEmpty()) writeAudio(packet);
                    continue;
                }
                else continue;
                count(packet);
            }
            cleanup();
        } catch (...) { cleanup(); throw; }
    }

    void run() {
        if (!mixer::ProcessWorker::inWorker()) { runIsolated(); return; }
        int attempt = 0;
        bool freshRetry = false;
        while (!stopping.load()) {
            // Recording begins at start(). Packets queued while the worker
            // loads can already contain the first IDR and its matching audio.
            if (config.protocol != Protocol::Recording) { clearQueue(); restartRequested.store(false); }
            setState(attempt ? State::Reconnecting : State::Connecting,
                     std::string(attempt ? "Reconnecting to " : "Connecting to ") + destinationLabel(config));
            try {
                if (config.protocol == Protocol::Whip) runWhip(); else runMux(!freshRetry);
            } catch (const OutputError &error) {
                if (stopping.load()) break;
                freshRetry = error.fresh;
                if (error.permanent || config.protocol == Protocol::Recording) {
                    bool alreadyFailed = false;
                    { std::lock_guard lock(mutex); alreadyFailed = current.state == State::Error; }
                    // Preserve a specific muxer/finalization error from cleanup.
                    if (!alreadyFailed) setState(State::Error, config.protocol == Protocol::Recording
                        ? std::string("Recording stopped: ")+error.what() : error.what());
                    clearQueue(); return;
                }
                setState(State::Reconnecting, error.what());
            } catch (...) {
                if (stopping.load()) break;
                if (config.protocol == Protocol::Recording) { setState(State::Error, "Recording failed. Check the destination and available disk space."); clearQueue(); return; }
                freshRetry = false;
                // Library exception messages may contain a destination URL.
                setState(State::Reconnecting, "Output failed; reconnecting with fresh media.");
            }
            if (stopping.load()) break;
            { std::lock_guard lock(mutex); ++current.reconnects; }
            ++attempt; clearQueue();
            if (!pause(freshRetry ? 0 : std::min(attempt, 5) * 1000)) break;
        }
        clearQueue();
        { std::lock_guard lock(mutex); if (current.state != State::Error) { current.state = State::Stopped; current.message = "Output stopped"; } }
    }

    void runIsolated() {
        uint64_t crashes = 0;
        while (!stopping.load()) {
            if (suspended.load()) {
                clearQueue();
                setState(State::Stopped, "Destination stopped");
                std::unique_lock lock(mutex);
                ready.wait(lock, [&]{ return stopping.load() || !suspended.load(); });
                if (stopping.load()) break;
                current.state = State::Connecting;
                current.message = "Connecting to " + destinationLabel(config);
            }
            mixer::ProcessWorker process;
            if (config.protocol != Protocol::Recording) { clearQueue(); restartRequested = false; }
            QJsonObject command{{"op", "start"}, {"protocol", int(config.protocol)}, {"url", QString::fromStdString(config.url)},
                {"bearer", QString::fromStdString(config.bearerToken)}, {"key", QString::fromStdString(config.streamKey)},
                {"streamId", QString::fromStdString(config.streamId)}, {"passphrase", QString::fromStdString(config.passphrase)},
                {"latency", config.latencyMs}, {"aac", config.aacBitrateKbps}, {"width", media.width}, {"height", media.height},
                {"whipPlayout", config.whipPlayoutMs}, {"whipHistory", config.whipHistoryMs}, {"whipRed", config.whipAudioRed}, {"videoBitrate", media.videoBitrateKbps},
                {"fps", media.fps}, {"channels", media.audioChannels}, {"audio", media.audioEnabled},
                {"ice", int(media.iceMode)}, {"ffmpeg", QString::fromStdString(media.ffmpegPath)}};
            QJsonArray trackNames; for (const auto &name : media.audioTrackNames) trackNames.append(QString::fromStdString(name)); command["audioTrackNames"] = trackNames;
            bool started = process.start("output") && process.call(command)["ok"].toBool();
            if (started) {
                if (config.protocol != Protocol::Recording) { clearQueue(); restartRequested = false; }
                requestKeyframe();
            }
            qint64 keyframes = -1;
            auto seen = Clock::now(); qint64 heartbeat = -1;
            bool permanentError = false;
            try {
                while (started && !stopping.load() && !suspended.load() && process.alive()) {
                    const auto state = process.status();
                    if (state.contains("state")) {
                        const auto beat = state["heartbeat"].toInteger();
                        if (beat != heartbeat) { heartbeat = beat; seen = Clock::now(); }
                        if (Clock::now()-seen > std::chrono::seconds(10)) break;
                        if (keyframes != state["keyframes"].toInteger()) { keyframes = state["keyframes"].toInteger(); requestKeyframe(); }
                        std::lock_guard lock(mutex);
                        current.state = State(state["state"].toInt()); current.message = state["message"].toString().toStdString();
                        current.reconnects = crashes+state["reconnects"].toInteger(); current.videoPackets = state["videoPackets"].toInteger();
                        current.audioPackets = state["audioPackets"].toInteger(); current.videoBytes = state["videoBytes"].toInteger();
                        current.audioBytes = state["audioBytes"].toInteger(); current.processId = state["processId"].toInteger();
                        current.receiverReportAgeMs = state["rrAge"].toInteger(); current.receiverReportTimeoutMs = state["rrTimeout"].toInteger();
                        current.receiverReports = state["rrCount"].toInteger(); current.icePath = state["icePath"].toString().toStdString();
                        current.videoPlayoutMs = state["videoPlayout"].toInt();
                        current.videoNack = state["videoNack"].toBool(); current.videoPli = state["videoPli"].toBool();
                        current.videoRtx = state["videoRtx"].toBool(); current.audioRed = state["audioRed"].toBool();
                        current.retransmitted = state["retransmitted"].toInteger(); current.repairMisses = state["repairMisses"].toInteger();
                        if (current.state == State::Error) { permanentError = true; break; }
                    }
                    Packet packet; if (!pop(packet, 10)) continue;
                    QJsonArray packets; QByteArray bytes;
                    do {
                        packets.append(QJsonObject{{"kind", int(packet.kind)}, {"pts", qint64(packet.pts)}, {"width", packet.width},
                            {"height", packet.height}, {"keyframe", packet.keyframe}, {"offset", bytes.size()}, {"size", packet.data.size()}, {"audioTrack",packet.audioTrack}});
                        bytes.append(packet.data);
                    } while (packets.size() < 64 && bytes.size() < 512*1024 && pop(packet, 0));
                    const auto result = process.call({{"op", "packets"}, {"packets", packets}}, bytes.constData(), bytes.size());
                    if (!result["ok"].toBool() && !process.alive()) break;
                }
            } catch (...) { /* A full queue restarts this destination only. */ }
            const auto final = process.stop();
            if (suspended.load() && !stopping.load()) continue;
            if (final.contains("state") && final["state"].toInt() == int(State::Error)) {
                setState(State::Error, final["message"].toString().toStdString()); permanentError = true;
            }
            if (permanentError) {
                clearQueue();
                if (!paired) return;
                // An explicitly rejected destination must not spin or restart
                // its sibling. Park only this writer until Retry or Stop.
                std::unique_lock lock(mutex);
                ready.wait(lock, [&]{return stopping.load() || retryFailed;});
                if (stopping.load()) return;
                retryFailed=false;
                ++crashes;
                current.state=State::Connecting;
                current.message="Retrying " + destinationLabel(config);
                continue;
            }
            if (stopping.load()) {
                if (config.protocol == Protocol::Recording && !final["ok"].toBool())
                    setState(State::Error, "Recording could not finish. The existing file was preserved.");
                else setState(State::Stopped, "Output stopped");
                break;
            }
            if (config.protocol == Protocol::Recording) {
                // Never reopen/truncate the same recording after an unexpected exit.
                { std::lock_guard lock(mutex); if (current.state != State::Error) {
                    current.state = State::Error; current.message = "Recording worker stopped. The existing file was preserved; start a new recording.";
                } }
                clearQueue(); return;
            }
            ++crashes; setState(State::Reconnecting, "Output worker stopped; reconnecting with fresh media.");
            if (!pause(int(std::min<uint64_t>(crashes, 5))*1000)) break;
        }
        clearQueue();
    }
};

Session::Session(Config config, MediaConfig media, std::function<void()> requestKeyframe)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(media), std::move(requestKeyframe))) {
    if (!impl_->config.secondUrl.empty()) {
        Config second;
        second.protocol = Protocol::Rtmp;
        second.url = impl_->config.secondUrl;
        second.streamKey = impl_->config.secondKey;
        second.aacBitrateKbps = impl_->config.aacBitrateKbps;
        // A forced IDR can restart a vendor process. Each muxer waits for
        // the next regular keyframe instead of interrupting the other feed.
        impl_->requestKeyframe = [] {};
        second_ = std::make_unique<Session>(std::move(second), impl_->media, [] {});
        impl_->paired = second_->impl_->paired = true;
    }
}
Session::~Session() { stop(); }
bool Session::start() {
    if (impl_->media.audioTrackNames.size() > 17 || (impl_->config.protocol != Protocol::Recording && impl_->media.audioTrackNames.size() > 1)) {
        impl_->setState(State::Error,"Separate audio tracks are limited to 16 recording sources."); return false;
    }
    const auto error = validateConfig(impl_->config);
    if (!error.empty()) { impl_->setState(State::Error, error); return false; }
    if (impl_->config.protocol == Protocol::VdoNinja) return false;
    if (usesPcmInput() && !QFileInfo::exists(QString::fromStdString(impl_->media.ffmpegPath))) {
        impl_->setState(State::Error, "Output FFmpeg is unavailable."); return false;
    }
    {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->stopping.load()) return true;
        impl_->queue.clear(); impl_->queuedBytes=0;
        impl_->finishing=false; impl_->retryFailed=false;
        impl_->restartRequested=false; impl_->suspended=false;
        impl_->stopping=false;
    }
    if (second_ && !second_->start()) {
        impl_->stopping = true;
        impl_->setState(State::Error,"Second destination could not start.");
        return false;
    }
    impl_->setState(State::Connecting, "Connecting to " + destinationLabel(impl_->config));
    impl_->worker = std::thread([this] { impl_->run(); });
    return true;
}
void Session::stop() {
    bool timedOut = false;
    {
        std::unique_lock lock(impl_->mutex);
        // A file has two queues, one in the app and one in the isolated
        // writer. Let both consume their final batch before closing FFmpeg.
        // Network outputs retain immediate cancellation on disconnect.
        if (impl_->config.protocol == Protocol::Recording && !impl_->stopping.load()) {
            impl_->finishing = true;
            timedOut = !impl_->ready.wait_for(lock, std::chrono::milliseconds(750), [&] {
                return impl_->queue.empty() || impl_->current.state == State::Error;
            });
        }
        impl_->stopping.store(true);
    }
    impl_->ready.notify_all();
    if (second_) second_->stop();
    if (impl_->worker.joinable()) impl_->worker.join();
    if (timedOut && status().state != State::Error)
        impl_->setState(State::Error, "Recording writer timed out while saving the final packets. Check the end of the file.");
}
bool Session::wantsVideo() const {
    if (second_ && second_->wantsVideo()) return true;
    std::lock_guard lock(impl_->mutex);
    return !impl_->suspended.load() && !impl_->stopping.load() && impl_->current.state != State::Error;
}
bool Session::wantsAudio() const { return impl_->media.audioEnabled && wantsVideo(); }
bool Session::usesPcmInput() const { return impl_->config.protocol == Protocol::Recording || impl_->config.protocol == Protocol::Rtmp || impl_->config.protocol == Protocol::Srt || impl_->config.protocol == Protocol::Udp || impl_->config.protocol == Protocol::Rist || isRtsp(impl_->config.protocol); }
bool Session::sendVideo(const webrtc::EncodedVideoPacket &packet, int width, int height) {
    Packet frame{Packet::Kind::Video, QByteArray(reinterpret_cast<const char *>(packet.data.data()), packet.data.size()),
                        packet.pts, width, height, packet.isKeyframe};
    const bool copied = second_ && second_->impl_->push(frame);
    return impl_->push(std::move(frame)) || copied;
}
bool Session::sendOpus(const webrtc::EncodedAudioPacket &packet) {
    if (usesPcmInput() || packet.pcm) return false;
    return impl_->push({Packet::Kind::Opus, QByteArray(reinterpret_cast<const char *>(packet.data.data()), packet.data.size()), packet.pts});
}
bool Session::sendPcm(const std::vector<float> &stereo48k, int64_t pts, int track) {
    if (!usesPcmInput() || !impl_->media.audioEnabled) return false;
    if (track < 0 || size_t(track) >= std::max<size_t>(1,impl_->media.audioTrackNames.size())) return false;
    QByteArray bytes;
    if (impl_->media.audioChannels == 1 && mixer::ProcessWorker::inWorker()) {
        std::vector<float> mono(stereo48k.size() / 2);
        for (size_t i = 0; i < mono.size(); ++i) mono[i] = (stereo48k[i * 2] + stereo48k[i * 2 + 1]) * 0.5f;
        bytes = QByteArray(reinterpret_cast<const char *>(mono.data()), mono.size() * sizeof(float));
    } else bytes = QByteArray(reinterpret_cast<const char *>(stereo48k.data()), stereo48k.size() * sizeof(float));
    Packet chunk{Packet::Kind::Pcm, std::move(bytes), pts,0,0,false,track};
    const bool copied = second_ && second_->impl_->push(chunk);
    return impl_->push(std::move(chunk)) || copied;
}
bool Session::setDestinationEnabled(int index, bool enabled) {
    if (!second_ || index < 0 || index > 1 || impl_->stopping.load()) return false;
    auto &dest = index ? *second_->impl_ : *impl_;
    auto &other = index ? *impl_ : *second_->impl_;
    {
        std::scoped_lock lock(dest.mutex,other.mutex);
        if (!enabled && (other.suspended.load() || other.current.state==State::Error)) return false;
        if (dest.current.state==State::Error) {
            if (!enabled || dest.retryFailed) return false;
            dest.retryFailed=true;
        } else {
            dest.suspended.store(!enabled);
        }
    }
    dest.ready.notify_all();
    return true;
}
Status Session::status() const {
    std::lock_guard lock(impl_->mutex);
    auto status = impl_->current; status.queuedBytes = impl_->queuedBytes;
    if (second_) {
        const auto second = second_->status();
        const auto add = [&](const Impl &dest, const Status &s) {
            status.destinations.push_back({destinationLabel(dest.config), s.message, s.state, !dest.suspended.load(),
                                           s.reconnects, s.videoPackets, s.audioPackets});
        };
        add(*impl_, status);
        add(*second_->impl_, second);
        status.videoPackets += second.videoPackets; status.audioPackets += second.audioPackets;
        status.videoBytes += second.videoBytes; status.audioBytes += second.audioBytes;
        status.queuedBytes += second.queuedBytes; status.reconnects += second.reconnects;
        int live = 0, failed = 0;
        for (const auto &d : status.destinations) {
            live += d.state == State::Live;
            failed += d.state == State::Error || !d.enabled;
        }
        status.state = live ? State::Live : failed==2 ? State::Error :
            status.reconnects ? State::Reconnecting : State::Connecting;
        status.message = std::to_string(live) + "/2 destinations live";
        for (const auto &d : status.destinations)
            if (d.state != State::Live) status.message += " | " + d.label + " " + d.message;
    }
    return status;
}
} // namespace versus::output
