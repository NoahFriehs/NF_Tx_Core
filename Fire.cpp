#include "Fire.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>

#include "SheetSerde.h"
#include "Util/Date.h"
#include "Util/Text.h"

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
    for (const auto &line: TextUtil::splitRaw(series, '|')) {
        const auto f = SheetSerde::splitLine(line);
        int y = 0, m = 0, d = 0;
        SeriesPoint p{};
        if (f.size() < 4 || f[0] != "R" || !SheetSerde::parseDate(f[1], y, m, d) ||
            !SheetSerde::parseDecimal(f[2], p.value) || !SheetSerde::parseDecimal(f[3], p.flow)) {
            continue;
        }
        p.day = DateUtil::epochDay(y, m, d);
        out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const SeriesPoint &a, const SeriesPoint &b) { return a.day < b.day; });
    return out;
}

//! A past month's euros in today's: grown by the inflation from then to
//! today (a month after today stays as it is).
struct ToToday {
    double inflationPct;
    int todayIdx;   // year * 12 + month (0-based)

    double operator()(double eur, int monthIdx) const {
        if (monthIdx >= todayIdx) return eur;
        return eur * std::pow(1.0 + inflationPct / 100.0, (todayIdx - monthIdx) / 12.0);
    }
};

int monthIdxOfDay(long long day) {
    int y = 0, m = 0, d = 0;
    DateUtil::civilFromEpochDay(day, y, m, d);
    return y * 12 + m - 1;
}

//! The figures every FIRE section reads, in today's euros.
struct Plan {
    const FireSettings &settings;
    double investableEur;
    double expensesYear;    // -1 = unknown
    double fireNumber;      // -1 = unknown
    //! The saving of month t from now (a flat saving loses the inflation).
    const std::vector<double> &saving;
    double realReturn;      // a year, after inflation
    double monthlyGrowth;
    double flatDecay;       // a flat saving's monthly factor (1 = indexed)
    int fireMonths;         // -1 = not within kMaxMonths
    int todayIdx;           // year * 12 + month (0-based)
    int age;                // -1 = no birth year
};

struct Expenses {
    double year = -1.0;
    std::string source = "NONE";
    int months = 0;
};

//! The override, else the latest 12 complete months of spending (at least
//! kMinExpenseMonths; below that NONE with the month count). The month of
//! [todayIdx] still runs: counted as a full one it lowers the figure.
Expenses expensesOf(const FireSettings &settings, const std::vector<SpendRow> &rows, const ToToday &toToday, int todayIdx) {
    Expenses e;
    if (settings.expensesMonthly >= 0.0) {
        e.year = settings.expensesMonthly * 12.0;
        e.source = "MANUAL";
        return e;
    }
    if (rows.empty()) return e;
    int first = 0, last = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const int idx = rows[i].year * 12 + rows[i].month - 1;
        if (i == 0 || idx < first) first = idx;
        if (i == 0 || idx > last) last = idx;
    }
    last = std::min(last, todayIdx - 1);
    if (last < first) return e;
    const int from = std::max(first, last - 11);
    double sum = 0.0;
    for (const auto &r: rows) {
        const int idx = r.year * 12 + r.month - 1;
        if (idx >= from && idx <= last) sum += toToday(r.eur, idx);
    }
    e.months = last - from + 1;
    if (sum > 0.0 && e.months >= kMinExpenseMonths) {
        e.year = sum / e.months * 12.0;
        e.source = "AUTO";
    }
    return e;
}

constexpr long long kMinSavingDays = 30;

//! The monthly saving: the override, else the series' inflow of its last
//! year (at least kMinSavingDays of it).
std::pair<double, std::string> savingsOf(const FireSettings &settings, const std::vector<SeriesPoint> &points,
                                         const ToToday &toToday) {
    if (settings.savingsMonthly >= 0.0) return {settings.savingsMonthly, "MANUAL"};
    if (points.empty()) return {0.0, "NONE"};
    const long long lastDay = points.back().day;
    const long long fromDay = std::max(points.front().day, lastDay - 364);
    // One purchase days ago is no monthly saving: scaled up it would be many times what was paid.
    if (lastDay - fromDay + 1 < kMinSavingDays) return {0.0, "NONE"};
    double inflow = 0.0;
    for (const auto &p: points) {
        if (p.day >= fromDay) inflow += toToday(p.flow, monthIdxOfDay(p.day));
    }
    return {inflow / static_cast<double>(lastDay - fromDay + 1) * 30.4375, "AUTO"};
}

//! The deterministic way: months of compounding plus the saving until the
//! FIRE number is reached; -1 when not within kMaxMonths.
int monthsToFire(double investableEur, double fireNumber, double monthlyGrowth, const std::vector<double> &saving) {
    if (fireNumber <= 0.0) return -1;
    double v = investableEur;
    for (int m = 0; m <= kMaxMonths; ++m) {
        if (v >= fireNumber) return m;
        v = v * monthlyGrowth + saving[m];
    }
    return -1;
}

std::string isoMonthAt(int idx) { return DateUtil::isoMonth(idx / 12, idx % 12 + 1); }

//! Coast FIRE ("CO"): what grows into the FIRE number by the retire age alone.
void coastLine(const Plan &p, std::vector<std::string> &out) {
    if (p.fireNumber <= 0.0 || p.settings.birthYear <= 0 || p.settings.retireAge <= 0) return;
    const int years = std::max(0, p.settings.retireAge - p.age);
    const double coast = p.fireNumber / std::pow(1.0 + p.realReturn, years);
    // The saving that closes the gap by then, on the same monthly
    // compounding as the way above (saving added after each month's growth).
    // A flat saving shrinks by the same factor as its line: the first
    // month's amount scales the whole line.
    const int months = years * 12;
    std::string needed = "-";
    if (months > 0) {
        const double grown = std::pow(p.monthlyGrowth, months);
        const double gap = p.fireNumber - p.investableEur * grown;
        double reach = 0.0;   // what 1 in the first month grows to by then
        for (int t = 0; t < months; ++t) reach += std::pow(p.flatDecay, t) * std::pow(p.monthlyGrowth, months - 1 - t);
        const double perMonth = gap <= 0.0 ? 0.0 : gap / reach;
        needed = SheetSerde::formatCents(perMonth);
    } else if (p.investableEur >= p.fireNumber) {
        needed = SheetSerde::formatCents(0.0);
    }
    out.push_back("CO;" + std::to_string(p.age) + ";" + std::to_string(p.settings.retireAge) + ";" +
                  SheetSerde::formatCents(coast) + ";" + (p.investableEur >= coast ? "1" : "0") + ";" + needed);
}

//! The pot after one month. Drawn down (a negative saving) it ends at 0: no
//! new debt grows at the market's return. A debt it started with stays one.
double potAfter(double pot, double growth, double saving) {
    const double next = pot * growth + saving;
    return pot >= 0.0 && next < 0.0 ? 0.0 : next;
}

//! The yearly projection ("PJ"): the deterministic value and the Monte
//! Carlo's 10/50/90 percentiles plus the share that reached the number.
void projectionLines(const Plan &p, double muMonth, double sigmaMonth, std::vector<std::string> &out) {
    const int horizon = std::min(kMaxYears, std::max(10, p.fireMonths >= 0 ? (p.fireMonths + 11) / 12 + 5 : kMaxYears));
    std::vector<std::vector<double>> atYear(horizon, std::vector<double>(kPaths));
    std::vector<int> reachedBy(horizon, 0);
    Rng rng{0x5EEDF12EULL};
    for (int path = 0; path < kPaths; ++path) {
        double v = p.investableEur;
        bool reached = p.fireNumber > 0.0 && v >= p.fireNumber;
        for (int y = 0; y < horizon; ++y) {
            for (int m = 0; m < 12; ++m) {
                v = potAfter(v, std::exp(muMonth + sigmaMonth * rng.normal()), p.saving[y * 12 + m]);
                if (p.fireNumber > 0.0 && v >= p.fireNumber) reached = true;
            }
            atYear[y][path] = v;
            if (reached) ++reachedBy[y];
        }
    }
    double deterministic = p.investableEur;
    for (int y = 0; y < horizon; ++y) {
        for (int m = 0; m < 12; ++m) deterministic = potAfter(deterministic, p.monthlyGrowth, p.saving[y * 12 + m]);
        auto &values = atYear[y];
        std::sort(values.begin(), values.end());
        out.push_back("PJ;" + std::to_string(y + 1) + ";" + SheetSerde::formatCents(deterministic) + ";" +
                      SheetSerde::formatCents(values[kPaths / 10]) + ";" + SheetSerde::formatCents(values[kPaths / 2]) + ";" +
                      SheetSerde::formatCents(values[kPaths * 9 / 10]) + ";" +
                      (p.fireNumber > 0.0 ? SheetSerde::formatDecimal(reachedBy[y] / static_cast<double>(kPaths))
                                          : "-"));
    }
}

//! The coast date ("CD"): the first month the saving could stop and growth
//! alone still reach the FIRE number by the retire age.
void coastDateLine(const Plan &p, std::vector<std::string> &out) {
    if (p.fireNumber <= 0.0 || p.age < 0 || p.settings.retireAge <= 0) return;
    const int toRetire = (p.settings.retireAge - p.age) * 12;
    std::string coastDate = "-";
    double v = p.investableEur;
    for (int m = 0; m <= std::max(0, toRetire); ++m) {
        if (v * std::pow(p.monthlyGrowth, std::max(0, toRetire - m)) >= p.fireNumber) {
            coastDate = m == 0 ? "now" : isoMonthAt(p.todayIdx + m);
            break;
        }
        v = v * p.monthlyGrowth + p.saving[m];
    }
    out.push_back("CD;" + coastDate);
}

//! After the saving stops ("WD" + yearly "WP"): withdraw the expenses minus the pension.
void withdrawalLines(const Plan &p, double muMonth, double sigmaYear, std::vector<std::string> &out) {
    const FireSettings &settings = p.settings;
    int start = -1;
    if (settings.stopAge > 0) {
        if (p.age >= 0) start = std::max(0, (settings.stopAge - p.age) * 12);
    } else if (settings.stopYear > 0) {
        start = std::max(0, settings.stopYear * 12 + settings.stopMonth - 1 - p.todayIdx);
    }
    if (start < 0) start = p.fireMonths;
    if (p.fireNumber <= 0.0 || start < 0 || start >= kMaxMonths) return;
    int end = p.age >= 0 ? ((settings.endAge > 0 ? settings.endAge : kDefaultEndAge) - p.age) * 12
                         : start + kDefaultPhaseYears * 12;
    end = std::min(std::max(end, start + 12), kMaxMonths);
    const int pensionFrom = settings.pensionMonthly <= 0.0 ? -1
        : settings.pensionAge > 0 && p.age >= 0 ? std::max(start, (settings.pensionAge - p.age) * 12)
        : start;
    auto withdrawal = [&](int t) {
        const double pension = pensionFrom >= 0 && t >= pensionFrom ? settings.pensionMonthly : 0.0;
        return std::max(0.0, p.expensesYear / 12.0 - pension);
    };
    auto monthOf = [&](int t) { return isoMonthAt(p.todayIdx + t); };
    const int years = (end + 11) / 12;
    // The deterministic path, its yearly values and how long it pays in full.
    std::vector<double> deterministicAt(years + 1, 0.0);
    int lasts = -1;
    double v = p.investableEur;
    for (int t = 0; t < years * 12; ++t) {
        if (t < start) {
            v = v * p.monthlyGrowth + p.saving[t];
        } else {
            v = v * p.monthlyGrowth - withdrawal(t);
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
        const double flow = t < start ? p.saving[t] : -withdrawal(t);
        flowsToYearEnd[t / 12 + 1] += flow * std::pow(p.monthlyGrowth, 11 - t % 12);
    }
    const double muYear = muMonth * 12.0;
    std::vector<std::vector<double>> paths(years + 1, std::vector<double>(kPaths, 0.0));
    Rng phaseRng{0x5EEDF12FULL};
    for (int path = 0; path < kPaths; ++path) {
        double pv = p.investableEur;
        for (int y = 1; y <= years; ++y) {
            const bool owed = pv < 0.0 && y * 12 <= start;   // a debt it started with stays one, as in the plain line
            pv = pv * std::exp(muYear + sigmaYear * phaseRng.normal()) + flowsToYearEnd[y];
            if (!owed) pv = std::max(0.0, pv);
            paths[y][path] = pv;
        }
    }
    // Success = still above 0 at the end of the end month's year.
    const int aliveAtEnd = static_cast<int>(std::count_if(paths[years].begin(), paths[years].end(),
                                                          [](double x) { return x > 0.0; }));
    const std::string share = SheetSerde::formatDecimal(aliveAtEnd / static_cast<double>(kPaths));
    out.push_back("WD;" + monthOf(start) + ";" + SheetSerde::formatCents(withdrawal(start) * 12.0) + ";" +
                  (pensionFrom >= 0 ? monthOf(pensionFrom) : "-") + ";" +
                  (lasts >= 0 ? std::to_string(lasts) : "forever") + ";" +
                  (lasts >= 0 ? monthOf(start + lasts) : "-") + ";" + share + ";" + monthOf(end));
    for (int y = 1; y <= years; ++y) {
        auto &values = paths[y];
        const int alive = static_cast<int>(std::count_if(values.begin(), values.end(),
                                                         [](double x) { return x > 0.0; }));
        std::sort(values.begin(), values.end());
        out.push_back("WP;" + std::to_string(y) + ";" + SheetSerde::formatCents(deterministicAt[y]) + ";" +
                      SheetSerde::formatCents(values[kPaths / 10]) + ";" + SheetSerde::formatCents(values[kPaths / 2]) + ";" +
                      SheetSerde::formatCents(values[kPaths * 9 / 10]) + ";" +
                      SheetSerde::formatDecimal(alive / static_cast<double>(kPaths)));
    }
}

//! The actual history ("AH"): each month's last value.
void historyLines(const std::vector<SeriesPoint> &points, const ToToday &toToday, std::vector<std::string> &out) {
    std::map<int, double> monthEnd;
    for (const auto &p: points) monthEnd[monthIdxOfDay(p.day)] = p.value;
    for (const auto &[idx, value]: monthEnd) {
        out.push_back("AH;" + isoMonthAt(idx) + ";" + SheetSerde::formatCents(toToday(value, idx)));
    }
}

} // namespace

namespace Fire {

bool parseLine(const std::string &line, int currentYear, FireSettings &out) {
    const auto f = SheetSerde::splitLine(line);
    if ((f.size() != 8 && f.size() != 13 && f.size() != 14) || f[0] != "FI") return false;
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
    if (f.size() == 14) {
        if (f[13] != "indexed" && f[13] != "flat") return false;
        s.savingsIndexed = f[13] == "indexed";
    }
    out = s;
    return true;
}

std::string lineOf(const FireSettings &s) {
    auto optAge = [](int v) { return v > 0 ? std::to_string(v) : std::string("-"); };
    const std::string stop = s.stopYear > 0 ? DateUtil::isoMonth(s.stopYear, s.stopMonth) : optAge(s.stopAge);
    return "FI;" + SheetSerde::formatDecimal(s.swrPct) + ";" + optDecimal(s.expensesMonthly) + ";" +
           optDecimal(s.savingsMonthly) + ";" + SheetSerde::formatDecimalSigned(s.returnPct) + ";" +
           SheetSerde::formatDecimal(s.volatilityPct) + ";" + optAge(s.birthYear) + ";" + optAge(s.retireAge) + ";" +
           SheetSerde::formatDecimalSigned(s.inflationPct) + ";" +
           (s.pensionMonthly > 0.0 ? SheetSerde::formatDecimal(s.pensionMonthly) : "-") + ";" +
           optAge(s.pensionAge) + ";" + optAge(s.endAge) + ";" + stop + (s.savingsIndexed ? "" : ";flat");
}

std::vector<std::string> compute(const FireSettings &settings, double investableEur,
                                 const std::vector<SpendRow> &rows, const std::string &series,
                                 const std::tm &today) {
    return compute(settings, investableEur, rows, series, today, Flow::Measured());
}

std::vector<std::string> compute(const FireSettings &settings, double investableEur,
                                 const std::vector<SpendRow> &rows, const std::string &series,
                                 const std::tm &today, const Flow::Measured &measured) {
    std::vector<std::string> out{lineOf(settings)};
    const int todayIdx = (today.tm_year + 1900) * 12 + today.tm_mon;
    const ToToday toToday{settings.inflationPct, todayIdx};
    // The measured months in today's euros (hand-made figures without months as they are).
    double measuredExpenses = measured.expensesMonthly;
    double measuredSavings = measured.savingsMonthly;
    if (!measured.monthly.empty()) {
        measuredExpenses = measuredSavings = 0.0;
        for (const auto &m: measured.monthly) {
            measuredExpenses += toToday(m.expenses, m.month);
            measuredSavings += toToday(m.savings, m.month);
        }
        measuredExpenses /= static_cast<double>(measured.monthly.size());
        measuredSavings /= static_cast<double>(measured.monthly.size());
    }
    Expenses expenses = expensesOf(settings, rows, toToday, todayIdx);
    if (measured.valid && settings.expensesMonthly < 0.0 && measuredExpenses > 0.0) {
        expenses.year = measuredExpenses * 12.0;
        expenses.source = "MEASURED";
        expenses.months = measured.months;
    }
    const double fireNumber = expenses.year > 0.0 ? expenses.year / (settings.swrPct / 100.0) : -1.0;
    const auto points = parseSeries(series);
    auto [savingsMonth, savingsSource] = savingsOf(settings, points, toToday);
    if (measured.valid && settings.savingsMonthly < 0.0) {
        savingsMonth = measuredSavings;
        savingsSource = "MEASURED";
    }

    // Monthly compounding plus the saving, in today's euros.
    const double r = (1.0 + settings.returnPct / 100.0) / (1.0 + settings.inflationPct / 100.0) - 1.0;
    const double monthlyGrowth = std::pow(1.0 + r, 1.0 / 12.0);
    const double flatDecay = settings.savingsIndexed ? 1.0 : std::pow(1.0 + settings.inflationPct / 100.0, -1.0 / 12.0);
    // Every horizon below stays within kMaxMonths plus a year's rounding.
    std::vector<double> saving(kMaxMonths + 12);
    for (size_t t = 0; t < saving.size(); ++t) saving[t] = savingsMonth * std::pow(flatDecay, static_cast<double>(t));
    const int fireMonths = monthsToFire(investableEur, fireNumber, monthlyGrowth, saving);
    const Plan plan{settings, investableEur, expenses.year, fireNumber, saving, r, monthlyGrowth, flatDecay, fireMonths,
                    todayIdx, settings.birthYear > 0 ? today.tm_year + 1900 - settings.birthYear : -1};

    out.push_back("FN;" + SheetSerde::formatCents(investableEur) + ";" +
                  (expenses.year > 0.0 ? SheetSerde::formatCents(expenses.year) : "-") + ";" +
                  expenses.source + ";" + std::to_string(expenses.months) + ";" +
                  (fireNumber > 0.0 ? SheetSerde::formatCents(fireNumber) : "-") + ";" +
                  (fireNumber > 0.0 ? SheetSerde::formatDecimalSigned(investableEur / fireNumber) : "-") + ";" +
                  (savingsSource != "NONE" ? SheetSerde::formatCents(savingsMonth) : "-") + ";" + savingsSource + ";" +
                  (fireMonths >= 0 ? std::to_string(fireMonths) : "-") + ";" +
                  (fireMonths >= 0 ? isoMonthAt(todayIdx + fireMonths) : "-"));
    coastLine(plan, out);

    // The Monte Carlo: the arithmetic mean return and spread of a year as a
    // log-normal, split into months.
    const double sigmaYear = std::sqrt(std::log(1.0 + std::pow(settings.volatilityPct / 100.0, 2) /
                                                    std::pow(1.0 + r, 2)));
    const double muMonth = (std::log(1.0 + r) - sigmaYear * sigmaYear / 2.0) / 12.0;
    projectionLines(plan, muMonth, sigmaYear / std::sqrt(12.0), out);
    coastDateLine(plan, out);
    withdrawalLines(plan, muMonth, sigmaYear, out);
    historyLines(points, toToday, out);
    return out;
}

} // namespace Fire
