#include "Income.h"

#include <algorithm>
#include <map>
#include <set>

#include "SheetSerde.h"
#include "Spending.h"
#include "Util/Date.h"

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

//! A payment to come: the one of a year before, for today's shares.
struct Expected {
    long long day;
    std::string name;
    double amount;
};

struct Month {
    double gross = 0;
    double tax = 0;
    std::vector<int> ids;
};

std::string num(double v) { return SheetSerde::formatDecimalSigned(v); }

std::string sourceOf(const Tax::IncomeRow &r) {
    if (!r.isin.empty()) return r.isin;
    return r.interest ? "CASH" : "OTHER";
}

//! The cadence of the payments in the last 24 months: the median gap.
std::string cadenceOf(const std::vector<long long> &days, long long today) {
    std::vector<long long> recent;
    for (long long d: days)
        // Two bookings of one day (two brokers) are one payment day.
        if (d > today - 2 * kYear && (recent.empty() || recent.back() != d)) recent.push_back(d);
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
    std::vector<Expected> expected;
    double gross12m = 0, tax12m = 0;
    int unpriced = 0;

    for (const auto &r: data.rows) {
        const long long day = DateUtil::epochDay(r.date);
        if (day > today) continue;
        Month &m = months[DateUtil::isoMonth(r.date.tm_year + 1900, r.date.tm_mon + 1)];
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
        // A payment taken back is no payment of its own.
        const bool takenBack = r.gross < 0;
        if (!takenBack) {
            ++s.payments;
            s.lastDay = std::max(s.lastDay, day);
            s.days.push_back(day);
        }
        if (!inWindow) continue;
        s.ids.push_back(r.id);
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
        if (takenBack) {
            // The newest payments of the source lose what was taken back.
            for (auto e = expected.rbegin(); e != expected.rend() && amount < 0; ++e) {
                if (e->name != name) continue;
                const double part = std::min(e->amount, -amount);
                e->amount -= part;
                s.projected -= part;
                amount += part;
            }
            continue;
        }
        if (amount <= 0) continue;
        s.projected += amount;
        expected.push_back({day + kYear, name, amount});
    }
    expected.erase(std::remove_if(expected.begin(), expected.end(), [](const Expected &e) { return e.amount < 0.005; }),
                   expected.end());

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
                      std::to_string(s->payments) + ";" + cadenceOf(s->days, today) + ";" + DateUtil::isoDay(s->lastDay) +
                      ";" + num(s->projected));
    }
    out.push_back("IT;" + num(gross12m) + ";" + num(gross12m - tax12m) + ";" + num(projected));

    // The calendar in date order.
    std::stable_sort(expected.begin(), expected.end(), [](const Expected &a, const Expected &b) { return a.day < b.day; });
    for (const auto &e: expected) out.push_back("IX;" + DateUtil::isoDay(e.day) + ";" + e.name + ";" + num(e.amount));

    for (const auto &[key, m]: months) out.push_back("II;M:" + key + ";" + joinIds(m.ids));
    for (const auto &[name, s]: sources) out.push_back("II;S:" + name + ";" + joinIds(s.ids));
    if (unpriced > 0) out.push_back("IW;NOPRICE;" + std::to_string(unpriced));
    for (const auto &[name, s]: sources)
        if (s.noQty) out.push_back("IW;NOQTY;" + name);
    return out;
}

} // namespace Income
