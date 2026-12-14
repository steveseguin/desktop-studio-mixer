#pragma once
#include <QByteArray>
#include <QMap>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QVector>

class QWidget;

namespace versus::mixer {
struct LayoutBox {
    int slot = 0;
    double z = 0;
    QRectF rect;
    QRectF crop;
    bool fill = true;
};
struct ImportedLayout {
    QString name;
    QVector<LayoutBox> boxes;
};
struct LayoutImport {
    QVector<ImportedLayout> scenes;
    QMap<int, QString> sources; // Zero-based slot to source ID. Empty ID creates an editable title.
    QString error;
    int skippedEmpty = 0;
};
struct LayoutSource {
    QString id, name;
    bool suggest;
};
LayoutImport parseLayouts(QByteArray data, QSize canvas);
LayoutImport chooseLayouts(QWidget *parent, QSize canvas, const QVector<LayoutSource> &sources,
                           int availableScenes, int availableSources);
}
