#pragma once

#include "versus/ui/studio_preferences.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QHeaderView>
#include <QTableWidget>
#include <QSignalBlocker>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QVBoxLayout>

namespace versus::mixer::rundown {
constexpr int maxItems = 128;
inline QString timeLabel(int seconds) {
    return QString("%1:%2:%3").arg(seconds/3600).arg(seconds/60%60,2,10,QChar('0')).arg(seconds%60,2,10,QChar('0'));
}

inline bool valid(const QJsonArray &items, const QSet<QString> &ids) {
    if (items.size()>maxItems) return false;
    for (const auto &entry:items) {
        const auto item=entry.toObject();
        const auto seconds=item["seconds"].toInt(-1);
        if (item.size()!=3 || !ids.contains(item["scene"].toString()) ||
            !item["title"].isString() || item["title"].toString().trimmed().isEmpty() ||
            item["title"].toString().size()>100 || seconds<1 || seconds>86400) return false;
    }
    return true;
}

// All edits are local until Save. The same scene can recur throughout the show.
inline bool edit(QWidget *parent, const QList<QPair<QString,QString>> &choices, QJsonArray &items, QImage *snapshot) {
    using ui::studioText;
    QDialog dialog(parent);
    dialog.setWindowTitle(studioText("Show rundown"));
    auto *layout=new QVBoxLayout(&dialog);
    auto *heading=new QLabel;
    heading->setStyleSheet("font-size:18px;font-weight:600");
    layout->addWidget(heading);
    auto *hint=new QLabel(studioText("Plan the order and length of each segment. Stage a scene in Preview, then Take when ready. The clock never switches scenes."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *list=new QTableWidget(0,4);
    list->setHorizontalHeaderLabels({studioText("Start"),studioText("Segment"),studioText("Scene"),studioText("Length")});
    list->verticalHeader()->hide();
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    for (int column:{0,3}) list->horizontalHeader()->setSectionResizeMode(column,QHeaderView::ResizeToContents);
    list->setAccessibleName(studioText("Segments in show order"));
    layout->addWidget(list,1);
    auto *actions=new QHBoxLayout;
    layout->addLayout(actions);
    auto action=[&](const char *name) {
        auto *b=new QPushButton(studioText(name));
        b->setAutoDefault(false);
        actions->addWidget(b);
        return b;
    };
    auto *add=action("Add segment");
    auto *up=action("Move up");
    auto *down=action("Move down");
    auto *remove=action("Remove");
    auto *form=new QFormLayout;
    layout->addLayout(form);
    auto *title=new QLineEdit;
    title->setMaxLength(100);
    auto *scene=new QComboBox;
    scene->setMinimumContentsLength(15);
    scene->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    for (const auto &[id,name]:choices) scene->addItem(name,id);
    auto *duration=new QSpinBox;
    duration->setRange(1,86400);
    duration->setSuffix(studioText(" s"));
    form->addRow(studioText("Segment"),title);
    form->addRow(studioText("Scene"),scene);
    form->addRow(studioText("Planned length"),duration);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    const auto refresh=[&] {
        int total=0;
        bool valid=true;
        list->setRowCount(int(items.size()));
        for (int i=0;i<items.size();++i) {
            const auto item=items[i].toObject();
            const auto seconds=item["seconds"].toInt();
            if (item["title"].toString().trimmed().isEmpty()) valid=false;
            const auto name=scene->itemText(scene->findData(item["scene"].toString()));
            const QStringList cells{timeLabel(total),item["title"].toString(),name,timeLabel(seconds)};
            for (int column=0;column<4;++column) {
                if (!list->item(i,column)) list->setItem(i,column,new QTableWidgetItem);
                list->item(i,column)->setText(cells[column]);
            }
            total+=seconds;
        }
        heading->setText(studioText("Show rundown · %1 planned").arg(timeLabel(total)));
        buttons->button(QDialogButtonBox::Save)->setEnabled(valid);
        add->setEnabled(!choices.empty() && items.size()<maxItems);
    };
    const auto select=[&](int index) {
        const bool ok=index>=0 && index<items.size();
        up->setEnabled(ok && index>0);
        down->setEnabled(ok && index+1<items.size());
        remove->setEnabled(ok);title->setEnabled(ok);scene->setEnabled(ok);duration->setEnabled(ok);
        const QSignalBlocker t(title),s(scene),d(duration);
        const auto item=ok ? items[index].toObject() : QJsonObject{};
        title->setText(item["title"].toString());
        scene->setCurrentIndex(ok ? scene->findData(item["scene"].toString()) : 0);
        duration->setValue(item["seconds"].toInt(60));
    };
    const auto rebuild=[&](int index) {
        const QSignalBlocker block(list);
        refresh(); list->setCurrentCell(index,0); select(index);
    };
    const auto update=[&] {
        const int row=list->currentRow();
        if (row<0 || row>=items.size()) return;
        items[row]=QJsonObject{{"scene",scene->currentData().toString()},{"title",title->text()},{"seconds",duration->value()}};
        refresh();
    };
    QObject::connect(title,&QLineEdit::textEdited,&dialog,update);
    QObject::connect(scene,&QComboBox::currentIndexChanged,&dialog,update);
    QObject::connect(duration,&QSpinBox::valueChanged,&dialog,update);
    QObject::connect(list,&QTableWidget::currentCellChanged,&dialog,select);
    QObject::connect(add,&QPushButton::clicked,&dialog,[&] {
        const auto &choice=choices[std::min(int(items.size()),int(choices.size())-1)];
        items.append(QJsonObject{{"scene",choice.first},{"title",choice.second.isEmpty()?studioText("Segment"):choice.second.left(100)},{"seconds",60}});
        rebuild(int(items.size())-1);title->setFocus();title->selectAll();
    });
    const auto move=[&](int offset) {
        const int row=list->currentRow();
        if (row<0 || row+offset<0 || row+offset>=items.size()) return;
        const auto entry=items.takeAt(row);
        items.insert(row+offset,entry);rebuild(row+offset);
    };
    QObject::connect(up,&QPushButton::clicked,&dialog,[&]{move(-1);});
    QObject::connect(down,&QPushButton::clicked,&dialog,[&]{move(1);});
    QObject::connect(remove,&QPushButton::clicked,&dialog,[&] {
        const int row=list->currentRow();
        if (row<0) return;
        items.removeAt(row);rebuild(std::min(row,int(items.size())-1));
    });
    rebuild(items.isEmpty()?-1:0);
    dialog.resize(640,460);
    if (snapshot) { *snapshot=dialog.grab().toImage(); return false; }
    return dialog.exec()==QDialog::Accepted;
}
} // namespace versus::mixer::rundown
