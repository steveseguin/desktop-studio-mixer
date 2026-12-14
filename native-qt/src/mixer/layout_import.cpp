#include "layout_import.h"
#include "versus/ui/studio_preferences.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSize>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>

namespace versus::mixer {
using ui::studioText;
namespace {
constexpr int maxBytes = 2 * 1024 * 1024;

QJsonDocument decodeLayout(QByteArray data) {
    data = data.trimmed();
    if (data.startsWith("\xef\xbb\xbf")) data.remove(0,3);
    if (!data.startsWith('[') && !data.startsWith('{')) {
        if (data.startsWith("https://") || data.startsWith("http://") || data.startsWith('?')) {
            const QUrlQuery query(QUrl::fromEncoded(data));
            data = query.queryItemValue("layout", QUrl::FullyEncoded).toUtf8();
        }
        data = QByteArray::fromPercentEncoding(data).trimmed();
        if (!data.startsWith('[') && !data.startsWith('{')) {
            data.replace('-', '+').replace('_', '/');
            data.replace("\n","").replace("\r","");
            const auto decoded = QByteArray::fromBase64Encoding(data, QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded) return {};
            data = decoded.decoded;
        }
    }
    return QJsonDocument::fromJson(data);
}

bool readBox(const QJsonObject &item, int index, QSizeF reference, LayoutBox &box) {
    // mixer.html uses percentages, or absolute pixels with a trailing p.
    const auto number = [&](const char *key, double fallback) {
        const auto value = item.value(key);
        if (value.isUndefined()) return fallback;
        bool ok = false;
        const auto n = value.toVariant().toDouble(&ok);
        return ok && !value.isBool() && std::isfinite(n) ? n : NAN;
    };
    const bool pixels = item.contains("wp") || item.contains("hp");
    const double x = pixels ? number("xp",0)/reference.width() : number("x",0)/100;
    const double y = pixels ? number("yp",0)/reference.height() : number("y",0)/100;
    const double w = pixels ? number("wp",0)/reference.width() : number("w",0)/100;
    const double h = pixels ? number("hp",0)/reference.height() : number("h",0)/100;
    const double slot = number("slot",index);
    box.z = number("z",number("zIndex",0));
    if (!(slot >= 0 && slot <= 9999 && slot == std::floor(slot) && std::isfinite(box.z) &&
          w > 0 && h > 0 && w <= 10 && h <= 10 && x < 1 && y < 1 && x+w > 0 && y+h > 0)) return false;
    box.slot = int(slot);
    box.fill = item.value("cover").toBool(item.value("c").toBool(true));

    // Web crop values clip the displayed box in reference pixels. Keep the
    // visible bounds and matching native source crop, including off-canvas edges.
    const auto left = number("cropLeft",0), right = number("cropRight",0);
    const auto top = number("cropTop",0), bottom = number("cropBottom",0);
    if (!(left >= 0 && right >= 0 && top >= 0 && bottom >= 0)) return false;
    const QRectF visible = QRectF(x,y,w,h).adjusted(left/reference.width(), top/reference.height(),
                                                   -right/reference.width(), -bottom/reference.height());
    if (visible.isEmpty()) return false;
    box.rect = visible.intersected(QRectF(0,0,1,1));
    box.crop = QRectF((box.rect.x()-x)/w, (box.rect.y()-y)/h, box.rect.width()/w, box.rect.height()/h);
    return box.rect.width() >= .01 && box.rect.height() >= .01 && box.crop.width() >= .01 &&
           box.crop.height() >= .01 && box.crop.x() <= .95 && box.crop.y() <= .95;
}

QIcon thumbnail(const ImportedLayout &scene, QSize canvas) {
    const auto size = canvas.scaled(108,68,Qt::KeepAspectRatio);
    QPixmap image(size);
    image.fill(QColor("#080f17"));
    QPainter painter(&image);
    for (const auto &box : scene.boxes) {
        const auto &r = box.rect;
        const QRectF rect(r.x()*size.width(), r.y()*size.height(), r.width()*size.width(), r.height()*size.height());
        painter.setPen(QColor("#080f17"));
        painter.setBrush(QColor::fromHsv((192+box.slot*67)%360,150,215));
        painter.drawRect(rect);
        if (rect.width() > 15 && rect.height() > 14)
            painter.drawText(rect,Qt::AlignCenter,QString::number(box.slot+1));
    }
    painter.end();
    return QIcon(image);
}
} // namespace

LayoutImport parseLayouts(QByteArray data, QSize canvas) {
    const auto fail = [](const QString &error) { LayoutImport r; r.error=error; return r; };
    if (data.size() > maxBytes) return fail("Choose a layout smaller than 2 MB.");
    const auto doc = decodeLayout(std::move(data));
    if (doc.isNull()) return fail("Paste a layout URL or JSON, or choose a mixer export file.");
    const auto root = doc.object();
    const auto settings = root.value("settings").toObject();
    const auto height = settings.value("pixelDensity").toVariant().toDouble();
    const auto aspect = settings.value("aspectRatio").toVariant().toDouble();
    const auto baseHeight = height > 0 ? height : canvas.height();
    const QSizeF reference(baseHeight*(aspect > 0 ? aspect : double(canvas.width())/canvas.height()), baseHeight);
    const bool studio = root.value("app") == "vdo.ninja.studio";
    QJsonArray layouts, names;
    if (studio) {
        if (root.value("version").toInt() != 1) return fail("Unsupported Live Studio template version.");
        layouts = root.value("scenes").toArray();
    } else if (root.contains("layouts")) {
        layouts = root.value("layouts").toArray();
        names = root.value("obsScenes").toArray();
    } else if (doc.isArray()) {
        layouts.append(doc.array());
    } else {
        // Combined exports use stream IDs as keys and "" for unassigned boxes.
        // Ignore the identities. Only local source choices can populate slots.
        QJsonArray boxes;
        for (auto it=root.begin(); it!=root.end(); ++it) {
            if (it.key().isEmpty() && it.value().isArray()) {
                for (const auto &box : it.value().toArray()) boxes.append(box);
            } else boxes.append(it.value());
        }
        layouts.append(boxes);
    }
    if (layouts.isEmpty() || layouts.size() > 256) return fail("Choose an export with 1 to 256 layouts.");
    LayoutImport result;
    QSet<int> distinctSlots;
    for (int n=0; n<layouts.size(); ++n) {
        const auto record = layouts.at(n).toObject();
        const auto boxes = studio ? record.value("layout").toArray() : layouts.at(n).toArray();
        // Live Studio can save an empty scene even after Auto is turned off,
        // for example when a preset was chosen before guests joined.
        if (studio && (record.value("auto").toBool() || (record.value("layout").isArray() && boxes.isEmpty()))) {
            ++result.skippedEmpty;
            continue;
        }
        ImportedLayout scene;
        scene.name = (studio ? record.value("name") : names.at(n)).toString().simplified().left(240);
        if (scene.name.isEmpty()) scene.name = QString("Layout %1").arg(n+1);
        QSet<int> used;
        for (int i=0; i<boxes.size(); ++i) {
            if (boxes.at(i).isNull()) continue; // Sparse arrays still reserve the slot number.
            LayoutBox box;
            if (!readBox(boxes.at(i).toObject(),i,reference,box))
                return fail(QString("Check the position, size and crop of box %1 in layout %2.").arg(i+1).arg(n+1));
            scene.boxes.append(box);
            if (scene.boxes.size()>32) return fail("Each layout can contain up to 32 sources.");
        }
        if (scene.boxes.isEmpty()) return fail(QString("Layout %1 has no video boxes.").arg(n+1));
        // The editor allows multiple unassigned (zero) slots. Keep all boxes
        // while reserving explicit numbers before filling the gaps.
        QSet<int> reserved;
        for (const auto &box : scene.boxes) reserved.insert(box.slot);
        for (auto &box : scene.boxes) {
            if (used.contains(box.slot)) {
                int spare = 0;
                while (reserved.contains(spare)) ++spare;
                reserved.insert(spare);
                box.slot = spare;
            }
            used.insert(box.slot);
            distinctSlots.insert(box.slot);
        }
        if (distinctSlots.size()>256) return fail("Choose a smaller export with at most 256 distinct slots.");
        std::stable_sort(scene.boxes.begin(),scene.boxes.end(),[](const auto &a,const auto &b){ return a.z < b.z; });
        result.scenes.append(scene);
    }
    if (result.scenes.isEmpty()) return fail("Add guests or samples to a fixed layout in Live Studio before exporting.");
    return result;
}

LayoutImport chooseLayouts(QWidget *parent, QSize canvas, const QVector<LayoutSource> &sources,
                           int availableScenes, int availableSources) {
    QDialog dialog(parent);
    dialog.setWindowTitle(studioText("Import VDO.Ninja layouts"));
    auto *root = new QVBoxLayout(&dialog);
    auto *intro = new QLabel(&dialog);
    intro->setWordWrap(true);
    root->addWidget(intro);
    auto *input = new QPlainTextEdit(&dialog);
    input->setObjectName("layoutInput");
    input->setAccessibleName(studioText("Layout URL, JSON or Base64"));
    input->setPlaceholderText(input->accessibleName());
    input->setLineWrapMode(QPlainTextEdit::NoWrap);
    root->addWidget(input);
    auto *file = new QPushButton(studioText("Choose JSON file..."),&dialog);
    root->addWidget(file);
    auto *review = new QWidget(&dialog);
    auto *columns = new QHBoxLayout(review);
    columns->setContentsMargins(0,0,0,0);
    auto *list = new QListWidget(review);
    list->setObjectName("layoutChoices");
    list->setAccessibleName(studioText("Scenes to import"));
    list->setIconSize(QSize(108,68));
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setTextElideMode(Qt::ElideRight);
    columns->addWidget(list,1);
    auto *scroll = new QScrollArea(review);
    scroll->setWidgetResizable(true);
    columns->addWidget(scroll,1);
    root->addWidget(review,1);
    review->hide();
    auto *note = new QLabel(studioText("Only layout geometry and scene names are imported. Links, media, effects and audio settings stay out of the show."),&dialog);
    note->setWordWrap(true);
    root->addWidget(note);
    auto *feedback = new QLabel(&dialog);
    feedback->setWordWrap(true);
    feedback->setTextFormat(Qt::PlainText);
    root->addWidget(feedback);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel,&dialog);
    auto *next = buttons->addButton(studioText("Preview layouts"),QDialogButtonBox::ActionRole);
    next->setObjectName("previewLayouts");
    auto *back = buttons->addButton(studioText("Back"),QDialogButtonBox::ActionRole);
    auto *apply = buttons->addButton(studioText("Import scenes"),QDialogButtonBox::AcceptRole);
    apply->setObjectName("applyLayouts");
    root->addWidget(buttons);
    LayoutImport parsed, selected;
    QMap<int,QComboBox *> mapping;
    const auto page = [&](bool showReview) {
        input->setVisible(!showReview);
        file->setVisible(!showReview);
        next->setVisible(!showReview);
        back->setVisible(showReview);
        apply->setVisible(showReview);
        review->setVisible(showReview);
        feedback->clear();
        intro->setText(showReview ? studioText("Check the scenes to add. Match each numbered slot to a source, or use Edit source later to replace a placeholder.")
                                  : studioText("Choose a Mixer session or Live Studio template, or paste a layout below."));
        dialog.resize(showReview ? QSize(740,500) : QSize(550,315));
    };
    const auto update = [&] {
        selected = {};
        for (int n=0; n<list->count(); ++n) {
            if (list->item(n)->checkState()!=Qt::Checked) continue;
            const auto &scene = parsed.scenes.at(n);
            selected.scenes.append(scene);
            QSet<QString> used;
            for (const auto &box : scene.boxes) {
                const auto id = mapping.value(box.slot)->currentData().toString();
                if (!id.isEmpty() && used.contains(id)) selected.error = studioText("Choose a different source for each slot in the same scene.");
                selected.sources.insert(box.slot,id);
                used.insert(id);
            }
        }
        int placeholders = 0;
        for (auto it=mapping.begin(); it!=mapping.end(); ++it) {
            it.value()->setEnabled(selected.sources.contains(it.key()));
            if (it.value()->isEnabled() && it.value()->currentIndex()==0) ++placeholders;
        }
        if (selected.scenes.isEmpty()) selected.error=studioText("Select at least one scene.");
        else if (selected.scenes.size()>availableScenes) selected.error=studioText("Space for %1 more scenes. Select fewer scenes.").arg(availableScenes);
        else if (placeholders>availableSources) selected.error=studioText("Too many placeholders. Assign existing sources or select fewer scenes.");
        apply->setEnabled(selected.error.isEmpty());
        auto summary = studioText("%1 selected  /  %2 new placeholders  /  Current output stays unchanged").arg(selected.scenes.size()).arg(placeholders);
        if (parsed.skippedEmpty) summary += studioText("\nSkipped %1 empty or automatic scenes.").arg(parsed.skippedEmpty);
        feedback->setText(selected.error.isEmpty() ? summary : selected.error);
    };
    const auto preview = [&](QByteArray contents) {
        parsed = parseLayouts(std::move(contents),canvas);
        if (!parsed.error.isEmpty()) { feedback->setText(studioText(parsed.error.toUtf8().constData())); return; }
        const QSignalBlocker block(list);
        list->clear();
        mapping.clear();
        for (const auto &scene : parsed.scenes) {
            auto *row = new QListWidgetItem(thumbnail(scene,canvas),scene.name,list);
            row->setSizeHint(QSize(0,76));
            row->setToolTip(scene.name.toHtmlEscaped());
            row->setCheckState(Qt::Checked);
            for (const auto &box : scene.boxes) mapping.insert(box.slot,nullptr);
        }
        auto *panel = new QWidget;
        auto *form = new QFormLayout(panel);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        QVector<int> suggestions;
        for (int n=0; n<sources.size(); ++n) if (sources.at(n).suggest) suggestions.append(n+1);
        for (auto it=mapping.begin(); it!=mapping.end(); ++it) {
            auto *combo = new QComboBox(panel);
            it.value() = combo;
            combo->setObjectName(QString("layoutSlot_%1").arg(it.key()+1));
            combo->setAccessibleName(studioText("Slot %1").arg(it.key()+1));
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->addItem(studioText("New placeholder"),QString());
            for (const auto &source : sources) combo->addItem(source.name,source.id);
            combo->setCurrentIndex(suggestions.value(it.key(),0));
            form->addRow(combo->accessibleName(),combo);
            QObject::connect(combo,&QComboBox::currentIndexChanged,&dialog,update);
        }
        scroll->setWidget(panel);
        page(true);
        update();
        list->setFocus();
    };
    QObject::connect(list,&QListWidget::itemChanged,&dialog,update);
    QObject::connect(back,&QPushButton::clicked,&dialog,[&]{ page(false); input->setFocus(); });
    QObject::connect(file,&QPushButton::clicked,&dialog,[&] {
        const auto path = QFileDialog::getOpenFileName(&dialog,studioText("Choose a layout export"),{},"JSON (*.json);;All files (*)");
        if (path.isEmpty()) return;
        QFile source(path);
        if (!source.open(QIODevice::ReadOnly)) { feedback->setText(source.errorString()); return; }
        preview(source.read(maxBytes+1));
    });
    QObject::connect(next,&QPushButton::clicked,&dialog,[&]{ preview(input->toPlainText().toUtf8()); });
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(apply,&QPushButton::clicked,&dialog,&QDialog::accept);
    page(false);
    return dialog.exec()==QDialog::Accepted ? selected : LayoutImport{};
}
} // namespace versus::mixer
