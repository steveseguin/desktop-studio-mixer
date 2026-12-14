#pragma once
#include <QSize>
#include <QString>
class QWidget;
namespace versus::mixer {
// Returns the explicitly accepted output mode, or an empty string.
QString checkEncoders(QWidget *parent, QSize size, int fps, int bitrate, QString &recording);
}
