#include "backend.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <memory>

#include "timeparser.h"

namespace {

// A reminder is handed over a little before the server's limit, so a clock
// that differs slightly from the server's doesn't get it refused.
const qint64 limitMargin = 300;
// ntfy refuses a delay under ten seconds; anything that close goes out now.
const qint64 shortestDelay = 15;

// What went wrong, in the server's words when it gave any.
QString failure(QNetworkReply *reply, const QByteArray &body) {
    const QString said = QJsonDocument::fromJson(body).object().value("error").toString();
    if (!said.isEmpty())
        return said;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString reason = reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString();
    if (status)
        return QString("HTTP %1 %2").arg(status).arg(reason).trimmed();
    return reply->errorString();
}

int statusOf(QNetworkReply *reply) { return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(); }

bool wanted(const Reminder &reminder) { return !reminder.done && !reminder.removed; }

QString newId() {
    static const char letters[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    QString id = "nudge-";
    for (int i = 0; i < 12; ++i)
        id += QLatin1Char(letters[QRandomGenerator::global()->bounded(int(sizeof letters - 1))]);
    return id;
}

} // namespace

Backend::Backend(const QString &dataDirectory, const QString &configDirectory, QObject *parent)
    : QObject(parent),
      m_store((dataDirectory.isEmpty()
                   ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/nudge"
                   : dataDirectory)
              + "/reminders.json"),
      m_configFile((configDirectory.isEmpty()
                        ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/nudge"
                        : configDirectory)
                   + "/config.json") {
    loadSettings();
    m_items = m_store.load();

    // `nudge add` in a terminal and `nudge sync` from the timer change the
    // file under an open window. A save replaces the file, which drops it
    // from the watcher, so the folder is watched and the file added back.
    const QString folder = QFileInfo(m_store.path()).absolutePath();
    QDir().mkpath(folder);
    m_watcher.addPath(folder);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &Backend::reload);

    m_wake.setSingleShot(true);
    connect(&m_wake, &QTimer::timeout, this, [this] {
        // A reminder came due, or came within the server's range.
        emit remindersChanged();
        sync(false);
        arm();
    });
    arm();
}

void Backend::loadSettings() {
    QFile file(m_configFile);
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonObject config = QJsonDocument::fromJson(file.readAll()).object();
    m_server = config.value("server").toString();
    m_topic = config.value("topic").toString();
    m_token = config.value("token").toString();
    m_local = config.value("local").toBool(true);
    // For a server whose message-delay-limit isn't the default three days.
    if (const double hours = config.value("delay_limit_hours").toDouble(); hours > 0)
        m_delayLimit = qint64(hours * 3600);
}

void Backend::reload() {
    const QList<Reminder> items = m_store.load();
    auto same = [](const Reminder &a, const Reminder &b) { return a.toJson() == b.toJson(); };
    if (std::equal(items.begin(), items.end(), m_items.begin(), m_items.end(), same))
        return;
    m_items = items;
    emit remindersChanged();
    arm();
}

bool Backend::change(const std::function<void(QList<Reminder> &)> &edit) {
    if (!m_store.update(edit)) {
        setNotice("saveFailed", m_store.path());
        return false;
    }
    reload();
    return true;
}

// One timer to the next moment something changes by itself, rather than a
// poll: a reminder coming due, or coming close enough to hand to ntfy.
void Backend::arm() {
    const QDateTime now = QDateTime::currentDateTime();
    QDateTime next;
    auto consider = [&](const QDateTime &moment) {
        if (moment > now && (!next.isValid() || moment < next))
            next = moment;
    };
    for (const Reminder &reminder : m_items) {
        if (reminder.removed || reminder.done)
            continue;
        consider(reminder.when);
        if (!reminder.sent && reminder.error.isEmpty())
            consider(reminder.when.addSecs(-(m_delayLimit - limitMargin)));
    }
    if (!next.isValid()) {
        m_wake.stop();
        return;
    }
    // A QTimer can't wait longer than about 24 days; waking early only re-arms.
    m_wake.start(int(std::clamp<qint64>(now.msecsTo(next) + 500, 1000, 24 * 3600 * 1000)));
}

QVariantList Backend::reminders() const {
    const QDateTime now = QDateTime::currentDateTime();
    QList<Reminder> shown;
    for (const Reminder &reminder : m_items)
        if (!reminder.removed)
            shown << reminder;
    // What's coming first, soonest on top; what's done after, latest on top.
    std::stable_sort(shown.begin(), shown.end(), [](const Reminder &a, const Reminder &b) {
        if (a.done != b.done)
            return !a.done;
        return a.done ? a.when > b.when : a.when < b.when;
    });

    QVariantList list;
    for (const Reminder &reminder : shown) {
        const bool due = reminder.when <= now;
        const bool ntfy = configured();
        const QString status = reminder.done                                        ? "done"
                               : ntfy && !reminder.sent && !reminder.error.isEmpty() ? "error"
                               : due                                                 ? "due"
                               : silent()                                            ? "unconfigured"
                               : ntfy && reminder.sent                               ? (local() ? "both" : "scheduled")
                               : ntfy                                                ? (local() ? "localWaiting" : "waiting")
                                                                                     : "local";
        list << QVariantMap{{"id", reminder.id},
                            {"text", reminder.text},
                            {"when", double(reminder.when.toMSecsSinceEpoch())},
                            {"done", reminder.done},
                            {"due", due},
                            {"status", status},
                            {"error", reminder.error}};
    }
    return list;
}

double Backend::parseWhen(const QString &text) const {
    const QDateTime when = TimeParser::parse(text, QDateTime::currentDateTime(), TimeParser::systemDayFirst());
    return when.isValid() ? double(when.toMSecsSinceEpoch()) : 0;
}

QString Backend::add(const QString &text, const QString &when) {
    const QDateTime moment = TimeParser::parse(when, QDateTime::currentDateTime(), TimeParser::systemDayFirst());
    if (text.trimmed().isEmpty() || !moment.isValid())
        return {};
    Reminder reminder;
    reminder.id = newId();
    reminder.text = text.simplified();
    reminder.when = moment;
    if (!change([&](QList<Reminder> &reminders) { reminders << reminder; }))
        return {};
    sync(false);
    return reminder.id;
}

void Backend::setDone(const QString &id, bool done) {
    change([&](QList<Reminder> &reminders) {
        for (Reminder &reminder : reminders)
            if (reminder.id == id) {
                reminder.done = done;
                reminder.error.clear();
            }
    });
    if (done)
        disarm(id);
    sync(false);
}

void Backend::remove(const QString &id) {
    change([&](QList<Reminder> &reminders) {
        for (Reminder &reminder : reminders)
            if (reminder.id == id) {
                // Kept, hidden, until ntfy has been told to cancel it.
                reminder.removed = true;
                reminder.error.clear();
            }
    });
    disarm(id);
    sync(false);
}

void Backend::setNotice(const QString &kind, const QString &detail) {
    m_noticeKind = kind;
    m_noticeDetail = detail;
    emit noticeChanged();
}

void Backend::dismissNotice() { setNotice({}); }

QString Backend::saveSettings(const QString &server, const QString &topic, const QString &token, bool local) {
    QString address = server.trimmed();
    while (address.endsWith('/'))
        address.chop(1);
    // With no topic there is no ntfy, and the server isn't looked at.
    if (!topic.trimmed().isEmpty()) {
        const QUrl url(address, QUrl::StrictMode);
        if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "http") || url.host().isEmpty())
            return "server";
        static const QRegularExpression topicName("^[-_A-Za-z0-9]{1,64}$");
        if (!topicName.match(topic.trimmed()).hasMatch())
            return "topic";
    }

    QFile existing(m_configFile);
    QJsonObject config;
    if (existing.open(QIODevice::ReadOnly))
        config = QJsonDocument::fromJson(existing.readAll()).object();
    config["server"] = address;
    config["topic"] = topic.trimmed();
    config["token"] = token.trimmed();
    config["local"] = local;
    QDir().mkpath(QFileInfo(m_configFile).absolutePath());
    QSaveFile file(m_configFile);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return "write";
    // The access token is a secret, so unlike any other file the app saves,
    // this one is readable by its owner only.
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    file.write(QJsonDocument(config).toJson());
    if (!file.commit())
        return "write";

    const bool moved = address != m_server || topic.trimmed() != m_topic;
    if (moved && configured()) {
        // What the old topic still holds would fire there as well: ask it to
        // cancel, as well as that can be done on the way out, and schedule
        // everything again at the new one.
        const QDateTime now = QDateTime::currentDateTime();
        for (const Reminder &reminder : m_items)
            if (reminder.sent && reminder.when > now) {
                QNetworkReply *reply = m_network.deleteResource(request("/" + m_topic + "/" + reminder.id));
                connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
            }
    }
    m_server = address;
    m_topic = topic.trimmed();
    m_token = token.trimmed();
    if (m_local && !local)
        for (const Reminder &reminder : m_items)
            disarm(reminder.id);
    m_local = local;
    emit settingsChanged();
    if (moved) {
        const QDateTime now = QDateTime::currentDateTime();
        change([&](QList<Reminder> &reminders) {
            for (Reminder &reminder : reminders)
                if (reminder.when > now)
                    reminder.sent = false;
        });
    }
    emit remindersChanged();
    sync(true);
    return {};
}

QNetworkRequest Backend::request(const QString &path) const {
    QNetworkRequest request(QUrl(m_server + path));
    request.setTransferTimeout(15000);
    request.setHeader(QNetworkRequest::UserAgentHeader, "nudge");
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    if (!m_token.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
    return request;
}

void Backend::sync(bool retryFailed) {
    const QDateTime now = QDateTime::currentDateTime();
    notifyDue();
    armLocal();

    // A removed reminder ntfy never held, or has already delivered, is gone.
    auto finishedWith = [&](const Reminder &reminder) {
        return reminder.removed && (!reminder.sent || reminder.when <= now) && !m_inFlight.contains(reminder.id);
    };
    if (std::any_of(m_items.begin(), m_items.end(), finishedWith))
        change([&](QList<Reminder> &reminders) { reminders.removeIf(finishedWith); });

    if (configured()) {
        const QList<Reminder> items = m_items;
        for (const Reminder &reminder : items) {
            if (m_inFlight.contains(reminder.id) || (!retryFailed && !reminder.error.isEmpty()))
                continue;
            if (reminder.sent && !wanted(reminder) && reminder.when > now)
                cancel(reminder);
            else if (!reminder.sent && wanted(reminder) && now.secsTo(reminder.when) <= m_delayLimit - limitMargin)
                publish(reminder);
        }
    }
    arm();
    if (!busy())
        emit idle();
}

void Backend::publish(const Reminder &reminder) {
    QJsonObject message{{"topic", m_topic},
                        {"title", tr("Reminder")},
                        {"message", reminder.text},
                        {"tags", QJsonArray{"alarm_clock"}},
                        {"sequence_id", reminder.id}};
    if (QDateTime::currentDateTime().secsTo(reminder.when) >= shortestDelay)
        message["delay"] = QString::number(reminder.when.toSecsSinceEpoch());

    m_inFlight << reminder.id;
    auto hold = m_holdsAppOpen ? std::make_shared<QEventLoopLocker>() : nullptr;
    QNetworkReply *reply = m_network.post(request("/"), QJsonDocument(message).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, hold, id = reminder.id] {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        const bool accepted = reply->error() == QNetworkReply::NoError;
        const QString problem = accepted ? QString() : failure(reply, body);
        change([&](QList<Reminder> &reminders) {
            for (Reminder &item : reminders)
                if (item.id == id) {
                    item.sent = accepted;
                    item.error = problem;
                }
        });
        finished(id);
    });
}

void Backend::cancel(const Reminder &reminder) {
    m_inFlight << reminder.id;
    auto hold = m_holdsAppOpen ? std::make_shared<QEventLoopLocker>() : nullptr;
    QNetworkReply *reply = m_network.deleteResource(request("/" + m_topic + "/" + reminder.id));
    connect(reply, &QNetworkReply::finished, this, [this, reply, hold, id = reminder.id] {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        const int status = statusOf(reply);
        const bool cancelled = reply->error() == QNetworkReply::NoError;
        // A server that answers no (one older than ntfy 2.16 can't cancel)
        // won't answer differently next time, so the reminder goes and the
        // window says its notification may still arrive. A server that
        // couldn't be reached is asked again on the next sync.
        const bool refused = !cancelled && status >= 400 && status < 500;
        const QString problem = cancelled ? QString() : failure(reply, body);
        change([&](QList<Reminder> &reminders) {
            for (Reminder &item : reminders)
                if (item.id == id) {
                    if (cancelled || refused)
                        item.sent = false;
                    else
                        item.error = problem;
                }
        });
        if (refused)
            setNotice("cancelFailed", problem);
        finished(id);
    });
}

void Backend::finished(const QString &id) {
    m_inFlight.remove(id);
    // What changed while the request was out (checked off, removed, put
    // back) is settled now; failures wait for the next full sync.
    sync(false);
}

void Backend::sendTest() {
    if (!configured() || m_testing)
        return;
    const QJsonObject message{{"topic", m_topic},
                              {"title", "Nudge"},
                              {"message", tr("Nudge can reach this topic.")},
                              {"tags", QJsonArray{"white_check_mark"}}};
    m_testing = true;
    auto hold = m_holdsAppOpen ? std::make_shared<QEventLoopLocker>() : nullptr;
    QNetworkReply *reply = m_network.post(request("/"), QJsonDocument(message).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, hold] {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        m_testing = false;
        if (reply->error() == QNetworkReply::NoError)
            setNotice("testSent");
        else
            setNotice("testFailed", failure(reply, body));
        if (!busy())
            emit idle();
    });
}

void Backend::useDesktop(const QString &systemdRun, const QString &systemctl, Notifier notifier) {
    m_desktop = true;
    m_systemdRun = systemdRun;
    m_systemctl = systemctl;
    m_notifier = notifier;
    if (!m_notifier)
        m_notifier = [this](const QString &title, const QString &body, std::function<void(const QString &)> done) {
        QDBusMessage notify = QDBusMessage::createMethodCall("org.freedesktop.Notifications",
                                                             "/org/freedesktop/Notifications",
                                                             "org.freedesktop.Notifications", "Notify");
        // A reminder stays up until it is dismissed: a timeout of 0 never expires.
        notify << "Nudge" << uint(0) << "nudge" << title << body << QStringList()
               << QVariantMap{{"desktop-entry", "nudge"}} << int(0);
        auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(notify, 5000), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [watcher, done] {
            watcher->deleteLater();
            const QDBusPendingReply<uint> reply = *watcher;
            done(reply.isError() ? reply.error().message() : QString());
        });
        };
    emit settingsChanged();
    emit remindersChanged();
}

void Backend::settled() {
    --m_working;
    if (!busy())
        emit idle();
}

void Backend::run(const QString &program, const QStringList &arguments,
                  std::function<void(int, const QString &)> done) {
    ++m_working;
    auto hold = m_holdsAppOpen ? std::make_shared<QEventLoopLocker>() : nullptr;
    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [this, process, done, hold](int exitCode, QProcess::ExitStatus status) {
        process->deleteLater();
        done(status == QProcess::NormalExit ? exitCode : -1, QString::fromUtf8(process->readAllStandardError()));
        settled();
    });
    // A program that isn't there never finishes; it only fails to start.
    connect(process, &QProcess::errorOccurred, this, [this, process, done, hold](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        process->deleteLater();
        done(-1, process->errorString());
        settled();
    });
    process->start(program, arguments);
}

// One systemd user timer per reminder to come, named after it, that runs
// `nudge notify` at its moment. systemd is what waits, so nothing of Nudge
// has to stay running. The timers don't outlive a logout; whatever runs next
// (the window, or `nudge sync` from nudge-sync.timer) sets them again, and
// notifyDue() shows what came due in between.
void Backend::armLocal() {
    if (!local())
        return;
    const QDateTime now = QDateTime::currentDateTime();
    for (const Reminder &reminder : m_items) {
        if (!wanted(reminder) || reminder.notified || reminder.when <= now || m_armed.contains(reminder.id))
            continue;
        m_armed << reminder.id;
        const QString id = reminder.id;
        const QStringList start{"--user",
                                "--quiet",
                                "--collect",
                                "--unit=" + id,
                                "--on-calendar=" + reminder.when.toUTC().toString("yyyy-MM-dd HH:mm:ss") + " UTC",
                                "--timer-property=AccuracySec=1s",
                                QCoreApplication::applicationFilePath(),
                                "notify"};
        run(m_systemctl, {"--user", "is-active", "--quiet", id + ".timer"}, [this, id, start](int active, const QString &) {
            if (active == 0)
                return;
            run(m_systemdRun, start, [this, id](int exitCode, const QString &errors) {
                if (exitCode == 0)
                    return;
                m_armed.remove(id);
                setNotice("timerFailed", errors.trimmed());
            });
        });
    }
}

// A timer left behind would only run `nudge notify` and find nothing to show,
// so this is tidying, and nothing waits for or depends on its answer.
void Backend::disarm(const QString &id) {
    if (!m_desktop)
        return;
    m_armed.remove(id);
    run(m_systemctl, {"--user", "stop", id + ".timer"}, [](int, const QString &) {});
}

void Backend::notifyDue() {
    if (!local())
        return;
    const QDateTime now = QDateTime::currentDateTime();
    auto owed = [&](const Reminder &reminder) {
        return wanted(reminder) && !reminder.notified && reminder.when <= now;
    };
    if (std::none_of(m_items.begin(), m_items.end(), owed))
        return;
    // Claimed in the file, under its lock, before anything is shown: the
    // timer and an open window both get here at the same second.
    QList<Reminder> claimed;
    change([&](QList<Reminder> &reminders) {
        for (Reminder &reminder : reminders)
            if (owed(reminder)) {
                reminder.notified = true;
                claimed << reminder;
            }
    });
    for (const Reminder &reminder : claimed) {
        ++m_working;
        auto hold = m_holdsAppOpen ? std::make_shared<QEventLoopLocker>() : nullptr;
        // One that waited for the computer to be on says so.
        const QString title = reminder.when.secsTo(now) > 600 ? tr("Missed reminder") : tr("Reminder");
        m_notifier(title, reminder.text, [this, hold, id = reminder.id](const QString &error) {
            if (!error.isEmpty()) {
                // Not shown after all, so it is owed again at the next sync.
                change([&](QList<Reminder> &reminders) {
                    for (Reminder &item : reminders)
                        if (item.id == id)
                            item.notified = false;
                });
                setNotice("localFailed", error);
            }
            settled();
        });
    }
}
