#include "Fire.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>

#include "BalanceSheet.h"

namespace {

constexpr int kMaxMonths = 1200;
// Fewer months of card spending extrapolate one quiet or busy month to a year.
constexpr int kMinExpenseMonths = 3;
constexpr int kPaths = 1000;
constexpr int kMaxYears = 50;

std::string optDecimal(double v) {
    return v < 0.0 ? "-" : SheetSerde::formatDecimal(v);
}

bool parseOptDecimal(const std::string &s, double &out) {
    if (s == "-") {
        out = -1.0;
        return true;
    }
    return SheetSerde::parseDecimal(s, out) && out >= 0.0;
}

bool parseOptInt(const std::string &s, int lo, int hi, int &out) {
    if (s == "-") {
        out = 0;
        return true;
    }
    double d = 0.0;
    if (!SheetSerde::parseDecimal(s, d) || d != std::floor(d) || d < lo || d > hi) return false;
    out = static_cast<int>(d);
    return true;
}

std::string money(double v) {
    return SheetSerde::formatDecimalSigned(std::round(v * 100.0) / 100.0);
}

std::string monthText(int year, int month) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%04d-%02d", year, month);
    return buf;
}

// splitmix64 + Box-Muller: the standard library's distributions differ
// between libstdc++ and libc++, this gives the same numbers everywhere.
struct Rng {
    uint64_t state;

    uint64_t next() {
        uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    // (0, 1]: never 0, so the log below stays finite.
    double uniform() { return (static_cast<double>(next() >> 11) + 1.0) / 9007199254740992.0; }

    double normal() {
        if (hasSpare) {
            hasSpare = false;
            return spare;
        }
        const double r = std::sqrt(-2.0 * std::log(uniform()));
        const double theta = 6.283185307179586 * uniform();
        spare = r * std::sin(theta);
        hasSpare = true;
        return r * std::cos(theta);
    }

    bool hasSpare = false;
    double spare = 0.0;
};

struct SeriesPoint {
    long long day;
    double value;
    double flow;
};

std::vector<SeriesPoint> parseSeries(const std::string &series) {
    std::vector<SeriesPoint> out;
    std::size_t start = 0;
    while (start < series.size()) {
        std::size_t bar = series.find('|', start);
        const std::string line = series.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
        start = bar == std::string::npos ? series.size() : bar + 1;
        const auto f = SheetSerde::splitLine(line);
        int y = 0, m = 0, d = 0;
        SeriesPoint p{};
        if (f.size() < 4 || f[0] != "R" || !SheetSerde::parseDate(f[1], y, m, d) ||
            !SheetSerde::parseDecimal(f[2], p.value) || !SheetSerde::parseDecimal(f[3], p.flow)) {
            continue;
        }
        p.day = Spending::epochDay(y, m, d);
        out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const SeriesPoint &a, const SeriesPoint &b) { return a.day < b.day; });
    return out;
}

} // namespace

namespace Fire {

bool parseLine(const std::string &line, int currentYear, FireSettings &out) {
    const auto f = SheetSerde::splitLine(line);
    if (f.size() != 8 || f[0] != "FI") return false;
    FireSettings s;
    if (!SheetSerde::parseDecimal(f[1], s.swrPct) || s.swrPct <= 0.0 || s.swrPct > 20.0) return false;
    if (!parseOptDecimal(f[2], s.expensesMonthly) || !parseOptDecimal(f[3], s.savingsMonthly)) return false;
    if (!SheetSerde::parseDecimal(f[4], s.realReturnPct) || s.realReturnPct < -10.0 || s.realReturnPct > 20.0) {
        return false;
    }
    if (!SheetSerde::parseDecimal(f[5], s.volatilityPct) || s.volatilityPct < 0.0 || s.volatilityPct > 60.0) {
        return false;
    }
    if (!parseOptInt(f[6], 1900, currentYear, s.birthYear) || !parseOptInt(f[7], 30, 100, s.retireAge)) return false;
    out = s;
    return true;
}

std::string lineOf(const FireSettings &s) {
    return "FI;" + SheetSerde::formatDecimal(s.swrPct) + ";" + optDecimal(s.expensesMonthly) + ";" +
           optDecimal(s.savingsMonthly) + ";" + SheetSerde::formatDecimalSigned(s.realReturnPct) + ";" +
           SheetSerde::formatDecimal(s.volatilityPct) + ";" +
           (s.birthYear > 0 ? std::to_string(s.birthYear) : "-") + ";" +
           (s.retireAge > 0 ? std::to_string(s.retireAge) : "-");
}

std::vector<std::string> compute(const FireSettings &settings, double investableEur,
                                 const std::vector<SpendRow> &rows, const std::string &series,
                                 const std::tm &today) {
    std::vector<std::string> out{lineOf(settings)};

    // -- Expenses: the override, else the latest 12 months of spending
    //    (at least kMinExpenseMonths; below that NONE with the month count).
    double expensesYear = -1.0;
    std::string expenseSource = "NONE";
    int expenseMonths = 0;
    if (settings.expensesMonthly >= 0.0) {
        expensesYear = settings.expensesMonthly * 12.0;
        expenseSource = "MANUAL";
    } else if (!rows.empty()) {
        int first = 0, last = 0;
        for (size_t i = 0; i < rows.size(); ++i) {
            const int idx = rows[i].year * 12 + rows[i].month - 1;
            if (i == 0 || idx < first) first = idx;
            if (i == 0 || idx > last) last = idx;
        }
        const int from = std::max(first, last - 11);
        double sum = 0.0;
        for (const auto &r: rows) {
            const int idx = r.year * 12 + r.month - 1;
            if (idx >= from && idx <= last) sum += r.eur;
        }
        expenseMonths = last - from + 1;
        if (sum > 0.0 && expenseMonths >= kMinExpenseMonths) {
            expensesYear = sum / expenseMonths * 12.0;
            expenseSource = "AUTO";
        }
    }
    const double fireNumber = expensesYear > 0.0 ? expensesYear / (settings.swrPct / 100.0) : -1.0;

    // -- Saving: the override, else the series' inflow of its last year.
    const auto points = parseSeries(series);
    double savingsMonth = 0.0;
    std::string savingsSource = "NONE";
    if (settings.savingsMonthly >= 0.0) {
        savingsMonth = settings.savingsMonthly;
        savingsSource = "MANUAL";
    } else if (!points.empty()) {
        const long long lastDay = points.back().day;
        const long long fromDay = std::max(points.front().day, lastDay - 364);
        double inflow = 0.0;
        for (const auto &p: points) {
            if (p.day >= fromDay) inflow += p.flow;
        }
        savingsMonth = inflow / static_cast<double>(lastDay - fromDay + 1) * 30.4375;
        savingsSource = "AUTO";
    }

    // -- The deterministic way: monthly compounding plus the saving.
    const double r = settings.realReturnPct / 100.0;
    const double monthlyGrowth = std::pow(1.0 + r, 1.0 / 12.0);
    int fireMonths = -1;
    if (fireNumber > 0.0) {
        double v = investableEur;
        for (int m = 0; m <= kMaxMonths; ++m) {
            if (v >= fireNumber) {
                fireMonths = m;
                break;
            }
            v = v * monthlyGrowth + savingsMonth;
        }
    }
    std::string fireMonthText = "-";
    if (fireMonths >= 0) {
        const int idx = (today.tm_year + 1900) * 12 + today.tm_mon + fireMonths;
        fireMonthText = monthText(idx / 12, idx % 12 + 1);
    }
    out.push_back("FN;" + money(investableEur) + ";" + (expensesYear > 0.0 ? money(expensesYear) : "-") + ";" +
                  expenseSource + ";" + std::to_string(expenseMonths) + ";" +
                  (fireNumber > 0.0 ? money(fireNumber) : "-") + ";" +
                  (fireNumber > 0.0 ? SheetSerde::formatDecimalSigned(investableEur / fireNumber) : "-") + ";" +
                  (savingsSource != "NONE" ? money(savingsMonth) : "-") + ";" + savingsSource + ";" +
                  (fireMonths >= 0 ? std::to_string(fireMonths) : "-") + ";" + fireMonthText);

    // -- Coast FIRE: what grows into the FIRE number by the retire age alone.
    if (fireNumber > 0.0 && settings.birthYear > 0 && settings.retireAge > 0) {
        const int age = today.tm_year + 1900 - settings.birthYear;
        const int years = std::max(0, settings.retireAge - age);
        const double coast = fireNumber / std::pow(1.0 + r, years);
        // The saving that closes the gap by then, on the same monthly
        // compounding as the way above (saving added after each month's growth).
        const int months = years * 12;
        std::string needed = "-";
        if (months > 0) {
            const double grown = std::pow(monthlyGrowth, months);
            const double gap = fireNumber - investableEur * grown;
            const double perMonth = gap <= 0.0 ? 0.0
                : monthlyGrowth == 1.0 ? gap / months
                : gap * (monthlyGrowth - 1.0) / (grown - 1.0);
            needed = money(perMonth);
        } else if (investableEur >= fireNumber) {
            needed = money(0.0);
        }
        out.push_back("CO;" + std::to_string(age) + ";" + std::to_string(settings.retireAge) + ";" +
                      money(coast) + ";" + (investableEur >= coast ? "1" : "0") + ";" + needed);
    }

    // -- Monte Carlo: the arithmetic mean return and spread of a year as a
    // log-normal, split into months.
    const int horizon = std::min(kMaxYears, std::max(10, fireMonths >= 0 ? (fireMonths + 11) / 12 + 5 : kMaxYears));
    const double sigmaYear = std::sqrt(std::log(1.0 + std::pow(settings.volatilityPct / 100.0, 2) /
                                                    std::pow(1.0 + r, 2)));
    const double muMonth = (std::log(1.0 + r) - sigmaYear * sigmaYear / 2.0) / 12.0;
    const double sigmaMonth = sigmaYear / std::sqrt(12.0);
    std::vector<std::vector<double>> atYear(horizon, std::vector<double>(kPaths));
    std::vector<int> reachedBy(horizon, 0);
    Rng rng{0x5EEDF12EULL};
    for (int p = 0; p < kPaths; ++p) {
        double v = investableEur;
        bool reached = fireNumber > 0.0 && v >= fireNumber;
        for (int y = 0; y < horizon; ++y) {
            for (int m = 0; m < 12; ++m) {
                v = v * std::exp(muMonth + sigmaMonth * rng.normal()) + savingsMonth;
                if (fireNumber > 0.0 && v >= fireNumber) reached = true;
            }
            atYear[y][p] = v;
            if (reached) ++reachedBy[y];
        }
    }
    double deterministic = investableEur;
    for (int y = 0; y < horizon; ++y) {
        for (int m = 0; m < 12; ++m) deterministic = deterministic * monthlyGrowth + savingsMonth;
        auto &values = atYear[y];
        std::sort(values.begin(), values.end());
        out.push_back("PJ;" + std::to_string(y + 1) + ";" + money(deterministic) + ";" +
                      money(values[kPaths / 10]) + ";" + money(values[kPaths / 2]) + ";" +
                      money(values[kPaths * 9 / 10]) + ";" +
                      (fireNumber > 0.0 ? SheetSerde::formatDecimal(reachedBy[y] / static_cast<double>(kPaths))
                                        : "-"));
    }

    // -- The actual history: each month's last value.
    std::map<std::string, double> monthEnd;
    for (const auto &p: points) {
        int y = 0, m = 0, d = 0;
        Spending::civilFromEpochDay(p.day, y, m, d);
        monthEnd[monthText(y, m)] = p.value;
    }
    for (const auto &[month, value]: monthEnd) out.push_back("AH;" + month + ";" + money(value));
    return out;
}

} // namespace Fire
