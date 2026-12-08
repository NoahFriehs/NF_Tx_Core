#include "Income.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

#include "BalanceSheet.h"
#include "Spending.h"

namespace {

constexpr long long kYear = 365;

struct Source {
    double gross12m = 0;
    double grossAll = 0;
    int payments = 0;
    long long lastDay = 0;
    double projected = 0;
    bool noQty = false;
    std::vector<long long> days;   // payment days, ascending
    std::vector<int> ids;
};

struct Month {
    double gross = 0;
    double tax = 0;
    std::vector<int> ids;
};

long long dayOf(const std::tm &t) {
    return Spending::epochDay(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

std::string dateOf(long long day) {
    int y = 0, m = 0, d = 0;
    Spending::civilFromEpochDay(day, y, m, d);
    return SheetSerde::formatDate(y, m, d);
}

std::string num(double v) { return SheetSerde::formatDecimalSigned(v); }

std::string sourceOf(const Tax::IncomeRow &r) {
    if (!r.isin.empty()) return r.isin;
    return r.interest ? "CASH" : "OTHER";
}

//! The cadence of the payments in the last 24 months: the median gap.
std::string cadenceOf(const std::vector<long long> &days, long long today) {
    std::vector<long long> recent;
    for (long long d: days)
        if (d > today - 2 * kYear) recent.push_back(d);
    if (recent.size() < 2) return "IRREGULAR";
    std::vector<long long> gaps;
    for (size_t i = 1; i < recent.size(); ++i) gaps.push_back(recent[i] - recent[i - 1]);
    std::sort(gaps.begin(), gaps.end());
    const long long median = gaps[gaps.size() / 2];
    if (median <= 45) return "MONTHLY";
    if (median <= 120) return "QUARTERLY";
    if (median <= 220) return "SEMIANNUAL";
    if (median <= 400) return "ANNUAL";
    return "IRREGULAR";
}

std::string joinIds(const std::vector<int> &ids) {
    std::string out;
    for (int id: ids) {
        if (!out.empty()) out += ',';
        out += std::to_string(id);
    }
    return out;
}

} // namespace

namespace Income {

std::vector<std::string> compute(const Tax::IncomeData &data, long long today) {
    std::map<std::string, Month> months;
    std::map<std::string, Source> sources;
    std::vector<std::pair<long long, std::string>> expectedKeys;
    std::vector<std::string> expected;
    double gross12m = 0, tax12m = 0;
    int unpriced = 0;

    for (const auto &r: data.rows) {
        const long long day = dayOf(r.date);
        if (day > today) continue;
        char key[24];
        std::snprintf(key, sizeof(key), "%04d-%02d", r.date.tm_year + 1900, r.date.tm_mon + 1);
        Month &m = months[key];
        m.gross += r.gross;
        m.tax += r.withheld;
        if (m.ids.empty() || m.ids.back() != r.id) m.ids.push_back(r.id);
        if (!r.priced) ++unpriced;
        const bool inWindow = day > today - kYear;
        if (inWindow) {
            gross12m += r.gross;
            tax12m += r.withheld;
        }
        if (r.tax) continue;

        const std::string name = sourceOf(r);
        Source &s = sources[name];
        s.grossAll += r.gross;
        ++s.payments;
        s.lastDay = std::max(s.lastDay, day);
        s.days.push_back(day);
        s.ids.push_back(r.id);
        if (!inWindow) continue;
        s.gross12m += r.gross;

        // The same payment a year later, for the shares held today.
        double amount = r.gross;
        if (!r.isin.empty()) {
            const auto held = data.held.find(r.isin);
            const double now = held == data.held.end() ? 0.0 : held->second;
            if (now <= 1e-9) continue;   // sold: nothing more to come
            if (r.heldQty > 1e-9) amount = r.gross / r.heldQty * now;
            else s.noQty = true;
        }
        if (amount <= 0) continue;
        s.projected += amount;
        expectedKeys.emplace_back(day + kYear, name);
        expected.push_back("IX;" + dateOf(day + kYear) + ";" + name + ";" + num(amount));
    }

    std::vector<std::string> out;
    double projected = 0;
    for (const auto &[key, m]: months)
        out.push_back("IM;" + key + ";" + num(m.gross) + ";" + num(m.tax) + ";" + num(m.gross - m.tax));

    std::vector<std::pair<std::string, const Source *>> ordered;
    for (const auto &[name, s]: sources) ordered.emplace_back(name, &s);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const auto &a, const auto &b) { return a.second->projected > b.second->projected; });
    for (const auto &[name, s]: ordered) {
        projected += s->projected;
        out.push_back("IS;" + name + ";" + num(s->gross12m) + ";" + num(s->grossAll) + ";" +
                      std::to_string(s->payments) + ";" + cadenceOf(s->days, today) + ";" + dateOf(s->lastDay) +
                      ";" + num(s->projected));
    }
    out.push_back("IT;" + num(gross12m) + ";" + num(gross12m - tax12m) + ";" + num(projected));

    // The calendar in date order.
    std::vector<size_t> order(expected.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t a, size_t b) { return expectedKeys[a].first < expectedKeys[b].first; });
    for (size_t i: order) out.push_back(expected[i]);

    for (const auto &[key, m]: months) out.push_back("II;M:" + key + ";" + joinIds(m.ids));
    for (const auto &[name, s]: sources) out.push_back("II;S:" + name + ";" + joinIds(s.ids));
    if (unpriced > 0) out.push_back("IW;NOPRICE;" + std::to_string(unpriced));
    for (const auto &[name, s]: sources)
        if (s.noQty) out.push_back("IW;NOQTY;" + name);
    return out;
}

} // namespace Income
