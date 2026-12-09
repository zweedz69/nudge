#pragma once

#include <QFileSystemWatcher>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariantList>

#include "store.h"

// The reminders and their life at ntfy. A reminder is saved on this machine
// first, then handed to the ntfy server as a scheduled notification, and
// cancelled there again when it is removed or checked off before it fires.
//
// It also works with no ntfy at all: with desktop notifications on, each
// reminder gets a systemd user timer for its moment that runs `nudge notify`,
// so the notification shows on this computer whether or not the window is
// open. Whoever notices a reminder is due (that timer, the window, a sync)
// claims it in the file first, so it is shown once.
//
// ntfy schedules only a few days ahead (three by default), so a reminder
// further out waits here until it is in range. sync() is what hands those
// over: the window calls it, and so does `nudge sync` from a systemd timer,
// which is why a reminder for next month still arrives with the app closed.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList reminders READ reminders NOTIFY remindersChanged)
    Q_PROPERTY(QString server READ server NOTIFY settingsChanged)
    Q_PROPERTY(QString topic READ topic NOTIFY settingsChanged)
    Q_PROPERTY(QString token READ token NOTIFY settingsChanged)
    Q_PROPERTY(QString fallbackServer READ fallbackServer NOTIFY settingsChanged)
    Q_PROPERTY(QString fallbackTopic READ fallbackTopic NOTIFY settingsChanged)
    Q_PROPERTY(bool configured READ configured NOTIFY settingsChanged)
    Q_PROPERTY(bool local READ local NOTIFY settingsChanged)
    Q_PROPERTY(bool silent READ silent NOTIFY settingsChanged)
    Q_PROPERTY(QString noticeKind READ noticeKind NOTIFY noticeChanged)
    Q_PROPERTY(QString noticeDetail READ noticeDetail NOTIFY noticeChanged)

public:
    // Tests pass temp directories; the app uses ~/.local/share/nudge and
    // ~/.config/nudge.
    explicit Backend(const QString &dataDirectory = {}, const QString &configDirectory = {},
                     QObject *parent = nullptr);

    QVariantList reminders() const;
    QList<Reminder> items() const { return m_items; }
    QString server() const { return m_server; }
    QString topic() const { return m_topic; }
    QString token() const { return m_token; }
    QString fallbackServer() const { return m_fallbackServer; }
    QString fallbackTopic() const { return m_fallbackTopic; }
    // A second ntfy server that gets a reminder the first didn't take.
    bool hasFallback() const { return configured() && !m_fallbackServer.isEmpty() && !m_fallbackTopic.isEmpty(); }
    bool configured() const { return !m_server.isEmpty() && !m_topic.isEmpty(); }
    QString noticeKind() const { return m_noticeKind; }
    QString noticeDetail() const { return m_noticeDetail; }
    // Desktop notifications are wanted, and there is a desktop to show them on.
    bool local() const { return m_desktop && m_local; }
    // Nothing would tell the user a reminder is due.
    bool silent() const { return !configured() && !local(); }
    bool busy() const { return !m_inFlight.isEmpty() || m_testing || m_working > 0; }

    // Shows a notification, then calls back with what went wrong, or nothing.
    using Notifier = std::function<void(const QString &title, const QString &body,
                                        std::function<void(const QString &error)> done)>;
    // Until this is called the backend touches neither systemd nor the
    // notification service, which is how the tests run it. Tests that cover
    // local mode pass stand-ins for all three.
    void useDesktop(const QString &systemdRun = "systemd-run", const QString &systemctl = "systemctl",
                    Notifier notifier = {});

    // The window keeps the app running until its requests are answered, so a
    // reminder added right before closing still reaches ntfy.
    void setHoldsAppOpen(bool holds) { m_holdsAppOpen = holds; }
    // What ntfy didn't take is offered again after this long, then after
    // twice as long each time, up to half an hour. 0, the default, never
    // retries by itself: a command runs once, and the tests decide.
    void setRetryInterval(int milliseconds) { m_retryFirst = m_retryDelay = milliseconds; }
    // How far ahead the server accepts a scheduled message.
    void setDelayLimitSeconds(qint64 seconds) { m_delayLimit = seconds; }

    // Milliseconds since the epoch, or 0 when the text isn't a future time.
    Q_INVOKABLE double parseWhen(const QString &text) const;
    // The new reminder's id, or empty when the text or time doesn't hold up.
    Q_INVOKABLE QString add(const QString &text, const QString &when);
    Q_INVOKABLE void setDone(const QString &id, bool done);
    Q_INVOKABLE void remove(const QString &id);
    // An empty answer means saved; otherwise which field is wrong.
    // An empty topic means no ntfy.
    Q_INVOKABLE QString saveSettings(const QString &server, const QString &topic, const QString &token,
                                     bool local = true, const QString &fallbackServer = {},
                                     const QString &fallbackTopic = {});
    // Offers ntfy again what it didn't take, if there is any such thing.
    Q_INVOKABLE void retry();
    // Shows the desktop notification of every reminder that is due and hasn't had one.
    Q_INVOKABLE void notifyDue();
    Q_INVOKABLE void sendTest();
    Q_INVOKABLE void dismissNotice();
    // Brings ntfy in line with the reminders. retryFailed also tries again
    // what the server refused or couldn't be reached for last time.
    Q_INVOKABLE void sync(bool retryFailed = true);

signals:
    void remindersChanged();
    void settingsChanged();
    void noticeChanged();
    // No request is waiting for an answer any more.
    void idle();

private:
    void reload();
    void loadSettings();
    void arm();
    void setNotice(const QString &kind, const QString &detail = {});
    bool change(const std::function<void(QList<Reminder> &)> &edit);
    struct Endpoint {
        QString server, topic, token;
    };
    Endpoint endpoint(bool fallback) const;
    // earlier is why the first server didn't take it, when this is the fallback's turn.
    void publish(const Reminder &reminder, bool fallback = false, const QString &earlier = {});
    void cancel(const Reminder &reminder);
    void test(bool fallback, const QStringList &problems);
    bool owesRetry() const;
    QNetworkRequest request(const Endpoint &endpoint, const QString &path) const;
    void finished(const QString &id);
    void armLocal();
    void disarm(const QString &id);
    void run(const QString &program, const QStringList &arguments,
             std::function<void(int exitCode, const QString &errors)> done);
    void settled();

    Store m_store;
    QString m_configFile;
    QList<Reminder> m_items;
    QString m_server, m_topic, m_token;
    QString m_fallbackServer, m_fallbackTopic, m_fallbackToken;
    QTimer m_retry;
    int m_retryFirst = 0, m_retryDelay = 0;
    QString m_noticeKind, m_noticeDetail;
    QNetworkAccessManager m_network;
    QSet<QString> m_inFlight;
    bool m_testing = false;
    bool m_holdsAppOpen = false;
    bool m_desktop = false;
    bool m_local = true;
    QString m_systemdRun, m_systemctl;
    Notifier m_notifier;
    // The reminders this process knows to have a timer, so it asks systemd once.
    QSet<QString> m_armed;
    // Helper processes and notifications still on their way.
    int m_working = 0;
    qint64 m_delayLimit = 3 * 24 * 3600;
    QFileSystemWatcher m_watcher;
    QTimer m_wake;
};
