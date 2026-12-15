#pragma once
#include <QImage>
#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "versus/output/output_session.h"

namespace versus::mixer {
class ReplayBuffer;
// Independent recording session. The render/audio callbacks never wait for an
// encoder, disk, or muxer. Video backlog is bounded to the newest complete frame.
class ProgramRecorder {
public:
    ~ProgramRecorder();
    bool start(const QString &path, int width, int height, int fps, const QStringList &extraAudioTracks = {},
               QString mode="auto", std::shared_ptr<ReplayBuffer> memoryOnly={});
    void tap(std::shared_ptr<ReplayBuffer> replay) { replay_.store(std::move(replay)); }
    QString encoder() const { std::lock_guard lock(mutex_);return encoder_; }
    void stop();
    void requestStop();
    void clearResult();
    bool busy() const { return busy_; }
    void submit(const QImage &image, int64_t timestamp);
    void audio(const std::vector<float> &samples, int64_t timestamp, int track = 0);
    bool active() const { return running_; }
    bool saved() const { return saved_; }
    QString status() const;
    QString path() const { std::lock_guard lock(mutex_); return path_; }
    static constexpr int64_t diskReserve = 128LL*1024*1024;
    static int videoRate(int width,int height,int fps) { return int64_t(width)*height >= 1920*1080 && fps>30 ? 24000 : 12000; }
    static int diskRate(int width,int height,int fps,int extraTracks=0);
    static int64_t freeBytes(const QString &path);
    int64_t availableBytes() const { return availableBytes_; }
    uint64_t dropped() const { return dropped_; }
    uint64_t startupReplaced() const { return startupReplaced_; }
    int64_t durationMs() const { return durationMs_; }
    uint64_t repeated() const { return repeated_; }
private:
    std::atomic<bool> running_{false}, busy_{false}, saved_{false};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<uint64_t> startupReplaced_{0};
    std::atomic<int64_t> durationMs_{0};
    std::atomic<uint64_t> repeated_{0};
    std::atomic<int64_t> availableBytes_{-1};
    std::atomic<std::shared_ptr<output::Session>> session_;
    std::atomic<std::shared_ptr<ReplayBuffer>> replay_;
    QString encoder_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool waitingForFirstFrame_ = true; // mutex_
    QImage pending_;
    int64_t timestamp_ = 0;
    QString status_;
    QString path_;
    std::thread worker_;
};
}
