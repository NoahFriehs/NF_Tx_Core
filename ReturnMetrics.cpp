#include "ReturnMetrics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "FileLog.h"
#include "Util/Date.h"
#include "Util/Text.h"

namespace {

//! 365-day geometric annualization (the day-count convention).
constexpr double kYearDays = 365.0;
//! Windows shorter than this never emit a percentage (noise, not
//! signal - the no-silent-figures rule of the display).
constexpr long long kMinSpanDays = 30;
//! The MWR bisection bracket (window rate) and its iteration count:
//! far tighter than the four-decimal display needs, and a bisection has
//! no Newton-mode divergence. The upper end grows tenfold up to kRateMax
//! until the sign changes: a gain on a late deposit, carried back over
//! years, is a huge WINDOW rate and an ordinary yearly one.
constexpr double kRateLo = -0.999;
constexpr double kRateHi = 10.0;
constexpr double kRateMax = 1e12;
constexpr int kRootIters = 120;
//! More unvalued periods than this share of the window (V_{t-1} <= 0:
//! missing prices or an incomplete export) and neither metric is backed.
constexpr double kMaxUnvaluedShare = 0.25;

const char *kTag = "ReturnMetrics";

//! Full-token double parse: the whole token must be consumed and the
//! value finite (no trailing garbage, no inf/nan).
bool parseDouble(const std::string &token, double *out) {
    if (token.empty()) return false;
    char *end = nullptr;
    const double v = std::strtod(token.c_str(), &end);
    if (end != token.c_str() + token.size() || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

//! Signed four-decimal format without a negative zero (the display
//! would read "-0.0000" as a loss).
std::string fmt4(double v) {
    if (v > -0.00005 && v < 0.00005) v = 0.0;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    return std::string(buf);
}

//! One parsed input line: the day number + the priced value and the
//! net external flow of that day.
struct DayLine {
    long long day;
    double value;
    double flow;
    //! The benchmark's EUR close of the day; <= 0 = none given.
    double benchmark;
    //! Everything was sold (on this day or before) and nothing bought since:
    //! a value of 0 that is no missing price.
    bool closed = false;
    //! What was paid in that day, sales aside; < 0 = not told (the net flow stands in).
    double paidIn = -1.0;
    //! The caller says nothing was held at the day's end.
    bool empty = false;
};

//! Below half a cent nothing is held.
constexpr double kNothing = 0.005;

//! Marks the closed days and drops those after the last sale: the figures
//! are those of the time something was held.
void markClosed(std::vector<DayLine> &days) {
    bool closed = false;
    for (DayLine &d: days) {
        if (d.empty) closed = true;
        else if (d.value > kNothing) closed = false;
        else if (d.flow < 0.0) closed = true;
        else if (d.flow > 0.0) closed = false;
        d.closed = closed;
    }
    while (days.size() > 1 && days.back().closed && days[days.size() - 2].closed && days.back().flow == 0.0) days.pop_back();
}

//! [priceReturn]: the series is one asset, its TWR the asset's own price
//! change, whatever was paid in.
std::string metricLines(const std::vector<DayLine> &days, const std::string &twrName,
                        const std::string &mwrName, bool priceReturn = false);

} // namespace

std::string ReturnMetrics::compute(const std::string &series) {
    // Parse + collect the valid lines. The input is built by the caller
    // (well formed by contract); a malformed line is skipped and logged
    // so a builder regression stays visible instead of crashing the
    // metric.
    std::vector<DayLine> lines;
    std::istringstream in(series);
    std::string raw;
    while (std::getline(in, raw)) {
        if (!raw.empty() && raw.back() == '\r') raw.pop_back(); // CRLF-safe
        if (raw.empty()) continue;
        std::vector<std::string> f = TextUtil::splitRaw(raw, ';');
        // "C<paid in>" at the end: nothing was held when the day ended.
        double paidIn = -1.0;
        const bool empty = f.size() > 4 && f.back().rfind('C', 0) == 0 && parseDouble(f.back().substr(1), &paidIn);
        if (empty) f.pop_back();
        // The day: strict "YYYY-MM-DD", calendar-checked (2023-02-30 is rejected).
        const std::optional<long long> day =
                (f.size() == 4 || f.size() == 5) && f[0] == "R" ? DateUtil::parseIsoDay(f[1]) : std::nullopt;
        DayLine line{-1, 0.0, 0.0, 0.0};
        if (!day || !parseDouble(f[2], &line.value) || !parseDouble(f[3], &line.flow) ||
            (f.size() == 5 && f[4] != "-" && !parseDouble(f[4], &line.benchmark))) {
            FileLog::w(kTag, "Ignoring malformed return-series line: " + raw);
            continue;
        }
        line.day = *day;
        line.empty = empty;
        line.paidIn = paidIn;
        lines.push_back(line);
    }
    if (lines.empty()) return {};

    // Chronological order (the line contract is one line per calendar
    // day; a repeated day keeps its FIRST line - defensive only).
    std::vector<size_t> order(lines.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return lines[a].day < lines[b].day;
    });
    std::vector<DayLine> days;
    days.reserve(lines.size());
    for (size_t i: order)
        if (days.empty() || lines[i].day != days.back().day)
            days.push_back(lines[i]);

    markClosed(days);
    std::string result = metricLines(days, "TWR", "MWR");

    // The window's profit in EUR: the end value minus the start value and
    // every later flow - plain arithmetic, no guard (a short window still
    // has a well-defined money result).
    double pnl = days.back().value - days.front().value;
    for (size_t i = 1; i < days.size(); i++) pnl -= days[i].flow;
    char pnlBuf[48];
    std::snprintf(pnlBuf, sizeof(pnlBuf), "%.2f", std::fabs(pnl) < 0.005 ? 0.0 : pnl);
    result += std::string("\nPNL;") + pnlBuf;

    // The public-market equivalent: the same flows put into (or taken out
    // of) the benchmark at its close of the day. Its TWR is the
    // benchmark's own price return over the window; its MWR is what the
    // portfolio's money would have earned there - the fair comparison
    // for the portfolio's MWR. A day without a close carries the last
    // one; a window whose first day has none gets no benchmark lines.
    if (days.front().benchmark > 0.0) {
        std::vector<DayLine> pme;
        pme.reserve(days.size());
        double units = 0.0;
        double price = days.front().benchmark;
        for (size_t i = 0; i < days.size(); i++) {
            if (days[i].benchmark > 0.0) price = days[i].benchmark;
            // The first line's value is the starting position, all of it
            // money put in; later lines add their day's flow.
            units += (i == 0 ? days[i].value : days[i].flow) / price;
            pme.push_back({days[i].day, units * price, days[i].flow, price});
        }
        result += "\n" + metricLines(pme, "BTWR", "BMWR", true);
    }
    return result;
}

namespace {

std::string metricLines(const std::vector<DayLine> &days, const std::string &twrName,
                        const std::string &mwrName, bool priceReturn) {
    const long long spanDays = days.back().day - days.front().day;
    const size_t n = days.size();

    // ---- TWR ---------------------------------------------------------
    // R_t = (V_t - V_{t-1} - CF_t) / (V_{t-1} + max(CF_t, 0)): the gain over
    // the money that worked in the period, what was there plus what was paid
    // in. Over V_{t-1} alone, a large payment into a small pot turned a small
    // loss into a huge one. The chart's title computes the same. A period
    // that starts at
    // V_{t-1} <= 0 has no meaningful denominator and is skipped - the
    // count is reported in the line, never hidden. TWR = prod(1 + R_t)
    // - 1, annualized with the 365-geometric over the real span.
    size_t periods = 0;
    size_t skipped = 0;
    double product = 1.0;
    for (size_t i = 1; i < n; i++) {
        double paidIn = priceReturn ? 0.0 : std::max(days[i].flow, 0.0);
        if (days[i - 1].closed) {
            // Bought after nothing was held: the spread and fee are a loss of the money paid.
            if (paidIn <= 0.0 || days[i].closed) continue;
            periods++;
            product *= (days[i].value - days[i].flow + paidIn) / paidIn;
            continue;
        }
        if (days[i - 1].value <= 0.0) {
            skipped++;
            continue;
        }
        periods++;
        // Everything sold on a day that also bought: the money that worked is
        // all that was paid in, not what the sales left of it.
        if (days[i].empty && !priceReturn) paidIn = std::max(paidIn, days[i].paidIn);
        product *= (days[i].value - days[i].flow + paidIn) / (days[i - 1].value + paidIn); // 1 + R_t
    }
    // The valuation guard: a negative portfolio value (negative balances
    // from a partial export) or a window mostly without a valuation backs
    // no return figure - both metrics are marked with the VALUATION reason.
    // A residue below zero (a sold-out wallet left at -0.000001) is no
    // partial export: up to 0.01 % of the window's peak it counts as nothing.
    double peak = 0.0;
    for (const auto &d: days) peak = std::max(peak, d.value);
    const double residue = std::max(kNothing, peak * 1e-4);
    const bool negativeValue =
            std::any_of(days.begin(), days.end(), [&](const DayLine &d) { return d.value < -residue; });
    const bool mostlyUnvalued =
            n > 1 && static_cast<double>(skipped) > kMaxUnvaluedShare * static_cast<double>(n - 1);
    const bool valuationGap = negativeValue || mostlyUnvalued;

    std::string twrLine;
    if (spanDays < kMinSpanDays || periods == 0) {
        twrLine = twrName + ";INSUFFICIENT;" + std::to_string(periods) + ";" + std::to_string(skipped);
    } else if (valuationGap) {
        twrLine = twrName + ";INSUFFICIENT;" + std::to_string(periods) + ";" + std::to_string(skipped) + ";VALUATION";
    } else {
        const double absReturn = product - 1.0;
        std::string ann;
        if (product > 0.0)
            ann = fmt4(std::pow(product, kYearDays / static_cast<double>(spanDays)) - 1.0);
        else if (product == 0.0)
            ann = "-1.0000"; // total loss over the window - defined, not marked
        else
            ann = "-"; // base < 0: no real 365-geometric, the absolute stays
        twrLine = twrName + ";" + fmt4(absReturn) + ";" + ann + ";" +
                  std::to_string(periods) + ";" + std::to_string(skipped);
    }

    // ---- MWR / IRR ---------------------------------------------------
    // Window rate r (x = 1 + r): the initial value and every post-start
    // flow are grown to the end of the window and must rebuild the end
    // value,
    //   f(x) = V_end - V_0*x - sum_{i>=1} CF_i * x^((d_end - d_i)/D) = 0,
    // D = the window's calendar days. A flow ON the inception line is
    // not in the sum: V_0 already values it (the position after that
    // day's flows IS V_0), only i >= 1 flow after inception. The
    // ALL-zero CF stream (pure drift) is marked, not numbered: with no
    // flow at all the IRR carries nothing beyond the TWR line next to
    // it. Bisection on the window-rate bracket: with mixed flows f is
    // not guaranteed monotone, so the endpoint sign check is the
    // contract - a bracket-less f yields the marker, not a guess.
    const bool allZeroFlows =
            std::all_of(days.begin(), days.end(), [](const DayLine &d) { return d.flow == 0.0; });
    std::string mwrLine;
    if (n < 2 || spanDays < kMinSpanDays || allZeroFlows) {
        mwrLine = mwrName + ";INSUFFICIENT;" + std::to_string(spanDays);
    } else if (valuationGap) {
        mwrLine = mwrName + ";INSUFFICIENT;" + std::to_string(spanDays) + ";VALUATION";
    } else {
        const long long dEnd = days.back().day;
        const double v0 = days.front().value;
        const double vEnd = days.back().value;
        auto f = [dEnd, spanDays, v0, vEnd, &days](double r) {
            const double x = 1.0 + r;
            double acc = vEnd - v0 * x;
            for (size_t i = 1; i < days.size(); i++)
                acc -= days[i].flow * std::pow(x,
                        static_cast<double>(dEnd - days[i].day) / static_cast<double>(spanDays));
            return acc;
        };
        double lo = kRateLo;
        double hi = kRateHi;
        while (f(lo) * f(hi) > 0.0 && hi < kRateMax) hi *= 10.0;
        const bool bracketed = f(lo) * f(hi) <= 0.0;
        if (bracketed) {
            double fLo = f(lo);
            for (int it = 0; it < kRootIters; it++) {
                const double mid = 0.5 * (lo + hi);
                const double fMid = f(mid);
                if (fLo * fMid <= 0.0) {
                    hi = mid;
                } else {
                    lo = mid;
                    fLo = fMid;
                }
            }
        }
        if (bracketed) {
            const double root = 0.5 * (lo + hi);
            const double x = 1.0 + root;
            mwrLine = mwrName + ";" + fmt4(root) + ";" +
                      fmt4(std::pow(x, kYearDays / static_cast<double>(spanDays)) - 1.0) + ";" +
                      std::to_string(spanDays);
        } else {
            mwrLine = mwrName + ";INSUFFICIENT;" + std::to_string(spanDays);
        }
    }

    return twrLine + "\n" + mwrLine;
}

} // namespace
