#include "store.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>

QJsonObject Reminder::toJson() const {
    QJsonObject object{{"id", id}, {"text", text}, {"when", when.toUTC().toString(Qt::ISODate)}};
    if (done)
        object["done"] = true;
    if (sent)
        object["sent"] = true;
    if (fallback)
        object["fallback"] = true;
    if (removed)
        object["removed"] = true;
    if (notified)
        object["notified"] = true;
    if (!error.isEmpty())
        object["error"] = error;
    return object;
}

Reminder Reminder::fromJson(const QJsonObject &object) {
    Reminder reminder;
    reminder.id = object.value("id").toString();
    reminder.text = object.value("text").toString();
    reminder.when = QDateTime::fromString(object.value("when").toString(), Qt::ISODate).toLocalTime();
    reminder.done = object.value("done").toBool();
    reminder.sent = object.value("sent").toBool();
    reminder.fallback = object.value("fallback").toBool();
    reminder.removed = object.value("removed").toBool();
    reminder.notified = object.value("notified").toBool();
    reminder.error = object.value("error").toString();
    return reminder;
}

Store::Store(const QString &path) : m_path(path) {}

QList<Reminder> Store::load() const {
    QList<Reminder> reminders;
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly))
        return reminders;
    const QJsonArray array = QJsonDocument::fromJson(file.readAll()).object().value("reminders").toArray();
    for (const QJsonValue &value : array) {
        const Reminder reminder = Reminder::fromJson(value.toObject());
        // The id becomes part of a URL and the name of a systemd unit, so a
        // file edited by hand, or by something else, can't put anything
        // there but the plain names Nudge itself makes.
        static const QRegularExpression plainId("^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$");
        if (plainId.match(reminder.id).hasMatch() && reminder.when.isValid())
            reminders << reminder;
    }
    return reminders;
}

bool Store::update(const std::function<void(QList<Reminder> &)> &edit) {
    if (!QDir().mkpath(QFileInfo(m_path).absolutePath()))
        return false;
    QLockFile lock(m_path + ".lock");
    if (!lock.tryLock(5000))
        return false;

    QList<Reminder> reminders = load();
    edit(reminders);

    QJsonArray array;
    for (const Reminder &reminder : reminders)
        array << reminder.toJson();
    QSaveFile file(m_path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    // What someone wants reminding of is theirs alone to read.
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    file.write(QJsonDocument(QJsonObject{{"reminders", array}}).toJson());
    return file.commit();
}
