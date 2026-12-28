#ifndef NF_TX_CORE_DATE_H
#define NF_TX_CORE_DATE_H

#include <ctime>
#include <optional>
#include <string>

//! Calendar math on day numbers (days since 1970-01-01, proleptic
//! Gregorian): pure integer math, no time zone, no library clock.
namespace DateUtil {

//! The day number of a civil date (Howard Hinnant's days_from_civil).
long long epochDay(int year, int month, int day);

//! The day number of a tm's calendar date (the time of day is ignored).
long long epochDay(const std::tm &t);

//! The seconds since the epoch of UTC parts; parts out of range carry over
//! (timegm, which Windows lacks; it changes nothing in [utc]).
long long utcSeconds(const std::tm &utc);

//! The UTC parts of seconds since the epoch, weekday and day of the year included.
std::tm utcFromSeconds(long long seconds);

//! The device's wall clock now.
std::tm localNow();

//! The civil date of a day number (civil_from_days).
void civilFromEpochDay(long long day, int &year, int &month, int &dayOfMonth);

//! A UTC time as the wall clock in Vienna shows it (CET, CEST from the last
//! Sunday of March to the last Sunday of October, both at 01:00 UTC).
std::tm viennaFromUtc(const std::tm &utc);

//! The same calendar day a year earlier (29 Feb -> 28 Feb).
long long sameDayYearBefore(long long day);

//! Days in the month (leap-year aware); 0 for a month outside 1..12.
int daysInMonth(int year, int month);

//! Strict "YYYY-MM-DD" (four digits, a real calendar day) as a day number.
std::optional<long long> parseIsoDay(const std::string &s);

//! "YYYY-MM-DD" of a day number.
std::string isoDay(long long day);

//! "YYYY-MM-DD" of a civil date.
std::string isoDay(int year, int month, int day);

//! "YYYY-MM" of a year and month.
std::string isoMonth(int year, int month);

//! A running month count (year * 12 + month - 1): consecutive months differ by 1.
inline int monthIndex(int year, int month) { return year * 12 + month - 1; }

} // namespace DateUtil

#endif //NF_TX_CORE_DATE_H
