#pragma once
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringList>

namespace versus::mixer {
// A show owns its recording journal, just as it owns its autosave lock. Write
// before starting a writer; only retire a path after finalization or export.
class RecordingRecovery {
    QString journal_;
    QString last_, previousLast_;
    QStringList pending_;
    bool save() const {
        QSaveFile file(journal_);
        if (!file.open(QIODevice::WriteOnly)) return false;
        const auto bytes=QJsonDocument(QJsonObject{{"version",1},{"last",last_},{"previous",previousLast_},{"pending",QJsonArray::fromStringList(pending_)}}).toJson();
        return file.write(bytes)==bytes.size() && file.commit();
    }
public:
    void load(const QString &show) {
        journal_=show+".recordings.json";last_.clear();previousLast_.clear();pending_.clear();
        QFile file(journal_);if (!file.open(QIODevice::ReadOnly) || file.size()>1024*1024) return;
        const auto data=QJsonDocument::fromJson(file.readAll()).object();
        if (data["version"].toInt()!=1) return;
        const auto last=data["last"].toString();
        if (QFileInfo(last).isAbsolute()) last_=last;
        // A crash can occur after journaling but before the writer has
        // created its first usable cluster. Keep the earlier take reachable.
        const QFileInfo fallback(data["previous"].toString());
        if (fallback.isAbsolute() && fallback.isFile() && fallback.size()>0 &&
            (!QFileInfo(last_).isFile() || QFileInfo(last_).size()==0))
            last_=fallback.absoluteFilePath();
        for (const auto &value:data["pending"].toArray()) {
            const QFileInfo info(value.toString());
            if (info.isAbsolute() && info.isFile() && info.size()>0 && info.suffix().compare("mkv",Qt::CaseInsensitive)==0)
                pending_.append(info.absoluteFilePath());
        }
        pending_.removeDuplicates();
    }
    bool begin(const QStringList &paths) {
        const auto previous=pending_;const auto last=last_;
        for (const auto &path:paths) pending_.append(QFileInfo(path).absoluteFilePath());
        pending_.removeDuplicates();last_=QFileInfo(paths.first()).absoluteFilePath();
        previousLast_=last;
        if (save()) return true;
        previousLast_.clear();pending_=previous;last_=last;return false;
    }
    void writersStopped(const QStringList &paths, QStringList completed) {
        // A failed start may never create a file. Offer recovery only for
        // partial recordings with actual data and keep the last usable take.
        for (const auto &path : paths) {
            const QFileInfo file(path);
            if (file.isFile() && file.size() > 0) continue;
            if (path == last_) last_ = previousLast_;
            if (!completed.contains(path)) completed.append(path);
        }
        previousLast_.clear();
        finished(completed);
    }
    void finished(const QStringList &paths) {
        const auto count = pending_.size();
        for (const auto &path : paths) {
            const QFileInfo file(path);
            pending_.removeIf([&](const QString &entry) {
                return entry == file.absoluteFilePath() || QFileInfo(entry) == file;
            });
        }
        // Exporting an unrelated file must not create or rewrite the journal.
        if (pending_.size() != count) save();
    }
    QStringList pending() const {return pending_;}
    QString lastPath() const {return last_;}
};
}
