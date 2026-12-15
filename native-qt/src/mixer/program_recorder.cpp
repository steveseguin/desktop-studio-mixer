#include "versus/mixer/program_recorder.h"
#include "replay_buffer.h"
#include "versus/mixer/image_trace.h"
#include "versus/video/video_encoder.h"
#include "versus/video/window_capture.h"
#include "versus/video/frame_waiter.h"
#include "versus/app/encoder_recovery_policy.h"
#include "versus/media_defaults.h"
#include <QFileInfo>
#include <QDir>
#include <windows.h>
#include <objbase.h>

namespace versus::mixer {
ProgramRecorder::~ProgramRecorder() { stop(); }
QString ProgramRecorder::status() const {
    if (auto session = session_.load()) {
        const auto state = session->status();
        if (state.state == output::State::Error) return QString::fromStdString(state.message);
    }
    std::lock_guard lock(mutex_); return status_;
}
bool ProgramRecorder::start(const QString &path, int width, int height, int fps, const QStringList &extraAudioTracks,
                            QString mode,std::shared_ptr<ReplayBuffer> memoryOnly) {
    if (busy_) return false;
    if (worker_.joinable()) worker_.join();
    saved_ = false;
    output::Config config; config.protocol = output::Protocol::Recording; config.url = path.toStdString();
    config.aacBitrateKbps = defaults::RecordingAacBitrateKbps;
    const auto error = memoryOnly ? std::string() : output::validateConfig(config);
    { std::lock_guard lock(mutex_);
      if (!error.empty()) { status_ = QString::fromStdString(error); return false; }
      status_ = "Starting recording..."; path_ = path; pending_ = {}; encoder_.clear();
      waitingForFirstFrame_ = true; }
    tap(memoryOnly);
    remainingSeconds_ = -1;
    dropped_ = 0; repeated_ = 0; startupReplaced_ = 0; durationMs_ = 0;
    running_ = true; busy_ = true;
    worker_ = std::thread([this, config, width, height, fps, path,extraAudioTracks,mode,memoryOnly] {
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto setStatus = [this](const QString &text) { std::lock_guard lock(mutex_); status_ = text; };
        video::VideoEncoder encoder;
        video::EncoderConfig settings; settings.width = width; settings.height = height; settings.frameRate = fps;
        // Keep the inherited recording bitrate floor; scale for 60 fps and
        // portrait as well as landscape canvases instead of trading quality
        // for a lower CPU reading.
        settings.bitrate = width*height >= 1920*1080 && fps > 30 ? 24000 : 12000;
        settings.minBitrate = settings.bitrate; settings.maxBitrate = settings.bitrate;
        settings.gopSize = fps*2;
        if(mode!="auto") {
            settings.explicitEncoderSelection=true;
            settings.preferredHardware=mode=="qsv"?video::HardwareEncoder::QuickSync:
                mode=="amf"?video::HardwareEncoder::AMF:mode=="nvenc"?video::HardwareEncoder::NVENC:video::HardwareEncoder::None;
        }
        if (!encoder.initialize(settings)) {
            setStatus("Recording encoder could not start."); running_ = false;
        } else {
            { std::lock_guard lock(mutex_); encoder_=QString::fromStdString(encoder.activeEncoderName()); }
            output::MediaConfig media; media.width = width; media.height = height; media.fps = fps;
            media.audioTrackNames.push_back("Program");
            for (const auto &name : extraAudioTracks) media.audioTrackNames.push_back(name.toStdString());
            media.ffmpegPath = video::VideoEncoder::resolveFfmpegPath("");
            // Recording has one fresh encoder and no late joiners. A second
            // request from the asynchronously starting muxer would restart
            // external QSV/NVENC after the first pictures have already arrived.
            auto session = std::make_shared<output::Session>(config, media, [] {});
            if (!memoryOnly && !session->start()) { setStatus(QString::fromStdString(session->status().message)); running_ = false; }
            else {
                if(!memoryOnly)session_.store(session);
                encoder.requestKeyframe();
                setStatus(memoryOnly ? "Buffering" : "Recording: "+QFileInfo(path).fileName());
                auto diskCheck = std::chrono::steady_clock::now();
                auto lastEncoded = diskCheck;
                bool wroteVideo = false;
                using Clock = std::chrono::steady_clock;
                const auto interval = app::outputFrameInterval(fps);
                int64_t firstOutput = 0, lastInput = 0, lastOutput = 0;
                const auto deliver = [&](video::EncodedPacket &packet) {
                    lastEncoded = Clock::now();
                    lastOutput = packet.sourceTimestamp;
                    webrtc::EncodedVideoPacket out;
                    out.data = std::move(packet.data);
                    out.pts = lastOutput;
                    out.isKeyframe = packet.isKeyframe;
                    if (auto buffer = replay_.load()) buffer->picture(out.data, out.pts, out.isKeyframe);
                    if (!memoryOnly && !session->sendVideo(out, width, height)) { ++dropped_; return; }
                    if (!wroteVideo) firstOutput = lastOutput;
                    wroteVideo = true;
                    durationMs_ = (lastOutput - firstOutput + 10000000 / fps + 5000) / 10000;
                };
                // Allow normal render jitter before the first recording slot.
                // Keep the file clock independent of source/UI stalls, just as
                // the publishing pacer does. Repeats are exposed separately.
                const auto renderGrace = interval / 2;
                auto nextFrame = Clock::now();
                video::detail::FrameWaiter frameWaiter;
                QImage image;
                video::CapturedFrame frame;
                bool failed = false;
                while (running_) {
                    if (image.isNull()) {
                        std::unique_lock lock(mutex_);
                        wake_.wait_for(lock, std::chrono::milliseconds(250), [this] { return !running_ || !pending_.isNull(); });
                        if (!running_) break;
                        if (!pending_.isNull()) nextFrame = Clock::time_point(std::chrono::duration_cast<Clock::duration>(
                            std::chrono::nanoseconds(timestamp_ * 100))) + renderGrace;
                    }
                    frameWaiter.waitUntil(nextFrame);
                    {
                        std::unique_lock lock(mutex_);
                        // At 60 fps a readback can finish just after the 8 ms
                        // render grace. Wait only for a missing picture, bounded
                        // by this slot so a stall cannot shift the file clock.
                        if (fps == 60 && !image.isNull() && pending_.isNull()) {
                            wake_.wait_until(lock, nextFrame + interval / 4,
                                [this] { return !running_ || !pending_.isNull(); });
                        }
                        if (!running_) break;
                        if (!pending_.isNull()) {
                            waitingForFirstFrame_ = false;
                            image = std::move(pending_); pending_ = {};
                        } else if (!image.isNull()) ++repeated_;
                    }
                    // Timestamp the recording slot, not an earlier render tick:
                    // a newly arrived picture must not be backdated by the grace.
                    const auto timestamp = app::outputFrameTimestamp100ns(nextFrame);
                    detail::ImageTrace::instance().record("record-write", image);
                    if (session->status().state == output::State::Error) { setStatus(QString::fromStdString(session->status().message)); failed = true; running_ = false; break; }
                    if (!memoryOnly && std::chrono::steady_clock::now()-diskCheck > std::chrono::seconds(2)) {
                        diskCheck = std::chrono::steady_clock::now();
                        // Query the actual destination directory. QStorageInfo
                        // can resolve a UNC submount to its share's parent volume
                        // and miss a full/quota-limited recording destination.
                        auto directory = QDir::toNativeSeparators(QFileInfo(path).absolutePath());
                        if (!directory.endsWith('\\')) directory += '\\';
                        ULARGE_INTEGER available{};
                        const bool haveSpace = GetDiskFreeSpaceExW(directory.toStdWString().c_str(), &available, nullptr, nullptr);
                        remainingSeconds_ = haveSpace ? int64_t(available.QuadPart > 128*1024*1024 ? (available.QuadPart-128*1024*1024)*8/(uint64_t(settings.bitrate+256*media.audioTrackNames.size())*1000) : 0) : -1;
                        if (haveSpace && available.QuadPart < 128*1024*1024) {
                            setStatus("Recording stopped: less than 128 MB disk space remains."); failed = true; running_ = false; break;
                        }
                    }
                    if (image.isNull()) continue;
                    frame.width = image.width(); frame.height = image.height();
                    frame.stride = image.bytesPerLine(); frame.timestamp = timestamp; frame.opaque = !image.hasAlphaChannel();
                    lastInput = timestamp;
                    video::EncodedPacket packet;
                    if (encoder.encodeView(frame, {image.constBits(), size_t(image.sizeInBytes())}, packet)) {
                        deliver(packet);
                    } else if (std::chrono::steady_clock::now()-lastEncoded > std::chrono::seconds(10)) {
                        setStatus("Recording stopped: video encoder stopped producing frames."); failed = true; running_ = false;
                    }
                    nextFrame = app::outputFrameDeadlineAfterEncode(nextFrame, Clock::now(), interval);
                }
                session_.store({});
                // Some hardware encoders return an earlier submission on each
                // call. Advance their pipeline with the last captured picture.
                // Only write packets belonging to real pre-stop submissions.
                const auto deadline = Clock::now() + std::chrono::milliseconds(250);
                for (int i = 0; !memoryOnly && !failed && lastOutput < lastInput && i < 16 &&
                     Clock::now() < deadline && session->wantsVideo(); ++i) {
                    frame.timestamp += interval.count() / 100;
                    video::EncodedPacket packet;
                    if (!encoder.encodeView(frame, {image.constBits(), size_t(image.sizeInBytes())}, packet)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(3));
                        continue;
                    }
                    if (packet.sourceTimestamp > lastInput) break;
                    if (packet.sourceTimestamp > lastOutput) deliver(packet);
                }
                session->stop();
                running_ = false;
                if (session->status().state == output::State::Error) setStatus(QString::fromStdString(session->status().message));
                else if (!wroteVideo) setStatus("Recording stopped before any video was captured.");
                else if (!failed && !memoryOnly) {
                    saved_ = true;
                    setStatus("Recording saved: "+QFileInfo(path).fileName());
                }
            }
            encoder.shutdown();
        }
        if (SUCCEEDED(apartment)) CoUninitialize();
        tap({});busy_ = false;
    });
    return true;
}
void ProgramRecorder::clearResult() {
    // Called on the UI thread only when moving to a different show.
    if (busy_) return;
    stop();
    std::lock_guard lock(mutex_);
    saved_ = false;
    status_.clear();
    path_.clear();
    encoder_.clear();
    remainingSeconds_ = -1;
    dropped_ = 0;
    repeated_ = 0;
    startupReplaced_ = 0;
    durationMs_ = 0;
}
void ProgramRecorder::requestStop() {
    if (running_.exchange(false)) { std::lock_guard lock(mutex_); status_ = "Finalizing recording..."; }
    wake_.notify_all();
}
void ProgramRecorder::stop() {
    requestStop();
    if (worker_.joinable()) worker_.join();
    std::lock_guard lock(mutex_); pending_ = {};
    if (status_.startsWith("Recording:")) status_ = "Recording saved.";
}
void ProgramRecorder::submit(const QImage &image, int64_t timestamp) {
    if (!running_) return;
    {
        std::lock_guard lock(mutex_);
        if (!running_) return;
        if (!pending_.isNull()) {
            ++dropped_;
            if (waitingForFirstFrame_) ++startupReplaced_;
        }
        pending_ = image; timestamp_ = timestamp;
    }
    wake_.notify_one();
}
void ProgramRecorder::audio(const std::vector<float> &samples, int64_t timestamp, int track) {
    if(track==0 && running_)if(auto buffer=replay_.load())buffer->sound(samples,timestamp);
    if (auto session = session_.load(); running_ && session && session->wantsAudio()) session->sendPcm(samples, timestamp,track);
}
}
