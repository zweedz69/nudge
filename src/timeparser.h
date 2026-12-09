#pragma once

#include <QDateTime>
#include <QString>

// Turns what someone types after "When?" into a moment: "tomorrow at 8am",
// "December 3rd at 2am", "in 20 minutes", "friday 15:30", "2027-01-05 9am".
// It understands English only, and answers an invalid QDateTime for anything
// it can't read in full or that isn't in the future, so a half-understood
// phrase never becomes a reminder at the wrong time.
namespace TimeParser {

// dayFirst reads 3/12 as the 3rd of December rather than March 12th.
QDateTime parse(const QString &text, const QDateTime &now, bool dayFirst = false);

// Whether the system's short date format puts the day before the month.
bool systemDayFirst();

} // namespace TimeParser
