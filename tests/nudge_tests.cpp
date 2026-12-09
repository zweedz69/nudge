#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "store.h"
#include "theme.h"
#include "timeparser.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

// A stand-in for an ntfy server: it keeps every request it gets and answers
// each with the status and body set at the time.
struct FakeNtfy {
    struct Request {
        QByteArray method, path, body;
        QMap<QByteArray, QByteArray> headers;
        QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
    };
    QTcpServer server;
    QList<Request> requests;
    int status = 200;
    QByteArray answer = "{}";
    // Further header lines, each ending in \r\n.
    QByteArray extraHeaders;

    FakeNtfy() {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            QTcpSocket *socket = server.nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                *buffer += socket->readAll();
                const qsizetype end = buffer->indexOf("\r\n\r\n");
                if (end < 0)
                    return;
                Request request;
                const QList<QByteArray> head = buffer->left(end).split('\n');
                const QList<QByteArray> first = head.first().trimmed().split(' ');
                request.method = first.value(0);
                request.path = first.value(1);
                for (const QByteArray &line : head.mid(1)) {
                    const qsizetype colon = line.indexOf(':');
                    request.headers[line.left(colon).trimmed().toLower()] = line.mid(colon + 1).trimmed();
                }
                const qsizetype length = request.headers.value("content-length").toLongLong();
                if (buffer->size() < end + 4 + length)
                    return;
                request.body = buffer->mid(end + 4, length);
                requests << request;
                buffer->clear();
                socket->write("HTTP/1.1 " + QByteArray::number(status) + " Answer\r\nContent-Type: application/json\r\n"
                              "Connection: close\r\n" + extraHeaders + "Content-Length: " + QByteArray::number(answer.size()) + "\r\n\r\n"
                              + answer);
                socket->disconnectFromHost();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });
    }
    QString url() const { return "http://127.0.0.1:" + QString::number(server.serverPort()); }
};

QVariantMap first(const Backend &backend) { return backend.reminders().value(0).toMap(); }

} // namespace

class NudgeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void whenIsReadFromPlainWords_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("expected");
        // Now is Wednesday 9 December 2026, 10:00.
        QTest::newRow("tomorrow at 8am") << "tomorrow at 8am" << "2026-12-10T08:00";
        QTest::newRow("capitals and commas") << "Tomorrow, 8 AM" << "2026-12-10T08:00";
        QTest::newRow("a date already past this year") << "December 3rd at 2am" << "2027-12-03T02:00";
        QTest::newRow("short month") << "dec 25 5pm" << "2026-12-25T17:00";
        QTest::newRow("day before month, with year") << "25th of December 2026 17:30" << "2026-12-25T17:30";
        QTest::newRow("in minutes") << "in 20 minutes" << "2026-12-09T10:20";
        QTest::newRow("in hours and minutes") << "in 2 hours 30 min" << "2026-12-09T12:30";
        QTest::newRow("in compact units") << "in 1h30m" << "2026-12-09T11:30";
        QTest::newRow("in half an hour") << "in half an hour" << "2026-12-09T10:30";
        QTest::newRow("in an hour") << "in an hour" << "2026-12-09T11:00";
        QTest::newRow("in days") << "in 3 days" << "2026-12-12T10:00";
        QTest::newRow("a time still ahead today") << "8pm" << "2026-12-09T20:00";
        QTest::newRow("a time already past today") << "9am" << "2026-12-10T09:00";
        QTest::newRow("an hour with no am or pm") << "at 8" << "2026-12-09T20:00";
        QTest::newRow("an hour with no am or pm, still ahead") << "at 11" << "2026-12-09T11:00";
        QTest::newRow("24 hour clock") << "15:45" << "2026-12-09T15:45";
        QTest::newRow("weekday") << "friday 3pm" << "2026-12-11T15:00";
        QTest::newRow("today's weekday, time past") << "wednesday 9am" << "2026-12-16T09:00";
        QTest::newRow("today's weekday, time ahead") << "wednesday at 5pm" << "2026-12-09T17:00";
        QTest::newRow("next weekday") << "next wednesday 5pm" << "2026-12-16T17:00";
        QTest::newRow("a day alone is its morning") << "tomorrow" << "2026-12-10T09:00";
        QTest::newRow("small hours on a named day are afternoon") << "tomorrow at 3" << "2026-12-10T15:00";
        QTest::newRow("tonight") << "tonight" << "2026-12-09T20:00";
        QTest::newRow("noon") << "noon" << "2026-12-09T12:00";
        QTest::newRow("midnight") << "midnight" << "2026-12-10T00:00";
        QTest::newRow("evening") << "tomorrow evening" << "2026-12-10T18:00";
        QTest::newRow("hour in the evening") << "friday at 8 in the evening" << "2026-12-11T20:00";
        QTest::newRow("iso date") << "2027-01-05 9am" << "2027-01-05T09:00";
        QTest::newRow("month/day") << "12/24 at 7pm" << "2026-12-24T19:00";
        QTest::newRow("day after tomorrow") << "day after tomorrow at 7:15am" << "2026-12-11T07:15";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("not a time") << "banana" << "";
        QTest::newRow("half understood") << "tomorrow banana" << "";
        QTest::newRow("the past") << "today at 9am" << "";
        QTest::newRow("no such hour") << "tomorrow at 25" << "";
        QTest::newRow("no such date") << "february 30" << "";
    }

    void whenIsReadFromPlainWords() {
        QFETCH(QString, text);
        QFETCH(QString, expected);
        const QDateTime now(QDate(2026, 12, 9), QTime(10, 0));
        const QDateTime when = TimeParser::parse(text, now);
        QCOMPARE(when.isValid() ? when.toString("yyyy-MM-ddTHH:mm") : QString(), expected);
    }

    void slashedDatesFollowTheDayFirstChoice() {
        const QDateTime now(QDate(2026, 12, 9), QTime(10, 0));
        QCOMPARE(TimeParser::parse("24/12 19:00", now, true), QDateTime(QDate(2026, 12, 24), QTime(19, 0)));
        QVERIFY(!TimeParser::parse("24/12 19:00", now, false).isValid());
    }

    void remindersAreKeptWithoutNtfy() {
        QTemporaryDir dir;
        {
            Backend backend(dir.filePath("data"), dir.filePath("config"));
            QVERIFY(backend.add("  ", "tomorrow").isEmpty());
            QVERIFY(backend.add("Water the plants", "banana").isEmpty());
            QVERIFY(!backend.add("Water the plants", "tomorrow at 8am").isEmpty());
            QCOMPARE(first(backend).value("status").toString(), QString("unconfigured"));
        }
        Backend again(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(again.reminders().size(), 1);
        QCOMPARE(first(again).value("text").toString(), QString("Water the plants"));
        QVERIFY(!first(again).value("done").toBool());
    }

    void settingsAreCheckedAndKeptPrivate() {
        QTemporaryDir dir;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QVERIFY(!backend.configured());
        QCOMPARE(backend.saveSettings("ntfy.sh", "plants", ""), QString("server"));
        QCOMPARE(backend.saveSettings("https://ntfy.example", "my plants", ""), QString("topic"));
        QVERIFY(!backend.configured());
        QCOMPARE(backend.saveSettings("http://127.0.0.1:1/", "plants", "tk_secret"), QString());
        QCOMPARE(backend.server(), QString("http://127.0.0.1:1"));
        // The token is a secret: nobody else reads the file.
        QCOMPARE(QFile::permissions(dir.filePath("config/config.json")) & (QFile::ReadGroup | QFile::ReadOther),
                 QFile::Permissions());

        Backend again(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(again.topic(), QString("plants"));
        QCOMPARE(again.token(), QString("tk_secret"));
    }

    void reminderIsScheduledAtNtfyAndCancelledWhenRemoved() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", "tk_secret"), QString());

        const qint64 before = QDateTime::currentSecsSinceEpoch();
        const QString id = backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(ntfy.requests.size(), 1);
        const FakeNtfy::Request scheduled = ntfy.requests.first();
        QCOMPARE(scheduled.method, QByteArray("POST"));
        QCOMPARE(scheduled.path, QByteArray("/"));
        QCOMPARE(scheduled.headers.value("authorization"), QByteArray("Bearer tk_secret"));
        QCOMPARE(scheduled.json().value("topic").toString(), QString("plants"));
        QCOMPARE(scheduled.json().value("message").toString(), QString("Water the plants"));
        QCOMPARE(scheduled.json().value("sequence_id").toString(), id);
        const qint64 at = scheduled.json().value("delay").toString().toLongLong();
        QVERIFY(at >= before + 7200 && at <= before + 7205);
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));

        backend.remove(id);
        QVERIFY(backend.reminders().isEmpty());
        QTRY_COMPARE(ntfy.requests.size(), 2);
        QCOMPARE(ntfy.requests.last().method, QByteArray("DELETE"));
        QCOMPARE(ntfy.requests.last().path, QByteArray("/plants/" + id.toUtf8()));
        // Once ntfy has cancelled it, nothing of it is left on disk.
        QTRY_VERIFY(Store(dir.filePath("data/reminders.json")).load().isEmpty());
    }

    void farReminderWaitsUntilTheServerTakesIt() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", ""), QString());

        backend.add("Renew the passport", "in 10 days");
        QTest::qWait(200);
        QVERIFY(ntfy.requests.isEmpty());
        QCOMPARE(first(backend).value("status").toString(), QString("waiting"));

        // Time passing is the same as the server's range reaching further.
        backend.setDelayLimitSeconds(30 * 24 * 3600);
        backend.sync();
        QTRY_COMPARE(ntfy.requests.size(), 1);
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));
        QVERIFY(!ntfy.requests.first().headers.contains("authorization"));
    }

    void checkingOffEarlyCancelsAndPuttingBackSchedulesAgain() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", ""), QString());
        const QString id = backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));

        backend.setDone(id, true);
        QTRY_COMPARE(ntfy.requests.size(), 2);
        QCOMPARE(ntfy.requests.last().method, QByteArray("DELETE"));
        QCOMPARE(first(backend).value("status").toString(), QString("done"));
        QTRY_VERIFY(!backend.busy());

        backend.setDone(id, false);
        QTRY_COMPARE(ntfy.requests.size(), 3);
        QCOMPARE(ntfy.requests.last().method, QByteArray("POST"));
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));
    }

    void refusalIsShownAndTriedAgainOnTheNextSync() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        ntfy.status = 403;
        ntfy.answer = R"({"code":40301,"http":403,"error":"forbidden"})";
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", ""), QString());
        backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(first(backend).value("status").toString(), QString("error"));
        QCOMPARE(first(backend).value("error").toString(), QString("forbidden"));
        // It isn't hammered: the one refusal stands until a sync is asked for.
        QTest::qWait(200);
        QCOMPARE(ntfy.requests.size(), 1);

        ntfy.status = 200;
        ntfy.answer = "{}";
        backend.sync();
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));
        QCOMPARE(ntfy.requests.size(), 2);
    }

    void serverThatCannotCancelIsReported() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", ""), QString());
        const QString id = backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));

        ntfy.status = 404;
        ntfy.answer = R"({"error":"page not found"})";
        backend.remove(id);
        QTRY_COMPARE(backend.noticeKind(), QString("cancelFailed"));
        QCOMPARE(backend.noticeDetail(), QString("page not found"));
        QTRY_VERIFY(Store(dir.filePath("data/reminders.json")).load().isEmpty());
    }

    void testMessageReportsWhetherNtfyAnswered() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", ""), QString());
        backend.sendTest();
        QTRY_COMPARE(backend.noticeKind(), QString("testSent"));
        QCOMPARE(ntfy.requests.first().json().value("topic").toString(), QString("plants"));
        QVERIFY(!ntfy.requests.first().json().contains("delay"));

        ntfy.status = 401;
        ntfy.answer = R"({"error":"unauthorized"})";
        backend.sendTest();
        QTRY_COMPARE(backend.noticeKind(), QString("testFailed"));
        QCOMPARE(backend.noticeDetail(), QString("unauthorized"));
    }

    void localModeSetsATimerAndNotifiesOnce() {
        QTemporaryDir dir, bin;
        // Stand-ins for systemd: no timer is ever active, and every call is logged.
        const QString log = bin.filePath("calls");
        auto fake = [&](const QString &name, int exitCode) {
            const QString command = bin.filePath(name);
            write(command, "#!/bin/bash\necho " + name.toUtf8() + " \"$@\" >> '" + log.toUtf8() + "'\nexit "
                               + QByteArray::number(exitCode) + "\n");
            QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            return command;
        };
        auto calls = [&] {
            QFile file(log);
            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
        };
        QStringList shown;
        QString failing;
        Backend::Notifier notifier = [&](const QString &title, const QString &body,
                                         std::function<void(const QString &)> done) {
            if (failing.isEmpty())
                shown << title + ": " + body;
            done(failing);
        };

        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QVERIFY(backend.silent());
        backend.useDesktop(fake("systemd-run", 0), fake("systemctl", 3), notifier);
        QVERIFY(backend.local() && !backend.silent() && !backend.configured());

        // With no ntfy at all, a reminder to come gets a timer named after it.
        const QString later = backend.add("Water the plants", "in 2 hours");
        QCOMPARE(first(backend).value("status").toString(), QString("local"));
        QTRY_VERIFY(calls().contains("systemd-run --user --quiet --collect --unit=" + later + " --on-calendar="));
        QVERIFY(calls().contains("systemctl --user is-active --quiet " + later + ".timer"));
        QVERIFY(calls().trimmed().endsWith(" notify"));
        QTRY_VERIFY(!backend.busy());
        QVERIFY(shown.isEmpty());

        // Checked off, its timer is stopped; put back, it is set again.
        backend.setDone(later, true);
        QTRY_VERIFY(calls().contains("systemctl --user stop " + later + ".timer"));
        backend.setDone(later, false);
        QTRY_COMPARE(calls().count("systemd-run "), 2);

        // One that comes due is shown by the window itself, once, however
        // many others notice (the timer's `nudge notify` is another process).
        backend.add("Take the bread out", "in 1 second");
        QTRY_COMPARE_WITH_TIMEOUT(shown.size(), 1, 5000);
        QCOMPARE(shown.first(), QString("Reminder: Take the bread out"));
        QCOMPARE(first(backend).value("status").toString(), QString("due"));
        Backend other(dir.filePath("data"), dir.filePath("config"));
        other.useDesktop(bin.filePath("systemd-run"), bin.filePath("systemctl"), notifier);
        other.notifyDue();
        backend.sync();
        QTest::qWait(100);
        QCOMPARE(shown.size(), 1);

        // A notification that couldn't be shown is said so, and owed again.
        failing = "no notification service";
        backend.add("Call the plumber", "in 1 second");
        QTRY_COMPARE_WITH_TIMEOUT(backend.noticeKind(), QString("localFailed"), 5000);
        QCOMPARE(backend.noticeDetail(), QString("no notification service"));
        failing.clear();
        backend.sync();
        QTRY_COMPARE(shown.size(), 2);

        // Turned off, the timers to come are stopped and nothing is left to notify.
        const qsizetype stops = calls().count("systemctl --user stop ");
        QCOMPARE(backend.saveSettings("", "", "", false), QString());
        QVERIFY(backend.silent());
        QTRY_VERIFY(calls().count("systemctl --user stop ") > stops);
        QCOMPARE(first(backend).value("status").toString(), QString("due"));
        QTRY_VERIFY(!backend.busy());
    }

    void timerThatCannotBeSetIsReported() {
        QTemporaryDir dir;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        backend.useDesktop(dir.filePath("no-systemd-run"), dir.filePath("no-systemctl"),
                           [](const QString &, const QString &, std::function<void(const QString &)> done) { done({}); });
        backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(backend.noticeKind(), QString("timerFailed"));
        QTRY_VERIFY(!backend.busy());
    }

    void ntfyAndThisComputerWorkTogether() {
        QTemporaryDir dir;
        FakeNtfy ntfy;
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        backend.useDesktop("true", "true",
                           [](const QString &, const QString &, std::function<void(const QString &)> done) { done({}); });
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", "", true), QString());
        backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(first(backend).value("status").toString(), QString("both"));
        backend.add("Renew the passport", "in 10 days");
        QCOMPARE(backend.reminders().value(1).toMap().value("status").toString(), QString("localWaiting"));

        // The choice outlives the window, and an empty topic turns ntfy off.
        Backend again(dir.filePath("data"), dir.filePath("config"));
        QVERIFY(again.configured());
        QCOMPARE(again.saveSettings(ntfy.url(), "", "", true), QString());
        QVERIFY(!again.configured());
        QTRY_VERIFY(!backend.busy() && !again.busy());
    }

    void fallbackServerTakesWhatTheFirstCannot() {
        QTemporaryDir dir;
        // A first server that is down: an address nothing listens on.
        QTcpServer down;
        QVERIFY(down.listen(QHostAddress::LocalHost));
        const QString primary = "http://127.0.0.1:" + QString::number(down.serverPort());
        down.close();
        FakeNtfy second;

        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(primary, "plants", "tk_secret", true, "ntfy.example", "spare"),
                 QString("fallbackServer"));
        QCOMPARE(backend.saveSettings(primary, "plants", "tk_secret", true, second.url(), "my spare"),
                 QString("fallbackTopic"));
        QCOMPARE(backend.saveSettings(primary, "plants", "tk_secret", true, second.url(), "spare"), QString());
        QVERIFY(backend.hasFallback());

        const QString id = backend.add("Water the plants", "in 2 hours");
        QTRY_COMPARE(first(backend).value("status").toString(), QString("scheduled"));
        QVERIFY(first(backend).value("fallback").toBool());
        QCOMPARE(second.requests.size(), 1);
        QCOMPARE(second.requests.first().json().value("topic").toString(), QString("spare"));
        QCOMPARE(second.requests.first().json().value("sequence_id").toString(), id);
        // The first server's token is not the second's to see.
        QVERIFY(!second.requests.first().headers.contains("authorization"));

        // It is cancelled where it is held.
        backend.remove(id);
        QTRY_COMPARE(second.requests.size(), 2);
        QCOMPARE(second.requests.last().method, QByteArray("DELETE"));
        QCOMPARE(second.requests.last().path, QByteArray("/spare/" + id.toUtf8()));

        // With both away, the reminder says what each of them answered.
        second.status = 500;
        second.answer = R"({"error":"out of order"})";
        backend.add("Call the plumber", "in 3 hours");
        QTRY_COMPARE(first(backend).value("status").toString(), QString("error"));
        QVERIFY(first(backend).value("error").toString().endsWith("; fallback: out of order"));

        Backend again(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(again.fallbackTopic(), QString("spare"));
        QTRY_VERIFY(!backend.busy());
    }

    void serverThatIsDownIsTriedAgainUntilItIsBack() {
        QTemporaryDir dir;
        QTcpServer down;
        QVERIFY(down.listen(QHostAddress::LocalHost));
        const quint16 port = down.serverPort();
        down.close();

        Backend backend(dir.filePath("data"), dir.filePath("config"));
        backend.useDesktop("true", "true",
                           [](const QString &, const QString &, std::function<void(const QString &)> done) { done({}); });
        backend.setRetryInterval(100);
        QCOMPARE(backend.saveSettings("http://127.0.0.1:" + QString::number(port), "plants", ""), QString());
        backend.add("Water the plants", "in 2 hours");
        // This computer still notifies, and the row says both things.
        QTRY_COMPARE(first(backend).value("status").toString(), QString("localError"));
        QVERIFY(!first(backend).value("error").toString().isEmpty());

        // The server comes back at the same address, and nobody has to ask.
        FakeNtfy ntfy;
        ntfy.server.close();
        QVERIFY(ntfy.server.listen(QHostAddress::LocalHost, port));
        QTRY_COMPARE_WITH_TIMEOUT(first(backend).value("status").toString(), QString("both"), 10000);
        QCOMPARE(ntfy.requests.size(), 1);
        QTRY_VERIFY(!backend.busy());
    }

    void redirectIsNotFollowedWithTheToken() {
        QTemporaryDir dir;
        FakeNtfy ntfy, elsewhere;
        ntfy.status = 307;
        ntfy.extraHeaders = "Location: " + elsewhere.url().toUtf8() + "/\r\n";
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        QCOMPARE(backend.saveSettings(ntfy.url(), "plants", "tk_secret"), QString());
        backend.add("Water the plants", "in 2 hours");
        // The server didn't say yes, and nobody else was told anything.
        QTRY_COMPARE(first(backend).value("status").toString(), QString("error"));
        QTest::qWait(200);
        QVERIFY(elsewhere.requests.isEmpty());
        QTRY_VERIFY(!backend.busy());
    }

    void remindersFileIsPrivateAndItsIdsArePlain() {
        QTemporaryDir dir;
        const QString path = dir.filePath("data/reminders.json");
        Backend backend(dir.filePath("data"), dir.filePath("config"));
        backend.add("Water the plants", "tomorrow");
        QCOMPARE(QFile::permissions(path) & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());

        // An id that isn't a plain name never reaches a URL or a unit name.
        QVERIFY(write(path, R"({"reminders":[
            {"id":"--user-unit=x","text":"a","when":"2030-01-01T00:00:00Z"},
            {"id":"../../other-topic/x","text":"b","when":"2030-01-01T00:00:00Z"},
            {"id":"nudge-abc123","text":"c","when":"2030-01-01T00:00:00Z"}]})"));
        const QList<Reminder> loaded = Store(path).load();
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().text, QString("c"));
    }

    void windowFollowsRemindersAddedElsewhere() {
        // `nudge add` in a terminal changes the file under an open window.
        QTemporaryDir dir;
        Backend window(dir.filePath("data"), dir.filePath("config"));
        Backend terminal(dir.filePath("data"), dir.filePath("config"));
        QSignalSpy changed(&window, &Backend::remindersChanged);
        terminal.add("Water the plants", "tomorrow");
        QTRY_COMPARE(window.reminders().size(), 1);
        QVERIFY(changed.count() >= 1);
    }

    void commandLineNeedsNoDisplay() {
        QTemporaryDir dir;
        const QString nudge = QCoreApplication::applicationDirPath() + "/nudge";
        QVERIFY2(QFile::exists(nudge), "build the app before its tests");
        auto run = [&](const QStringList &arguments, QByteArray *out = nullptr) {
            QProcess process;
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            for (const char *name : {"DISPLAY", "WAYLAND_DISPLAY", "QT_QPA_PLATFORM"})
                environment.remove(name);
            // The real systemd and notification service are never touched.
            environment.insert("NUDGE_NO_DESKTOP", "1");
            environment.insert("XDG_DATA_HOME", dir.filePath("data"));
            environment.insert("XDG_CONFIG_HOME", dir.filePath("config"));
            process.setProcessEnvironment(environment);
            process.start(nudge, arguments);
            if (!process.waitForFinished(10000))
                return -1;
            if (out)
                *out = process.readAllStandardOutput();
            return process.exitCode();
        };

        QByteArray out;
        QCOMPARE(run({"--version"}, &out), 0);
        QVERIFY(out.startsWith("nudge "));
        QCOMPARE(run({"add", "Water the plants", "--when", "next week banana"}), 1);
        // Saved, and it says that ntfy isn't set up yet rather than passing quietly.
        QCOMPARE(run({"add", "Water the plants", "--when", "tomorrow at 8am"}), 1);
        QCOMPARE(run({"list", "--json"}, &out), 0);
        const QJsonArray listed = QJsonDocument::fromJson(out).array();
        QCOMPARE(listed.size(), 1);
        QCOMPARE(listed.first().toObject().value("text").toString(), QString("Water the plants"));

        const QString id = listed.first().toObject().value("id").toString();
        QCOMPARE(run({"done", id}), 0);
        QCOMPARE(run({"list", "--json"}, &out), 0);
        QVERIFY(QJsonDocument::fromJson(out).array().isEmpty());
        // Checked off by mistake, it can be put back.
        QCOMPARE(run({"undo", id}), 0);
        QCOMPARE(run({"list", "--json"}, &out), 0);
        QCOMPARE(QJsonDocument::fromJson(out).array().size(), 1);
        QCOMPARE(run({"rm", id}), 0);
        QCOMPARE(run({"list", "--all", "--json"}, &out), 0);
        QVERIFY(QJsonDocument::fromJson(out).array().isEmpty());
        QCOMPARE(run({"rm", "nudge-nosuchthing"}), 1);
        QCOMPARE(run({"sync"}), 1);
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language, theme and reminders, so the test never depends on
        // the desktop's, and never touches the user's own reminders.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.filePath("data"), dir.filePath("config"));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *what = item(window->contentItem(), "whatField");
        auto *when = item(window->contentItem(), "whenField");
        auto *preview = item(window->contentItem(), "preview");
        auto *list = item(window->contentItem(), "list");
        auto *count = item(window->contentItem(), "count");
        QVERIFY(what && when && preview && list && count);
        QVERIFY(item(window->contentItem(), "setupBanner")->isVisible());
        QVERIFY(item(window->contentItem(), "empty")->isVisible());

        // What, Enter, when, Enter: the window is ready to type into at once.
        QTRY_VERIFY(what->hasActiveFocus());
        for (const char c : QByteArray("Water the plants"))
            QTest::keyClick(window, c);
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(when->hasActiveFocus());
        for (const char c : QByteArray("banana"))
            QTest::keyClick(window, c);
        QCOMPARE(preview->property("text").toString(), QString("That isn't a time to come that Nudge can read"));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(list->property("count").toInt(), 0);
        for (int i = 0; i < 6; ++i)
            QTest::keyClick(window, Qt::Key_Backspace);
        for (const char c : QByteArray("tomorrow at 8am"))
            QTest::keyClick(window, c);
        QVERIFY(preview->property("text").toString().startsWith("Tomorrow at "));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(list->property("count").toInt(), 1);
        QCOMPARE(count->property("text").toString(), QString("1 reminder to come"));
        QCOMPARE(what->property("text").toString(), QString());
        QVERIFY(what->hasActiveFocus());

        // A second one, sooner, sorts above. While typing, Ctrl+J and
        // Ctrl+K move through the list, and the letters are only letters.
        const QString sooner = backend.add("Call the plumber", "in 2 hours");
        QCOMPARE(list->property("count").toInt(), 2);
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QCOMPARE(window->property("selectedId").toString(), sooner);
        QTest::keyClick(window, Qt::Key_J, Qt::ControlModifier);
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QTest::keyClick(window, 'k');
        QTest::keyClick(window, 'x');
        QCOMPARE(what->property("text").toString(), QString("kx"));
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QCOMPARE(list->property("count").toInt(), 2);
        // The arrows are nobody's any more.
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Backspace);
        QTest::keyClick(window, Qt::Key_Backspace);

        // Escape leaves the fields for the single keys, as in vim.
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!what->hasActiveFocus());
        QTest::keyClick(window, 'k');
        QCOMPARE(window->property("selectedIndex").toInt(), 0);
        QTest::keyClick(window, 'j');
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QTest::keyClick(window, 'g');
        QCOMPARE(window->property("selectedIndex").toInt(), 0);
        QTest::keyClick(window, Qt::Key_G, Qt::ShiftModifier);
        QCOMPARE(window->property("selectedIndex").toInt(), 1);
        QTest::keyClick(window, 'x');
        QCOMPARE(list->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
        QCOMPARE(list->property("count").toInt(), 2);
        QTest::keyClick(window, 'j');
        QTest::keyClick(window, 'x');
        QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
        QCOMPARE(list->property("count").toInt(), 2);
        QCOMPARE(what->property("text").toString(), QString());
        QTest::keyClick(window, '?');
        QTRY_VERIFY(window->findChild<QObject *>("help")->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->findChild<QObject *>("help")->property("visible").toBool());
        // Escape again goes back to the field that was left, and out once more.
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(what->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(when->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!when->hasActiveFocus());
        QTest::keyClick(window, 'j');
        QCOMPARE(when->property("text").toString(), QString());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(when->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        // i goes back to typing, and isn't typed itself.
        QTest::keyClick(window, 'i');
        QVERIFY(what->hasActiveFocus());
        QCOMPARE(what->property("text").toString(), QString());
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);

        // Checked off, it leaves the list until what's done is asked for.
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(list->property("count").toInt(), 1);
        QCOMPARE(count->property("text").toString(), QString("1 reminder to come"));
        QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);
        QCOMPARE(list->property("count").toInt(), 2);
        QTest::keyClick(window, Qt::Key_H, Qt::ControlModifier);

        // Removing asks first: Escape or n keeps, Enter or y removes.
        auto *removal = window->findChild<QObject *>("removal");
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTRY_VERIFY(removal->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!removal->property("visible").toBool());
        QCOMPARE(list->property("count").toInt(), 1);
        QTest::keyClick(window, 'd');
        QTRY_VERIFY(removal->property("opened").toBool());
        QTest::keyClick(window, 'n');
        QTRY_VERIFY(!removal->property("visible").toBool());
        QCOMPARE(list->property("count").toInt(), 1);
        QTest::keyClick(window, 'd');
        QTRY_VERIFY(removal->property("opened").toBool());
        QTest::keyClick(window, 'y');
        QTRY_VERIFY(!removal->property("visible").toBool());
        QCOMPARE(list->property("count").toInt(), 0);
        QCOMPARE(backend.reminders().size(), 1);

        // The settings refuse a topic with a space, and keep a good one.
        auto *settings = window->findChild<QObject *>("settings");
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settings->property("opened").toBool());
        auto *topic = window->findChild<QQuickItem *>("topicField");
        QTRY_VERIFY(topic->hasActiveFocus());
        QCOMPARE(window->findChild<QQuickItem *>("serverField")->property("text").toString(), QString("https://ntfy.sh"));
        for (const char c : QByteArray("my plants"))
            QTest::keyClick(window, c);
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(settings->property("opened").toBool());
        QCOMPARE(settings->property("problem").toString(), QString("topic"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settings->property("visible").toBool());
        QVERIFY(!backend.configured());

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, Qt::Key_F1);
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // The caption reads on the accent: black on the fallback yellow.
        auto *button = item(window->contentItem(), "addButton");
        QVERIFY(button);
        QCOMPARE(button->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(NudgeTests)
#include "nudge_tests.moc"
