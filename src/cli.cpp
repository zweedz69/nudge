#include "cli.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QTextStream>
#include <QTimer>

#include "backend.h"

namespace {

const char usage[] = "Usage:\n"
                     "  nudge [open]                        Open the window\n"
                     "  nudge add <text> --when <when>      Add a reminder: --when \"tomorrow at 8am\"\n"
                     "  nudge list [--all]                  Reminders to come; --all includes the done ones\n"
                     "  nudge done <id>                     Check a reminder off\n"
                     "  nudge undo <id>                     Put a checked-off reminder back\n"
                     "  nudge rm <id>                       Remove a reminder and cancel its notification\n"
                     "  nudge sync                          Set this computer's timers, and hand reminders to ntfy\n"
                     "  nudge notify                        Show the desktop notification of what is due\n"
                     "\n"
                     "Every command takes --json. A reminder is notified on this computer, through the\n"
                     "ntfy server and topic set in the window (Ctrl+,), or both; the choices are kept\n"
                     "in ~/.config/nudge/config.json.\n";

QJsonObject describe(const QVariantMap &reminder) {
    return {{"id", reminder.value("id").toString()},
            {"text", reminder.value("text").toString()},
            {"when", QDateTime::fromMSecsSinceEpoch(qint64(reminder.value("when").toDouble())).toString(Qt::ISODate)},
            {"done", reminder.value("done").toBool()},
            {"status", reminder.value("status").toString()},
            {"error", reminder.value("error").toString()}};
}

QVariantMap find(const Backend &backend, const QString &id) {
    for (const QVariant &entry : backend.reminders())
        if (entry.toMap().value("id").toString() == id)
            return entry.toMap();
    return {};
}

// Runs the event loop until every request to ntfy has been answered.
void settle(QCoreApplication &app, Backend &backend) {
    if (!backend.busy())
        return;
    QObject::connect(&backend, &Backend::idle, &app, &QCoreApplication::quit);
    app.exec();
}

} // namespace

bool Cli::wantsWindow(int argc, char *argv[]) { return argc < 2 || qstrcmp(argv[1], "open") == 0; }

int Cli::run(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("nudge");
    QTextStream out(stdout), err(stderr);

    QStringList arguments = app.arguments().mid(1);
    const bool json = arguments.removeAll("--json") > 0;
    const bool all = arguments.removeAll("--all") > 0;
    QString when;
    if (const qsizetype at = arguments.indexOf("--when"); at >= 0 && at + 1 < arguments.size()) {
        when = arguments[at + 1];
        arguments.remove(at, 2);
    }
    const QString command = arguments.value(0);
    arguments.removeFirst();

    if (command == "--help" || command == "-h" || command == "help") {
        out << usage;
        return 0;
    }
    if (command == "--version") {
        out << "nudge " NUDGE_VERSION "\n";
        return 0;
    }

    Backend backend;
    if (!qEnvironmentVariableIsSet("NUDGE_NO_DESKTOP"))
        backend.useDesktop();
    auto fail = [&](const QString &message) {
        err << "nudge: " << message << "\n";
        return 1;
    };
    auto print = [&](const QJsonObject &reminder) {
        if (json) {
            out << QJsonDocument(reminder).toJson(QJsonDocument::Compact) << "\n";
            return;
        }
        const QDateTime moment = QDateTime::fromString(reminder.value("when").toString(), Qt::ISODate);
        out << reminder.value("id").toString() << "  " << QLocale().toString(moment, "ddd d MMM yyyy HH:mm") << "  "
            << (reminder.value("done").toBool() ? "[x] " : "[ ] ") << reminder.value("text").toString() << "  ("
            << reminder.value("status").toString()
            << (reminder.value("error").toString().isEmpty() ? "" : ": " + reminder.value("error").toString())
            << ")\n";
    };

    if (command == "add") {
        const QString text = arguments.join(' ');
        if (text.trimmed().isEmpty() || when.isEmpty())
            return fail("add needs the reminder's text and --when \"<when>\"");
        if (backend.parseWhen(when) == 0)
            return fail("can't read \"" + when + "\" as a time to come; try \"tomorrow at 8am\" or \"in 20 minutes\"");
        const QString id = backend.add(text, when);
        if (id.isEmpty())
            return fail("couldn't save the reminder");
        settle(app, backend);
        const QVariantMap added = find(backend, id);
        print(describe(added));
        // Saved either way; a failure to reach ntfy is still a failure to say.
        if (added.value("status") == "error")
            return fail("saved, but ntfy didn't take it: " + added.value("error").toString());
        if (added.value("status") == "unconfigured")
            return fail("saved, but nothing will notify you; open nudge and press Ctrl+,");
        if (backend.noticeKind() == "timerFailed")
            return fail("saved, but its desktop notification couldn't be scheduled: " + backend.noticeDetail());
        return 0;
    }

    if (command == "list") {
        QJsonArray listed;
        for (const QVariant &entry : backend.reminders())
            if (all || !entry.toMap().value("done").toBool())
                listed << describe(entry.toMap());
        if (json) {
            out << QJsonDocument(listed).toJson(QJsonDocument::Compact) << "\n";
        } else {
            for (const QJsonValue &reminder : listed)
                print(reminder.toObject());
        }
        return 0;
    }

    if (command == "done" || command == "undo" || command == "rm") {
        const QString id = arguments.value(0);
        if (find(backend, id).isEmpty())
            return fail("no reminder has the id \"" + id + "\"; see nudge list");
        if (command == "rm")
            backend.remove(id);
        else
            backend.setDone(id, command == "done");
        settle(app, backend);
        if (backend.noticeKind() == "cancelFailed")
            return fail("ntfy didn't cancel the notification, so it may still arrive: " + backend.noticeDetail());
        if (json)
            out << QJsonDocument(QJsonObject{{"id", id}, {"ok", true}}).toJson(QJsonDocument::Compact) << "\n";
        return 0;
    }

    if (command == "notify") {
        backend.notifyDue();
        settle(app, backend);
        if (backend.noticeKind() == "localFailed")
            return fail("the desktop notification couldn't be shown: " + backend.noticeDetail());
        return 0;
    }

    if (command == "sync") {
        if (backend.silent())
            return fail("nothing is set up to notify you; open nudge and press Ctrl+,");
        // The sync isn't asked for from inside the event loop, so idle can't
        // have been missed before settle starts listening.
        backend.sync(true);
        settle(app, backend);
        QStringList problems;
        for (const Reminder &reminder : backend.items())
            if (!reminder.error.isEmpty())
                problems << reminder.text + ": " + reminder.error;
        if (json)
            out << QJsonDocument(QJsonObject{{"ok", problems.isEmpty()},
                                             {"errors", QJsonArray::fromStringList(problems)}})
                       .toJson(QJsonDocument::Compact)
                << "\n";
        if (backend.noticeKind() == "timerFailed" || backend.noticeKind() == "localFailed")
            problems << backend.noticeDetail();
        return problems.isEmpty() ? 0 : fail(problems.join("\nnudge: "));
    }

    err << "nudge: unknown command \"" << command << "\"\n\n" << usage;
    return 1;
}
