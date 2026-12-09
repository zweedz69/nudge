#include "timeparser.h"

#include <QHash>
#include <QLocale>
#include <QRegularExpression>
#include <QStringList>
#include <QTimeZone>

namespace {

const QStringList monthNames{"january", "february", "march",     "april",   "may",      "june",
                             "july",    "august",   "september", "october", "november", "december"};
const QStringList dayNames{"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};

// "dec", "sept" and "december" are all December: any prefix of three letters or more.
int indexOfName(const QStringList &names, const QString &word) {
    if (word.size() < 3)
        return -1;
    for (int i = 0; i < names.size(); ++i)
        if (names[i].startsWith(word))
            return i;
    return -1;
}

const QString monthPattern = "(jan(?:uary)?|feb(?:ruary)?|mar(?:ch)?|apr(?:il)?|may|june?|july?|aug(?:ust)?|"
                             "sep(?:t(?:ember)?)?|oct(?:ober)?|nov(?:ember)?|dec(?:ember)?)";
const QString dayPattern = "(mon(?:day)?|tue(?:s(?:day)?)?|wed(?:nesday)?|thu(?:r(?:s(?:day)?)?)?|fri(?:day)?|"
                           "sat(?:urday)?|sun(?:day)?)";

double numberOf(const QString &word, bool *ok) {
    static const QHash<QString, double> words{
        {"a", 1},     {"an", 1},    {"one", 1},  {"two", 2},   {"three", 3},   {"four", 4},     {"five", 5},
        {"six", 6},   {"seven", 7}, {"eight", 8}, {"nine", 9}, {"ten", 10},    {"eleven", 11},  {"twelve", 12},
        {"fifteen", 15}, {"twenty", 20}, {"thirty", 30}, {"forty", 40}, {"fortyfive", 45}, {"sixty", 60},
        {"ninety", 90}, {"half", 0.5}};
    if (words.contains(word)) {
        *ok = true;
        return words.value(word);
    }
    return word.toDouble(ok);
}

// "in 20 minutes", "in 2 hours 30 min", "in 1h30m", "in half an hour".
QDateTime relative(QString rest, const QDateTime &now) {
    rest.replace("half an ", "half ");
    rest.replace(" and ", " ");
    static const QRegularExpression part(
        "^\\s*([0-9]+(?:\\.[0-9]+)?|[a-z]+)\\s*"
        "(seconds?|secs?|s|minutes?|mins?|m|hours?|hrs?|h|days?|d|weeks?|wks?|w|months?|years?|yrs?|y)(?![a-z])");
    QDateTime when = now;
    bool any = false;
    while (!rest.trimmed().isEmpty()) {
        const auto match = part.match(rest);
        if (!match.hasMatch())
            return {};
        bool ok = false;
        const double amount = numberOf(match.captured(1), &ok);
        if (!ok || amount <= 0)
            return {};
        const QString unit = match.captured(2);
        if (unit.startsWith("mo"))
            when = when.addMonths(qRound(amount));
        else if (unit.startsWith('y'))
            when = when.addYears(qRound(amount));
        else if (unit.startsWith('w'))
            when = when.addDays(qRound(amount * 7));
        else if (unit.startsWith('d'))
            when = when.addDays(qRound(amount));
        else if (unit.startsWith('h'))
            when = when.addSecs(qRound64(amount * 3600));
        else if (unit.startsWith('m'))
            when = when.addSecs(qRound64(amount * 60));
        else
            when = when.addSecs(qRound64(amount));
        rest = rest.mid(match.capturedEnd());
        any = true;
    }
    return any ? when : QDateTime();
}

// Cuts the first match out of text, leaving a space so its neighbors stay apart.
QRegularExpressionMatch take(QString &text, const QRegularExpression &pattern) {
    const auto match = pattern.match(text);
    if (match.hasMatch())
        text.replace(match.capturedStart(), match.capturedLength(), " ");
    return match;
}

} // namespace

bool TimeParser::systemDayFirst() {
    const QString format = QLocale::system().dateFormat(QLocale::ShortFormat);
    const qsizetype day = format.indexOf('d'), month = format.indexOf('M');
    return day >= 0 && month >= 0 && day < month;
}

QDateTime TimeParser::parse(const QString &input, const QDateTime &now, bool dayFirst) {
    QString text = input.toLower().simplified();
    text.replace(',', ' ');
    text.replace("a.m.", "am").replace("p.m.", "pm");
    if (text.isEmpty())
        return {};

    if (text.startsWith("in ")) {
        const QDateTime when = relative(text.mid(3), now);
        return when > now ? when : QDateTime();
    }

    const QDate today = now.date();
    QDate date;
    bool namedDay = false; // a weekday, which may still mean today
    bool nextDay = false;
    int hour = -1, minute = 0;
    bool meridiem = false; // am or pm was said, or a word that fixes the hour

    // The date first, so the 3 in "december 3rd" is never read as an hour.
    static const QRegularExpression iso("\\b(\\d{4})-(\\d{1,2})-(\\d{1,2})\\b");
    static const QRegularExpression slashed("\\b(\\d{1,2})/(\\d{1,2})(?:/(\\d{2}|\\d{4}))?\\b");
    static const QRegularExpression monthDay("\\b" + monthPattern
                                             + "\\s+(\\d{1,2})(?:st|nd|rd|th)?\\b(?!\\s*(?:am|pm|:))(?:\\s+(\\d{4})\\b)?");
    static const QRegularExpression dayMonth("\\b(\\d{1,2})(?:st|nd|rd|th)?\\s+(?:of\\s+)?" + monthPattern
                                             + "\\b(?:\\s+(\\d{4})\\b)?");
    static const QRegularExpression weekday("\\b(next\\s+)?" + dayPattern + "\\b");
    static const QRegularExpression dayAfter("\\b(?:the\\s+)?day after (?:tomorrow|tmrw)\\b");
    static const QRegularExpression tomorrow("\\b(?:tomorrow|tmrw|tmw)\\b");
    static const QRegularExpression todayWord("\\btoday\\b");
    static const QRegularExpression tonight("\\btonight\\b");
    static const QRegularExpression nextWeek("\\bnext week\\b");

    // A month and day with no year is the next time that date comes around.
    auto yearless = [&](int month, int day) {
        QDate candidate(today.year(), month, day);
        if (candidate.isValid() && candidate < today)
            candidate = QDate(today.year() + 1, month, day);
        return candidate;
    };
    bool dated = true;
    if (auto m = take(text, iso); m.hasMatch()) {
        date = QDate(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    } else if (m = take(text, slashed); m.hasMatch()) {
        const int first = m.captured(1).toInt(), second = m.captured(2).toInt();
        const int day = dayFirst ? first : second, month = dayFirst ? second : first;
        if (m.captured(3).isEmpty()) {
            date = yearless(month, day);
        } else {
            const int year = m.captured(3).toInt();
            date = QDate(year < 100 ? 2000 + year : year, month, day);
        }
    } else if (m = take(text, monthDay); m.hasMatch()) {
        const int month = indexOfName(monthNames, m.captured(1)) + 1, day = m.captured(2).toInt();
        date = m.captured(3).isEmpty() ? yearless(month, day) : QDate(m.captured(3).toInt(), month, day);
    } else if (m = take(text, dayMonth); m.hasMatch()) {
        const int month = indexOfName(monthNames, m.captured(2)) + 1, day = m.captured(1).toInt();
        date = m.captured(3).isEmpty() ? yearless(month, day) : QDate(m.captured(3).toInt(), month, day);
    } else if (m = take(text, dayAfter); m.hasMatch()) {
        date = today.addDays(2);
    } else if (m = take(text, tomorrow); m.hasMatch()) {
        date = today.addDays(1);
    } else if (m = take(text, todayWord); m.hasMatch()) {
        date = today;
    } else if (m = take(text, tonight); m.hasMatch()) {
        date = today;
        hour = 20;
        meridiem = true;
    } else if (m = take(text, nextWeek); m.hasMatch()) {
        date = today.addDays(7);
    } else if (m = take(text, weekday); m.hasMatch()) {
        const int wanted = indexOfName(dayNames, m.captured(2)) + 1;
        date = today.addDays((wanted - today.dayOfWeek() + 7) % 7);
        namedDay = true;
        nextDay = !m.captured(1).isEmpty();
    } else {
        dated = false;
    }
    if (dated && !date.isValid())
        return {};

    // Then the time of day.
    static const QRegularExpression clock("\\b(\\d{1,2})[:.](\\d{2})\\s*(am|pm)?\\b");
    static const QRegularExpression hourOnly("\\b(\\d{1,2})\\s*(am|pm)\\b");
    static const QRegularExpression named("\\b(noon|midday|midnight|morning|afternoon|evening|night)\\b");
    // The date is already cut out, so a number left standing is the hour.
    static const QRegularExpression bare("\\b(\\d{1,2})\\b");
    auto withMeridiem = [&](const QString &suffix) {
        if (suffix.isEmpty())
            return true;
        meridiem = true;
        if (hour < 1 || hour > 12)
            return false;
        hour = hour % 12 + (suffix == "pm" ? 12 : 0);
        return true;
    };
    bool timeTaken = false;
    if (auto m = take(text, clock); m.hasMatch()) {
        hour = m.captured(1).toInt();
        minute = m.captured(2).toInt();
        if (!withMeridiem(m.captured(3)))
            return {};
        timeTaken = true;
    } else if (m = take(text, hourOnly); m.hasMatch()) {
        hour = m.captured(1).toInt();
        if (!withMeridiem(m.captured(2)))
            return {};
        timeTaken = true;
    } else if (m = take(text, bare); m.hasMatch()) {
        hour = m.captured(1).toInt();
        timeTaken = true;
    }
    if (auto m = take(text, named); m.hasMatch()) {
        const QString word = m.captured(1);
        if (timeTaken) {
            // "8 in the evening": the word only settles which half of the day.
            if (!meridiem && hour >= 1 && hour <= 12 && word != "noon" && word != "midday" && word != "midnight") {
                hour = hour % 12 + (word == "morning" ? 0 : 12);
                meridiem = true;
            }
        } else {
            hour = word == "noon" || word == "midday" ? 12
                   : word == "midnight"              ? 0
                   : word == "morning"               ? 9
                   : word == "afternoon"             ? 15
                   : word == "evening"               ? 18
                                                     : 21;
            meridiem = true;
            // Midnight belongs to the night that follows the day named.
            if (word == "midnight" && dated)
                date = date.addDays(1);
        }
    }

    // Everything said has to have been understood.
    static const QRegularExpression filler("\\b(?:at|on|the|of|in|this|@)\\b|@");
    text.remove(filler);
    if (!text.trimmed().isEmpty())
        return {};
    if (!dated && hour < 0)
        return {};
    if (hour > 23 || minute > 59)
        return {};

    if (hour < 0) {
        // A day with no time is that morning.
        hour = 9;
        meridiem = true;
    }

    // An hour with no am or pm, like "at 8", has two readings.
    QList<int> hours{hour};
    if (!meridiem && hour >= 1 && hour <= 12) {
        if (dated && !(namedDay && date == today))
            // On a day named ahead, 1 to 6 are afternoon and the rest as said.
            hours = {hour <= 6 ? hour + 12 : hour};
        else
            hours = {hour % 12, hour % 12 + 12};
    }

    QList<QDate> dates;
    if (!dated)
        dates = {today, today.addDays(1)};
    else if (namedDay && date == today)
        // "friday" on a Friday is today while the time is still ahead.
        dates = nextDay ? QList<QDate>{today.addDays(7)} : QList<QDate>{today, today.addDays(7)};
    else
        dates = {date};

    QDateTime best;
    for (const QDate &day : dates)
        for (int h : hours) {
            const QDateTime candidate(day, QTime(h, minute), now.timeZone());
            if (candidate.isValid() && candidate > now && (!best.isValid() || candidate < best))
                best = candidate;
        }
    return best;
}
