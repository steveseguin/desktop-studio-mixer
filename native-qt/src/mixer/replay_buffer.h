#pragma once
#include <QByteArray>
#include <QSize>
#include <QString>
#include <deque>
#include <mutex>
#include <vector>

namespace versus::mixer {
// One encoder generation per buffer. No raw video frames or disk writes while armed.
class ReplayBuffer {
    struct Sample {
        qint64 pts;
        bool video, key;
        QByteArray data;
    };
    mutable std::mutex mutex_;
    std::deque<Sample> samples_;
    qsizetype bytes_=0;
    qint64 latest_=0;
    const QSize size_;
    const int fps_,seconds_;
    void append(Sample sample);
public:
    ReplayBuffer(QSize size,int fps,int seconds):size_(size),fps_(fps),seconds_(seconds){}
    void picture(const std::vector<uint8_t>& bytes,qint64 pts,bool key);
    void sound(const std::vector<float>& pcm,qint64 pts);
    int seconds() const;
    QString save(const QString &path, qint64 end) const;
    qint64 endTime() const;
};
}
