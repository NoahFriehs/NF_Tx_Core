// SheetSerde: the balance-sheet line format helpers.

#include "SheetSerde.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>

#include "FileLog.h"
#include "Util/Date.h"

// ----------------------------------------------------------------------------
// serde helpers
// ----------------------------------------------------------------------------

namespace SheetSerde {

std::string escapeField(const std::string &s) {
    // The separator before a leading ';' would read as the escape: drop it.
    const size_t start = s.find_first_not_of(';');
    if (start == std::string::npos) return s.empty() ? "" : "-";
    std::string out;
    out.reserve(s.size());
    for (size_t i = start; i < s.size(); ++i) {
        if (s[i] == ';') out += ';';
        out += s[i];
    }
    return out;
}

std::vector<std::string> splitLine(const std::string &line) {
    std::vector<std::string> fields;
    std::string current;
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == ';') {
            if (i + 1 < line.size() && line[i + 1] == ';') {
                current += ';';   // the escape: a literal ';' inside the field
                i++;
                continue;
            }
            fields.push_back(std::move(current));
            current.clear();
        } else {
            current += line[i];
        }
    }
    fields.push_back(std::move(current));
    return fields;
}

bool parseDecimal(const std::string &s, double &out) {
    if (s.empty()) return false;
    std::size_t pos = 0;
    try {
        out = std::stod(s, &pos);
    } catch (...) {
        return false;
    }
    if (pos != s.size() || !std::isfinite(out)) return false;
    return true;
}

bool parseDate(const std::string &s, int &year, int &month, int &day) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    for (int i: {0, 1, 2, 3, 5, 6, 8, 9}) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    year = std::atoi(s.substr(0, 4).c_str());
    month = std::atoi(s.substr(5, 2).c_str());
    day = std::atoi(s.substr(8, 2).c_str());
    if (year < 1000 || year > 9999) return false;
    if (month < 1 || month > 12) return false;
    if (day < 1 || day > DateUtil::daysInMonth(year, month)) return false;
    return true;
}

std::string formatDate(int year, int month, int day) {
    return DateUtil::isoDay(year, month, day);
}

std::string formatDecimal(double v) {
    if (!std::isfinite(v) || v < 0.0) v = 0.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return std::string(buf);
}

std::string formatEntry(double v) {
    if (!std::isfinite(v) || v < 0.0) v = 0.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.15g", v);
    return std::string(buf);
}

std::string formatDecimalSigned(double v) {
    if (!std::isfinite(v)) v = 0.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return std::string(buf);
}

bool parseTimestamp(const std::string &s, int &year, int &month, int &day,
                    int &hour, int &minute, int &second) {
    if (s.size() != 19 || s[4] != '-' || s[7] != '-' || s[10] != 'T' ||
        s[13] != ':' || s[16] != ':')
        return false;
    int y, m, d;
    if (!parseDate(s.substr(0, 10), y, m, d)) return false;
    // The lambda result is a BOOL (not the value: "00" is a valid part).
    auto part = [](const std::string &t, int &out) -> bool {
        if (t[0] < '0' || t[0] > '9' || t[1] < '0' || t[1] > '9') return false;
        out = (t[0] - '0') * 10 + (t[1] - '0');
        return true;
    };
    if (!part(s.substr(11, 2), hour)) return false;
    if (!part(s.substr(14, 2), minute)) return false;
    if (!part(s.substr(17, 2), second)) return false;
    if (hour > 23 || minute > 59 || second > 59) return false;
    year = y;
    month = m;
    day = d;
    return true;
}

std::string formatTimestamp(int year, int month, int day, int hour,
                            int minute, int second) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d", year, month,
                  day, hour, minute, second);
    return std::string(buf);
}

std::string formatCents(double v) {
    return formatDecimalSigned(std::round(v * 100.0) / 100.0);
}

bool parseIntIn(const std::string &s, int lo, int hi, int &out) {
    int v = 0;
    try {
        size_t used = 0;
        v = std::stoi(s, &used);
        if (used != s.size()) return false;
    } catch (const std::exception &) {
        return false;
    }
    if (v < lo || v > hi) return false;
    out = v;
    return true;
}

std::tm todayWallClock() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    return tm;
}

} // namespace SheetSerde
