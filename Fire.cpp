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
// The older settings line held a real return; it loads at this inflation.
constexpr double kDefaultInflationPct = 2.0;
// The withdrawal horizon without a birth year.
constexpr int kDefaultPhaseYears = 50;
constexpr int kDefaultEndAge = 100;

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
    if ((f.size() != 8 && f.size() != 13) || f[0] != "FI") return false;
    FireSettings s;
    if (!SheetSerde::parseDecimal(f[1], s.swrPct) || s.swrPct <= 0.0 || s.swrPct > 20.0) return false;
    if (!parseOptDecimal(f[2], s.expensesMonthly) || !parseOptDecimal(f[3], s.savingsMonthly)) return false;
    double returnPct = 0.0;
    if (!SheetSerde::parseDecimal(f[4], returnPct)) return false;
    if (!SheetSerde::parseDecimal(f[5], s.volatilityPct) || s.volatilityPct < 0.0 || s.volatilityPct > 60.0) {
        return false;
    }
    if (!parseOptInt(f[6], 1900, currentYear, s.birthYear) || !parseOptInt(f[7], 30, 100, s.retireAge)) return false;
    if (f.size() == 8) {
        // A real return: keep it exact at the default inflation.
        if (returnPct < -10.0 || returnPct > 20.0) return false;
        const double nominal = ((1.0 + returnPct / 100.0) * (1.0 + kDefaultInflationPct / 100.0) - 1.0) * 100.0;
        s.returnPct = std::round(nominal * 1e9) / 1e9;
        s.inflationPct = kDefaultInflationPct;
        out = s;
        return true;
    }
    if (returnPct < -10.0 || returnPct > 25.0) return false;
    s.returnPct = returnPct;
    if (!SheetSerde::parseDecimal(f[8], s.inflationPct) || s.inflationPct < -5.0 || s.inflationPct > 20.0) {
        return false;
    }
    if (!parseOptDecimal(f[9], s.pensionMonthly)) return false;
    s.pensionMonthly = std::max(0.0, s.pensionMonthly);
    if (!parseOptInt(f[10], 30, 100, s.pensionAge) || !parseOptInt(f[11], 50, 120, s.endAge)) return false;
    const std::string &stop = f[12];
    if (stop.size() == 7 && stop[4] == '-') {
        int y = 0, m = 0, d = 0;
        if (!SheetSerde::parseDate(stop + "-01", y, m, d) || y < 1900 || y > 2200) return false;
        s.stopYear = y;
        s.stopMonth = m;
    } else if (!parseOptInt(stop, 30, 100, s.stopAge)) {
        return false;
    }
    out = s;
    return true;
}

std::string lineOf(const FireSettings &s) {
    auto optAge = [](int v) { return v > 0 ? std::to_string(v) : std::string("-"); };
    const std::string stop = s.stopYear > 0 ? monthText(s.stopYear, s.stopMonth) : optAge(s.stopAge);
    return "FI;" + SheetSerde::formatDecimal(s.swrPct) + ";" + optDecimal(s.expensesMonthly) + ";" +
           optDecimal(s.savingsMonthly) + ";" + SheetSerde::formatDecimalSigned(s.returnPct) + ";" +
           SheetSerde::formatDecimal(s.volatilityPct) + ";" + optAge(s.birthYear) + ";" + optAge(s.retireAge) + ";" +
           SheetSerde::formatDecimalSigned(s.inflationPct) + ";" +
           (s.pensionMonthly > 0.0 ? SheetSerde::formatDecimal(s.pensionMonthly) : "-") + ";" +
           optAge(s.pensionAge) + ";" + optAge(s.endAge) + ";" + stop;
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

    // -- The deterministic way: monthly compounding plus the saving, in
    //    today's euros.
    const double r = (1.0 + settings.returnPct / 100.0) / (1.0 + settings.inflationPct / 100.0) - 1.0;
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

    const int todayIdx = (today.tm_year + 1900) * 12 + today.tm_mon;
    const int age = settings.birthYear > 0 ? today.tm_year + 1900 - settings.birthYear : -1;

    // -- Coast date: the first month the saving could stop and growth alone
    //    still reach the FIRE number by the retire age.
    if (fireNumber > 0.0 && age >= 0 && settings.retireAge > 0) {
        const int toRetire = (settings.retireAge - age) * 12;
        std::string coastDate = "-";
        double v = investableEur;
        for (int m = 0; m <= std::max(0, toRetire); ++m) {
            if (v * std::pow(monthlyGrowth, std::max(0, toRetire - m)) >= fireNumber) {
                coastDate = m == 0 ? "now" : monthText((todayIdx + m) / 12, (todayIdx + m) % 12 + 1);
                break;
            }
            v = v * monthlyGrowth + savingsMonth;
        }
        out.push_back("CD;" + coastDate);
    }

    // -- After the saving stops: withdraw the expenses minus the pension.
    int start = -1;
    if (settings.stopAge > 0) {
        if (age >= 0) start = std::max(0, (settings.stopAge - age) * 12);
    } else if (settings.stopYear > 0) {
        start = std::max(0, settings.stopYear * 12 + settings.stopMonth - 1 - todayIdx);
    }
    if (start < 0) start = fireMonths;
    if (fireNumber > 0.0 && start >= 0 && start < kMaxMonths) {
        int end = age >= 0 ? ((settings.endAge > 0 ? settings.endAge : kDefaultEndAge) - age) * 12
                           : start + kDefaultPhaseYears * 12;
        end = std::min(std::max(end, start + 12), kMaxMonths);
        const int pensionFrom = settings.pensionMonthly <= 0.0 ? -1
            : settings.pensionAge > 0 && age >= 0 ? std::max(start, (settings.pensionAge - age) * 12)
            : start;
        auto withdrawal = [&](int t) {
            const double pension = pensionFrom >= 0 && t >= pensionFrom ? settings.pensionMonthly : 0.0;
            return std::max(0.0, expensesYear / 12.0 - pension);
        };
        auto monthOf = [&](int t) { return monthText((todayIdx + t) / 12, (todayIdx + t) % 12 + 1); };
        const int years = (end + 11) / 12;
        // The deterministic path, its yearly values and how long it pays in full.
        std::vector<double> deterministicAt(years + 1, 0.0);
        int lasts = -1;
        double v = investableEur;
        for (int t = 0; t < years * 12; ++t) {
            if (t < start) {
                v = v * monthlyGrowth + savingsMonth;
            } else {
                v = v * monthlyGrowth - withdrawal(t);
                if (v < 0.0) {
                    if (lasts < 0 && t < end) lasts = t - start;
                    v = 0.0;
                }
            }
            if ((t + 1) % 12 == 0) deterministicAt[(t + 1) / 12] = v;
        }
        // The Monte Carlo of the same model on its own stream (the PJ lines
        // stay as they were), in yearly steps: up to 100 years x 1000 paths
        // run on the core thread at every FIRE refresh. A year's random
        // growth is the sum of its twelve monthly ones; its saving or
        // withdrawals grow to the year end at the mean rate (exact without a
        // spread). A pot that runs dry in a year ends it at 0.
        std::vector<double> flowsToYearEnd(years + 1, 0.0);
        for (int t = 0; t < years * 12; ++t) {
            const double flow = t < start ? savingsMonth : -withdrawal(t);
            flowsToYearEnd[t / 12 + 1] += flow * std::pow(monthlyGrowth, 11 - t % 12);
        }
        const double muYear = muMonth * 12.0;
        std::vector<std::vector<double>> paths(years + 1, std::vector<double>(kPaths, 0.0));
        Rng phaseRng{0x5EEDF12FULL};
        for (int p = 0; p < kPaths; ++p) {
            double pv = investableEur;
            for (int y = 1; y <= years; ++y) {
                pv = std::max(0.0, pv * std::exp(muYear + sigmaYear * phaseRng.normal()) + flowsToYearEnd[y]);
                paths[y][p] = pv;
            }
        }
        // Success = still above 0 at the end of the end month's year.
        const int aliveAtEnd = static_cast<int>(std::count_if(paths[years].begin(), paths[years].end(),
                                                              [](double x) { return x > 0.0; }));
        const std::string share = SheetSerde::formatDecimal(aliveAtEnd / static_cast<double>(kPaths));
        out.push_back("WD;" + monthOf(start) + ";" + money(withdrawal(start) * 12.0) + ";" +
                      (pensionFrom >= 0 ? monthOf(pensionFrom) : "-") + ";" +
                      (lasts >= 0 ? std::to_string(lasts) : "forever") + ";" +
                      (lasts >= 0 ? monthOf(start + lasts) : "-") + ";" + share + ";" + monthOf(end));
        for (int y = 1; y <= years; ++y) {
            auto &values = paths[y];
            const int alive = static_cast<int>(std::count_if(values.begin(), values.end(),
                                                             [](double x) { return x > 0.0; }));
            std::sort(values.begin(), values.end());
            out.push_back("WP;" + std::to_string(y) + ";" + money(deterministicAt[y]) + ";" +
                          money(values[kPaths / 10]) + ";" + money(values[kPaths / 2]) + ";" +
                          money(values[kPaths * 9 / 10]) + ";" +
                          SheetSerde::formatDecimal(alive / static_cast<double>(kPaths)));
        }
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
