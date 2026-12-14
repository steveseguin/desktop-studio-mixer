#pragma once

#include "versus/media_defaults.h"

#include "versus/webrtc/webrtc_client.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace versus::output {

enum class Protocol { VdoNinja, Whip, Srt, Rtmp, Recording, Rtsp, RtspUdp, Udp, Rist };
const char *protocolName(Protocol protocol);
Protocol parseProtocol(const std::string &name);
inline bool isRtsp(Protocol protocol) { return protocol == Protocol::Rtsp || protocol == Protocol::RtspUdp; }

struct Config {
    Protocol protocol = Protocol::VdoNinja;
    std::string url;
    std::string bearerToken;
    std::string streamKey;
    std::string streamId;
    std::string passphrase;
    int latencyMs = 200;
    int aacBitrateKbps = defaults::AudioBitrateKbps;
    int whipHistoryMs = 1500;
    int whipPlayoutMs = 500;
    bool whipAudioRed = true;
    // Session-only, compatible RTMP destinations share the video encoder.
    std::string secondUrl, secondKey;
};

// Errors and destination labels never include URL paths, query strings or keys.
std::string validateConfig(const Config &config);
std::string destinationLabel(const Config &config);
std::string destinationUrl(const Config &config);

struct MediaConfig {
    int width = defaults::VideoWidth, height = defaults::VideoHeight, fps = defaults::VideoFps;
    int videoBitrateKbps = defaults::VideoBitrateKbps;
    int audioChannels = 2;
    bool audioEnabled = true;
    std::vector<std::string> audioTrackNames; // Recording only; track 0 is Program.
    webrtc::IceMode iceMode = webrtc::IceMode::All;
    std::string ffmpegPath;
};

enum class State { Stopped, Connecting, Live, Reconnecting, Error };
struct DestinationStatus {
    std::string label, message;
    State state;
    bool enabled;
    uint64_t reconnects, videoPackets, audioPackets;
};
struct Status {
    std::vector<DestinationStatus> destinations;
    State state = State::Stopped;
    std::string message;
    uint64_t reconnects = 0, videoPackets = 0, audioPackets = 0;
    uint64_t videoBytes = 0, audioBytes = 0, queuedBytes = 0;
    int64_t processId = 0;
    int64_t receiverReportAgeMs = -1, receiverReportTimeoutMs = 0;
    uint64_t receiverReports = 0;
    std::string icePath;
    int videoPlayoutMs = 0;
    bool videoNack = false, videoPli = false, videoRtx = false, audioRed = false;
    uint64_t retransmitted = 0, repairMisses = 0;
};

// Each destination owns a worker and bounded queue. A pair shares immutable
// packet bytes but has independent transport, muxer and retry state.
class Session {
  public:
    Session(Config config, MediaConfig media, std::function<void()> requestKeyframe);
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;
    bool start();
    void stop();
    bool wantsVideo() const;
    bool wantsAudio() const;
    bool usesPcmInput() const;
    bool sendVideo(const webrtc::EncodedVideoPacket &packet, int width, int height);
    bool sendOpus(const webrtc::EncodedAudioPacket &packet);
    bool sendPcm(const std::vector<float> &stereo48k, int64_t pts, int track = 0);
    Status status() const;
    bool setDestinationEnabled(int index, bool enabled);
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::unique_ptr<Session> second_;
};
} // namespace versus::output
