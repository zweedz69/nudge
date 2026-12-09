#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

struct Reminder {
    // Also the ntfy sequence id, which is what lets a scheduled one be cancelled.
    QString id;
    QString text;
    QDateTime when;
    // The user has checked it off.
    bool done = false;
    // ntfy holds a scheduled notification for it.
    bool sent = false;
    // It was the fallback server that took it, so that is where to cancel it.
    bool fallback = false;
    // The user removed it, and ntfy still has to be told to cancel.
    bool removed = false;
    // The desktop notification for it has been shown on this computer.
    bool notified = false;
    // Why the last attempt to reach ntfy failed, in the server's or Qt's words.
    QString error;

    QJsonObject toJson() const;
    static Reminder fromJson(const QJsonObject &object);
};

// The reminders on disk, in one JSON file. The window and `nudge sync` from
// the systemd timer both change it, so every change is a read, edit and atomic
// write under a lock file, and nobody keeps a copy to write back later.
class Store {
public:
    explicit Store(const QString &path);

    QString path() const { return m_path; }
    QList<Reminder> load() const;
    // False when the file couldn't be locked or written; nothing changed then.
    bool update(const std::function<void(QList<Reminder> &)> &edit);

private:
    QString m_path;
};
