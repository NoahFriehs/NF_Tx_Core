#include "Date.h"

#include <cstdio>
#include <cstdlib>

namespace DateUtil {

long long epochDay(int year, int month, int day) {
    year -= month <= 2;
    const long long era = (year >= 0 ? year : year - 399) / 400;
    const auto yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

long long epochDay(const std::tm &t) {
    return epochDay(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

void civilFromEpochDay(long long z, int &year, int &month, int &dayOfMonth) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    dayOfMonth = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    year = static_cast<int>(yoe) + static_cast<int>(era * 400) + (month <= 2);
}

long long utcSeconds(const std::tm &utc) {
    // The month carries into the year first: days and seconds then only add up.
    const long long months = (utc.tm_year + 1900LL) * 12 + utc.tm_mon;
    const long long year = months >= 0 ? months / 12 : (months - 11) / 12;
    const long long day = epochDay(static_cast<int>(year), static_cast<int>(months - year * 12) + 1, 1) + utc.tm_mday - 1;
    return day * 86400 + utc.tm_hour * 3600LL + utc.tm_min * 60LL + utc.tm_sec;
}

std::tm utcFromSeconds(long long seconds) {
    const long long day = seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
    const auto rest = static_cast<int>(seconds - day * 86400);
    int y = 0, m = 0, d = 0;
    civilFromEpochDay(day, y, m, d);
    std::tm out{};
    out.tm_year = y - 1900;
    out.tm_mon = m - 1;
    out.tm_mday = d;
    out.tm_hour = rest / 3600;
    out.tm_min = rest / 60 % 60;
    out.tm_sec = rest % 60;
    // Day 0 was a Thursday.
    out.tm_wday = static_cast<int>(((day + 4) % 7 + 7) % 7);
    out.tm_yday = static_cast<int>(day - epochDay(y, 1, 1));
    return out;
}

std::tm localNow() {
    const std::time_t t = std::time(nullptr);
    std::tm out{};
#ifdef _WIN32
    localtime_s(&out, &t);
#else
    localtime_r(&t, &out);
#endif
    return out;
}

std::tm viennaFromUtc(const std::tm &utc) {
    const int year = utc.tm_year + 1900;
    // 01:00 UTC on the month's last Sunday, in hours since the epoch (day 0 was a Thursday).
    const auto change = [year](int month) {
        const long long last = epochDay(year, month, 31);
        return (last - (last + 4) % 7) * 24 + 1;
    };
    const long long hour = epochDay(utc) * 24 + utc.tm_hour;
    const long long local = hour + (hour >= change(3) && hour < change(10) ? 2 : 1);
    int y = 0, m = 0, d = 0;
    civilFromEpochDay(local / 24, y, m, d);
    std::tm out = utc;
    out.tm_year = y - 1900;
    out.tm_mon = m - 1;
    out.tm_mday = d;
    out.tm_hour = static_cast<int>(local % 24);
    return out;
}

long long sameDayYearBefore(long long day) {
    int y = 0, m = 0, d = 0;
    civilFromEpochDay(day, y, m, d);
    return epochDay(y - 1, m, (m == 2 && d == 29) ? 28 : d);
}

int daysInMonth(int year, int month) {
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    int d = days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) d = 29;
    return d;
}

std::optional<long long> parseIsoDay(const std::string &s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return std::nullopt;
    for (int i: {0, 1, 2, 3, 5, 6, 8, 9})
        if (s[i] < '0' || s[i] > '9') return std::nullopt;
    const int y = std::atoi(s.substr(0, 4).c_str());
    const int m = std::atoi(s.substr(5, 2).c_str());
    const int d = std::atoi(s.substr(8, 2).c_str());
    if (d < 1 || d > daysInMonth(y, m)) return std::nullopt;
    return epochDay(y, m, d);
}

std::string isoDay(long long day) {
    int y = 0, m = 0, d = 0;
    civilFromEpochDay(day, y, m, d);
    return isoDay(y, m, d);
}

std::string isoDay(int year, int month, int day) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
    return buf;
}

std::string isoMonth(int year, int month) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d", year, month);
    return buf;
}

} // namespace DateUtil
