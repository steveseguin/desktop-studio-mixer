#pragma once
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <memory>
class QWidget;
class QImage;

namespace versus::mixer {
// UI thread entry points. The comparison worker owns its samples and never
// references the mixer, a camera or any live output.
class EncoderCheck {
public:
    ~EncoderCheck();
    bool start(QSize size, int fps, int bitrate);
    void cancel();
    QJsonObject state(QSize size, int fps, int bitrate) const;
    QString dialog(QWidget *parent, QSize size, int fps, int bitrate, QString &recording, QImage *snapshot=nullptr);
private:
    struct Run;
    std::shared_ptr<Run> run_;
};
}
