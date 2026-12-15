#include "Tax.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>

#include "SheetSerde.h"
#include "Util/Date.h"
#include "Util/Text.h"
#include "Util/Ids.h"
#include "TaxDetail.h"

namespace {

using Tax::detail::acquire;
using Tax::detail::allEvents;
using Tax::detail::consume;
using Tax::detail::Consumed;
using Tax::detail::dayOf;
using Tax::detail::Event;
using Tax::detail::Holding;
using Tax::detail::Kind;
using Tax::detail::num;
using Tax::detail::kInterestRate;
using Tax::detail::kOldRegimeEndDay;
using Tax::detail::kOptionFromDay;
using Tax::detail::kOptionYear;
using Tax::detail::kRate;
using Tax::detail::kWithheldFromYear;

struct Year {
    double gains = 0, losses = 0, taxFreeAlt = 0;
    //! Speculation income (§ 31) of the old regime, before netting.
    double specGains = 0, specLosses = 0;
    int disposals = 0, rewards = 0;
    //! Neu sales of 1.1.-28.2.2022 (the option's subject) and rewards
    //! received before the regime end.
    int optionSales = 0, oldRewards = 0;
};

//! A security position: the moving-average pool.
struct Position {
    double qty = 0, cost = 0;
};

//! The E1kv figures of one scope of a year: income the KESt was withheld
//! on (domestic, "mit KESt-Abzug") or self-declared ("ohne KESt-Abzug").
struct Scope {
    double gains = 0, losses = 0, dividends = 0, fundDistributions = 0, interest = 0, deemed = 0, withheld = 0;
    bool any = false;
};

//! The securities side of a year (KESt 27.5 %, interest 25 %).
struct SecYear {
    double gains = 0, losses = 0, dividends = 0, interest = 0, withheld = 0, deemed = 0;
    int disposals = 0;
    Scope foreign, domestic;
};

//! The caller's price lines ("FX;USD;2024-03-01;0.92", '|'-joined) by key.
std::map<std::string, double> parsePrices(const std::string &prices) {
    std::map<std::string, double> price;
    for (const auto &line: TextUtil::splitRaw(prices, '|')) {
        const size_t semi = line.rfind(';');
        double v = 0;
        if (semi != std::string::npos && SheetSerde::parseDecimal(line.substr(semi + 1), v) && v > 0)
            price[line.substr(0, semi)] = v;
    }
    return price;
}

//! A statement's NET income in a withholding year stands for this gross
//! (no tax row of its own); otherwise the amount is the gross.
double grossOf(const Event &e, double eurValue, int year) {
    if (!(e.net && year >= kWithheldFromYear)) return eurValue;
    return eurValue / (1.0 - (e.kind == Kind::Interest ? kInterestRate : kRate));
}

} // namespace

namespace Tax {

std::vector<std::string> needs(const std::vector<BaseTransaction> &rows, int thisYear) {
    std::set<std::string> out;
    const std::vector<Event> events = allEvents(rows);
    // Funds held at the end of a withholding year: the flat estimate of
    // their deemed distribution needs the year's first and last price.
    const int openFrom = thisYear > 0 ? thisYear : events.empty() ? 0 : events.back().date.tm_year + 1900;
    std::map<std::string, double> fundQty;
    int lastYear = 0;
    auto closeYearsBefore = [&](int year) {
        if (lastYear == 0) lastYear = year;
        for (; lastYear < year; ++lastYear) {
            if (lastYear < kWithheldFromYear || lastYear >= openFrom) continue;
            for (const auto &[isin, qty]: fundQty) {
                if (qty <= 1e-9) continue;
                out.insert("PX;" + isin + ";" + std::to_string(lastYear - 1) + "-12-31");
                out.insert("PX;" + isin + ";" + std::to_string(lastYear) + "-12-31");
            }
        }
    };
    for (const auto &e: events) {
        const std::string day = dayOf(e.date);
        closeYearsBefore(e.date.tm_year + 1900);
        if (IdUtil::isFundIsin(e.coin) && e.kind == Kind::SecBuy) fundQty[e.coin] += e.qty;
        if (IdUtil::isFundIsin(e.coin) && e.kind == Kind::SecSell) fundQty[e.coin] = std::max(0.0, fundQty[e.coin] - e.qty);
        if (e.kind == Kind::Buy || e.kind == Kind::Sell || e.kind == Kind::SecBuy || e.kind == Kind::SecSell ||
            e.kind == Kind::Dividend || e.kind == Kind::Interest || e.kind == Kind::TaxPaid ||
            (e.kind == Kind::TransferIn && !e.valueCur.empty())) {
            if (e.valueCur != "EUR") out.insert("FX;" + e.valueCur + ";" + day);
        } else if (e.kind == Kind::TransferIn || (e.kind == Kind::SwapOut && e.day < kOldRegimeEndDay)) {
            // An old-regime swap realizes the out coin at its market value.
            out.insert("PX;" + e.coin + ";" + day);
        }
    }
    if (lastYear != 0 && thisYear > 0) closeYearsBefore(thisYear);
    return {out.begin(), out.end()};
}

namespace {

// Basis carried from a swap's out legs to its in legs. A row that holds
// both legs (a BlockPit or Kraken swap) is its own group; separate out
// and in rows (CDC swaps, dust conversions) group by their minute.
struct SwapGroup {
    double carried = 0;
    int ins = 0;
    bool outSeen = false;
    // The swap realizes (old regime): the in legs are fresh
    // acquisitions at market value, Alt or Neu by their own day.
    bool realizes = false;
};

// One compute() run: the inputs, the per-year accumulators and the
// drill-down ids, with the passes that book the events into them.
struct Computation {
    const std::map<std::pair<int, std::string>, double> &deemed;
    const std::vector<Received> &received;
    const std::map<std::string, double> price;   // "FX;USD;2024-03-01" -> value
    const std::vector<Event> events;
    const bool option2022;
    const int openFrom;

    std::set<std::string> missing;
    std::map<std::string, Holding> holdings;
    std::map<int, Year> years;
    std::map<std::string, int> skipped;
    std::map<std::string, double> uncovered;
    std::map<int, int> unpairedIn;   // year -> deposits with no matching withdrawal
    std::map<int, double> paidIn;    // year -> coins received as a payment, EUR
    std::set<std::string> giftBasis; // "coin;day" of gifts without the donor's cost
    std::vector<std::string> disposals;
    std::map<std::string, Position> positions;
    std::map<int, SecYear> secYears;
    std::vector<std::string> secDisposals;
    // Drill-down: the rows behind each figure ("SELL:2024" -> ids).
    std::map<std::string, std::vector<int>> ids;
    // Funds held at a year's end before the broker withholds: their deemed
    // distributions are not in the statement. An entered one is taxed in
    // that year and raises the fund's basis, so a later sale does not tax
    // it again; a fund without one flags the year.
    std::set<int> deemedYears;
    // Statement sales with a gain in a withholding year, and the days a
    // broker tax row was booked: a statement shows the proceeds after any
    // tax withheld, so a gain without a tax row may be understated.
    std::vector<std::pair<int, long>> taxedSales;
    std::set<long> taxRowDays;
    std::vector<std::string> deemedFunds;
    // From the withholding years on the broker books a fund's deemed
    // distribution once the fund has reported it, after the fund's year: a
    // KESt row for it in the next calendar year covers the year's end.
    std::set<std::pair<int, std::string>> covered;
    // Per fund: the last broker deemed distribution per share held, and its day.
    std::map<std::string, std::pair<double, std::string>> lastPerShare;
    int lastYear = 0;
    std::map<int, int> legsOfRow;   // id -> 1 out, 2 in, 3 both
    std::map<std::string, SwapGroup> swaps;

    Computation(const std::vector<BaseTransaction> &rows, const std::string &prices,
                const std::map<std::pair<int, std::string>, double> &deemed, const std::set<int> &options,
                const std::vector<Received> &received, int thisYear)
        : deemed(deemed), received(received), price(parsePrices(prices)), events(allEvents(rows)),
          option2022(options.count(kOptionYear) > 0),
          openFrom(thisYear > 0 ? thisYear : events.empty() ? 0 : events.back().date.tm_year + 1900) {
        for (const auto &e: events)
            if (e.kind == Kind::TaxPaid && e.deemedTax && IdUtil::isFundIsin(e.coin))
                covered.insert({e.date.tm_year + 1900 - 1, e.coin});
        for (const auto &e: events) {
            if (e.kind == Kind::SwapOut) legsOfRow[e.id] |= 1;
            if (e.kind == Kind::SwapIn) legsOfRow[e.id] |= 2;
        }
        for (const auto &e: events)
            if (e.kind == Kind::SwapIn) ++swaps[swapKey(e)].ins;
    }

    double eur(double amount, const std::string &cur, const std::string &day) {
        if (cur == "EUR") return amount;
        auto it = price.find("FX;" + cur + ";" + day);
        if (it == price.end()) {
            missing.insert(cur + ";" + day);
            return 0.0;
        }
        return amount * it->second;
    }

    const Received *markOf(const Event &e) const {
        char minute[64]; // room for any int tm field, not only real dates
        std::snprintf(minute, sizeof(minute), "%04d-%02d-%02d %02d:%02d", e.date.tm_year + 1900,
                      e.date.tm_mon + 1, e.date.tm_mday, e.date.tm_hour, e.date.tm_min);
        for (const auto &r: received)
            if (r.coin == e.coin && r.minute == minute && std::fabs(r.amount - e.qty) <= 1e-9 * std::max(1.0, r.amount))
                return &r;
        return nullptr;
    }

    void note(const std::string &ref, int id) {
        auto &list = ids[ref];
        if (list.empty() || list.back() != id) list.push_back(id);
    }

    // The deemed pass: closes the years before [year] for the funds held.
    void closeYearsBefore(int year) {
        if (lastYear == 0) lastYear = year;
        for (; lastYear < year; ++lastYear) {
            if (lastYear >= kWithheldFromYear && lastYear >= openFrom) continue;
            const bool withheldYear = lastYear >= kWithheldFromYear;
            for (auto &[isin, p]: positions) {
                if (!IdUtil::isFundIsin(isin) || p.qty <= 1e-9) continue;
                const std::string y4 = std::to_string(lastYear);
                const std::string head = "TDF;" + y4 + ";" + isin + ";";
                auto it = deemed.find({lastYear, isin});
                if (withheldYear && covered.count({lastYear, isin}) > 0) {
                    // The broker's row counts; an entry would count it twice.
                    if (it != deemed.end()) deemedFunds.push_back("TDC;" + y4 + ";" + isin + ";" + num(it->second));
                    continue;
                }
                if (it == deemed.end()) {
                    if (!withheldYear) {
                        deemedYears.insert(lastYear);
                        deemedFunds.push_back(head + "-");
                        continue;
                    }
                    // Not yet booked by the broker: an estimate, in no total.
                    std::string line = "TDE;" + y4 + ";" + isin + ";" + num(p.qty) + ";";
                    const auto share = lastPerShare.find(isin);
                    const auto first = price.find("PX;" + isin + ";" + std::to_string(lastYear - 1) + "-12-31");
                    const auto last = price.find("PX;" + isin + ";" + y4 + "-12-31");
                    if (share != lastPerShare.end()) {
                        line += num(share->second.first * p.qty) + ";SHARE;" + num(share->second.first) + ";" +
                                share->second.second;
                    } else if (first != price.end() && last != price.end()) {
                        // The rule for a fund without reports: 90 % of the
                        // year's gain, at least 10 % of the year-end price.
                        const double perShare = std::max(0.9 * (last->second - first->second), 0.1 * last->second);
                        line += num(perShare * p.qty) + ";FLAT;" + num(perShare) + ";-";
                    } else {
                        line += "-;NONE;-;-";
                    }
                    deemedFunds.push_back(line);
                    continue;
                }
                p.cost += it->second;
                secYears[lastYear].deemed += it->second;
                // An entered deemed distribution: a foreign fund, self-declared.
                secYears[lastYear].foreign.deemed += it->second;
                secYears[lastYear].foreign.any = true;
                deemedFunds.push_back(head + num(it->second));
            }
        }
    }

    // Books a disposal's consumed portions: Alt held over a year tax-free,
    // the old regime's (held at most a year) as speculation, Neu at 27.5 %.
    void realize(const Event &e, const std::string &day, double proceeds, const Consumed &c, Year &y) {
        const bool oldRegime = e.day < kOldRegimeEndDay;
        const bool neuAtRate = !oldRegime || (option2022 && e.day >= kOptionFromDay);
        auto row = [&](double qty, double share, double basis, const char *tag) {
            disposals.push_back("TD;" + day + ";" + e.coin + ";" + num(qty) + ";" + num(share) + ";" +
                                num(basis) + ";" + num(share - basis) + ";" + tag);
        };
        auto spec = [&](double gain) { if (gain >= 0) y.specGains += gain; else y.specLosses += -gain; };
        if (c.altQty > 0) {
            const double share = proceeds * c.altQty / e.qty;
            y.taxFreeAlt += share;
            row(c.altQty, share, c.altCost, "ALT");
        }
        if (c.specAltQty > 0) {
            const double share = proceeds * c.specAltQty / e.qty;
            spec(share - c.specAltCost);
            row(c.specAltQty, share, c.specAltCost, "SPEC");
        }
        const double neuQty = c.neuQty + c.uncovered;
        if (neuQty > 0) {
            const double share = proceeds * neuQty / e.qty;
            const double gain = share - c.neuBasis;
            if (oldRegime && e.day >= kOptionFromDay) ++y.optionSales;
            if (neuAtRate) {
                if (gain >= 0) y.gains += gain; else y.losses += -gain;
            } else {
                spec(gain);
            }
            row(neuQty, share, c.neuBasis, neuAtRate ? "NEU" : "SPEC");
        }
    }

    std::string swapKey(const Event &e) {
        return legsOfRow[e.id] == 3 ? "r" + std::to_string(e.id) : "m" + std::to_string(e.minute);
    }

    void book(const Event &e) {
        const std::string day = dayOf(e.date);
        const int year = e.date.tm_year + 1900;
        const std::string y4 = std::to_string(year);
        closeYearsBefore(year);
        if (e.kind == Kind::SecBuy || e.kind == Kind::SecSell || e.kind == Kind::Dividend ||
            e.kind == Kind::Interest || e.kind == Kind::TaxPaid) {
            SecYear &sy = secYears[year];
            Position &p = positions[e.coin];
            Scope &scope = e.domestic || (e.broker && year >= kWithheldFromYear) ? sy.domestic : sy.foreign;
            scope.any = true;
            switch (e.kind) {
                case Kind::SecBuy:
                    p.qty += e.qty;
                    p.cost += eur(e.value, e.valueCur, day);
                    break;
                case Kind::SecSell: {
                    const double proceeds = eur(e.value, e.valueCur, day);
                    const double sold = std::min(e.qty, std::max(0.0, p.qty));
                    const double basis = p.qty > 0 ? p.cost * sold / p.qty : 0;
                    p.cost -= basis;
                    p.qty -= sold;
                    if (p.qty <= 1e-9) p = Position{};
                    if (e.qty - sold > 1e-9) uncovered[e.coin] += e.qty - sold;
                    const double gain = proceeds - basis;
                    if (gain >= 0) sy.gains += gain; else sy.losses += -gain;
                    if (gain >= 0) scope.gains += gain; else scope.losses += -gain;
                    if (e.statementSale && gain > 0.005 && year >= kWithheldFromYear) taxedSales.push_back({year, e.day});
                    ++sy.disposals;
                    secDisposals.push_back("TSD;" + day + ";" + e.coin + ";" + num(e.qty) + ";" + num(proceeds) +
                                           ";" + num(basis) + ";" + num(gain));
                    note("SSELL:" + y4, e.id);
                    if (e.qty - sold > 1e-9) note("UNCOVERED:" + e.coin, e.id);
                    break;
                }
                case Kind::Dividend:
                case Kind::Interest: {
                    const bool interest = e.kind == Kind::Interest;
                    double gross = eur(e.value, e.valueCur, day);
                    if (e.net && year >= kWithheldFromYear) {
                        // The statement credits the income NET of the KESt
                        // (no tax row of its own): gross it up, the
                        // difference is tax already paid.
                        const double net = gross;
                        gross = grossOf(e, net, year);
                        sy.withheld += gross - net;
                        scope.withheld += gross - net;
                        note("TAXPAID:" + y4, e.id);
                    }
                    (interest ? sy.interest : sy.dividends) += gross;
                    (interest ? scope.interest : e.fund ? scope.fundDistributions : scope.dividends) += gross;
                    note((interest ? "INT:" : "DIV:") + y4, e.id);
                    break;
                }
                case Kind::TaxPaid: {
                    const double paid = eur(e.value, e.valueCur, day);
                    sy.withheld += paid;
                    scope.withheld += paid;
                    // The KESt withheld on a deemed distribution stands for
                    // the distribution itself: count the income it taxed.
                    if (e.deemedTax && year >= kWithheldFromYear) {
                        sy.deemed += paid / kRate;
                        scope.deemed += paid / kRate;
                        // Taxed now, so a later sale must not tax it again.
                        if (p.qty > 1e-9) {
                            p.cost += paid / kRate;
                            lastPerShare[e.coin] = {paid / kRate / p.qty, day};
                        }
                    }
                    if (e.brokerTaxRow) taxRowDays.insert(e.day);
                    note("TAXPAID:" + y4, e.id);
                    break;
                }
                default:
                    break;
            }
            return;
        }
        Holding &h = holdings[e.coin];
        switch (e.kind) {
            case Kind::Buy:
                acquire(h, e.day, e.qty, eur(e.value, e.valueCur, day), false);
                break;
            case Kind::Reward:
                acquire(h, e.day, e.qty, 0, false);
                ++years[year].rewards;
                if (e.day < kOldRegimeEndDay) ++years[year].oldRewards;
                note("REWARD:" + y4, e.id);
                break;
            case Kind::TransferIn: {
                const Received *mark = e.split ? nullptr : markOf(e);
                if (mark != nullptr && mark->gift) {
                    // The donor's cost and day carry over; without them the
                    // whole sale counts as gain until the user enters them.
                    if (mark->basisEur >= 0 && !mark->acqDay.empty()) {
                        std::tm acq{};
                        std::sscanf(mark->acqDay.c_str(), "%d-%d-%d", &acq.tm_year, &acq.tm_mon, &acq.tm_mday);
                        acq.tm_year -= 1900;
                        acq.tm_mon -= 1;
                        acquire(h, DateUtil::epochDay(acq), e.qty, mark->basisEur, false);
                    } else {
                        acquire(h, e.day, e.qty, 0, false);
                        giftBasis.insert(e.coin + ";" + day);
                    }
                    note("GIFT:" + y4, e.id);
                    break;
                }
                double value = 0;
                if (!e.valueCur.empty()) {
                    value = eur(e.value, e.valueCur, day);
                } else {
                    auto it = price.find("PX;" + e.coin + ";" + day);
                    if (it == price.end()) {
                        missing.insert(e.coin + ";" + day);
                        note("NOPRICE", e.id);
                    } else {
                        value = e.qty * it->second;
                    }
                }
                acquire(h, e.day, e.qty, value, false);
                if (mark != nullptr) {
                    // A payment: income at the arrival value, which is its basis.
                    paidIn[year] += value;
                    note("PAIDIN:" + y4, e.id);
                    break;
                }
                // No withdrawal of the user's own pairs with it: coins from
                // outside the files, valued on arrival.
                if (!e.split) {
                    ++unpairedIn[year];
                    note("UNPAIREDIN:" + y4, e.id);
                }
                break;
            }
            case Kind::TransferOut:
                // A move takes out only its fee; the lots stay.
                if (e.qty > 0) consume(h, e.qty);
                if (e.moved) note("MOVE:" + y4, e.id);
                break;
            case Kind::Ignore:
                if (e.moved) note("MOVE:" + y4, e.id);
                break;
            case Kind::SwapOut: {
                SwapGroup &g = swaps[swapKey(e)];
                g.outSeen = true;
                double &carried = g.carried;
                if (e.day >= kOldRegimeEndDay) {
                    g.realizes = false;
                    const Consumed c = consume(h, e.qty);
                    carried += c.altCost + c.neuBasis;
                    if (c.uncovered > 0) {
                        uncovered[e.coin] += c.uncovered;
                        note("UNCOVERED:" + e.coin, e.id);
                    }
                    break;
                }
                // Old regime: a swap is a sale at the out coin's market value.
                g.realizes = true;
                double value = 0;
                auto it = price.find("PX;" + e.coin + ";" + day);
                if (it == price.end()) {
                    missing.insert(e.coin + ";" + day);
                    note("NOPRICE", e.id);
                } else {
                    value = e.qty * it->second;
                }
                Consumed c = consume(h, e.qty, DateUtil::sameDayYearBefore(e.day));
                Year &y = years[year];
                ++y.disposals;
                note("SELL:" + y4, e.id);
                if (option2022 && e.day >= kOptionFromDay) {
                    // With the option a Neu swap is tax-neutral: its basis carries.
                    const double neuShare = value * (c.neuQty + c.uncovered) / e.qty;
                    carried += c.neuBasis + (value - neuShare);
                    if (c.neuQty + c.uncovered > 0) ++y.optionSales;
                    Consumed alt = c;
                    alt.neuQty = alt.uncovered = alt.neuBasis = 0;
                    realize(e, day, value, alt, y);
                } else {
                    carried += value;
                    realize(e, day, value, c, y);
                }
                if (c.uncovered > 0) {
                    uncovered[e.coin] += c.uncovered;
                    note("UNCOVERED:" + e.coin, e.id);
                }
                break;
            }
            case Kind::SwapIn: {
                // An unpaired credit (no out leg before it) carries nothing.
                const SwapGroup &g = swaps[swapKey(e)];
                const double cost = g.outSeen && g.ins > 0 ? g.carried / g.ins : 0;
                acquire(h, e.day, e.qty, cost, !(g.realizes && g.outSeen));
                break;
            }
            case Kind::Sell: {
                const double proceeds = eur(e.value, e.valueCur, day);
                const long specFrom = e.day < kOldRegimeEndDay ? DateUtil::sameDayYearBefore(e.day)
                                                               : std::numeric_limits<long>::max();
                const Consumed c = consume(h, e.qty, specFrom);
                Year &y = years[year];
                ++y.disposals;
                note("SELL:" + y4, e.id);
                realize(e, day, proceeds, c, y);
                if (c.uncovered > 0) {
                    uncovered[e.coin] += c.uncovered;
                    note("UNCOVERED:" + e.coin, e.id);
                }
                break;
            }
            case Kind::Skip:
                ++skipped[e.skipped];
                note("SKIPPED:" + e.skipped, e.id);
                break;
            default:
                break;
        }
    }

    std::vector<std::string> report() const {
        std::vector<std::string> out;
        for (const auto &[year, y]: years) {
            const double net = y.gains - y.losses;
            out.push_back("TY;" + std::to_string(year) + ";" + num(y.gains) + ";" + num(y.losses) + ";" +
                          num(y.taxFreeAlt) + ";" + num(net) + ";" + num(std::max(0.0, net) * kRate) + ";" +
                          std::to_string(y.disposals) + ";" + std::to_string(y.rewards) + ";" + num(y.specGains) +
                          ";" + num(y.specLosses));
            if (y.optionSales > 0)
                out.push_back(std::string("TW;") + (option2022 ? "OPT2022ON;" : "OPT2022;") + std::to_string(year) +
                              ";" + std::to_string(y.optionSales));
            if (y.oldRewards > 0)
                out.push_back("TW;OLDREWARD;" + std::to_string(year) + ";" + std::to_string(y.oldRewards));
        }
        out.insert(out.end(), disposals.begin(), disposals.end());
        for (const auto &[year, sy]: secYears) {
            const double net = sy.gains - sy.losses + sy.dividends + sy.interest + sy.deemed;
            const double taxed = sy.gains - sy.losses + sy.dividends + sy.deemed;
            const double kest = std::max(0.0, taxed) * kRate + std::max(0.0, sy.interest) * kInterestRate;
            out.push_back("TS;" + std::to_string(year) + ";" + num(sy.gains) + ";" + num(sy.losses) + ";" +
                          num(sy.dividends) + ";" + num(sy.interest) + ";" + num(net) + ";" +
                          num(kest) + ";" + num(sy.withheld) + ";" +
                          (year >= kWithheldFromYear ? "WITHHELD" : "OWED") + ";" + std::to_string(sy.disposals) + ";" +
                          num(sy.deemed));
        }
        for (const auto &[year, sy]: secYears) {
            const std::pair<const char *, const Scope *> scopes[] = {{"F", &sy.foreign}, {"D", &sy.domestic}};
            for (const auto &[tag, s]: scopes) {
                if (!s->any) continue;
                out.push_back("TK;" + std::to_string(year) + ";" + tag + ";" + num(s->gains) + ";" + num(s->losses) +
                              ";" + num(s->dividends) + ";" + num(s->fundDistributions) + ";" + num(s->interest) + ";" +
                              num(s->deemed) + ";" + num(s->withheld));
            }
        }
        out.insert(out.end(), secDisposals.begin(), secDisposals.end());
        out.insert(out.end(), deemedFunds.begin(), deemedFunds.end());
        for (const int year: deemedYears) out.push_back("TW;DEEMED;" + std::to_string(year) + ";0");
        std::map<int, int> netSales;
        for (const auto &[year, day]: taxedSales)
            if (taxRowDays.count(day) == 0) ++netSales[year];
        for (const auto &[year, count]: netSales)
            out.push_back("TW;NETSALE;" + std::to_string(year) + ";" + std::to_string(count));
        for (const auto &[coin, qty]: uncovered) out.push_back("TW;UNCOVERED;" + coin + ";" + num(qty));
        for (const auto &m: missing) out.push_back("TW;NOPRICE;" + m);
        // The figures of these years count a missing price as 0 €.
        std::map<std::string, int> incomplete;
        for (const auto &m: missing) ++incomplete[m.substr(m.rfind(';') + 1, 4)];   // coin;YYYY-MM-DD
        for (const auto &[year, count]: incomplete)
            out.push_back("TW;INCOMPLETE;" + year + ";" + std::to_string(count));
        for (const auto &[kind, count]: skipped) out.push_back("TW;SKIPPED;" + kind + ";" + std::to_string(count));
        for (const auto &[year, count]: unpairedIn)
            out.push_back("TW;UNPAIREDIN;" + std::to_string(year) + ";" + std::to_string(count));
        for (const auto &[year, value]: paidIn) out.push_back("TOI;" + std::to_string(year) + ";" + num(value));
        for (const auto &g: giftBasis) out.push_back("TW;GIFTBASIS;" + g);
        for (const auto &[ref, list]: ids) {
            std::string line = "TI;" + ref + ";";
            for (size_t i = 0; i < list.size(); ++i) line += (i ? "," : "") + std::to_string(list[i]);
            out.push_back(line);
        }
        return out;
    }
};

} // namespace

std::vector<std::string> compute(const std::vector<BaseTransaction> &rows, const std::string &prices,
                                 const std::map<std::pair<int, std::string>, double> &deemed,
                                 const std::set<int> &options,
                                 const std::vector<Received> &received, int thisYear) {
    Computation run(rows, prices, deemed, options, received, thisYear);
    for (const auto &e: run.events) run.book(e);
    // Funds still held run up to the year before the broker withholds, or
    // up to the open year when it is known.
    if (run.lastYear != 0) run.closeYearsBefore(std::max({run.lastYear + 1, kWithheldFromYear, thisYear}));
    return run.report();
}

IncomeData income(const std::vector<BaseTransaction> &rows, const std::string &prices) {
    const std::map<std::string, double> price = parsePrices(prices);
    IncomeData out;
    const std::vector<Event> events = allEvents(rows);
    // The days with a security sale: a broker tax row there may be the
    // sale's tax, so it is not read as tax on that day's income.
    std::set<long> saleDays;
    std::set<long> incomeDays;
    for (const auto &e: events) {
        if (e.kind == Kind::SecSell) saleDays.insert(e.day);
        if (e.kind == Kind::Dividend || e.kind == Kind::Interest) incomeDays.insert(e.day);
    }
    for (const auto &e: events) {
        switch (e.kind) {
            case Kind::SecBuy:
                out.held[e.coin] += e.qty;
                break;
            case Kind::SecSell:
                out.held[e.coin] -= e.qty;
                break;
            case Kind::Dividend:
            case Kind::Interest:
            case Kind::TaxPaid: {
                // A deemed distribution's KESt is no payment: no income row.
                if (e.kind == Kind::TaxPaid &&
                    (!e.brokerTaxRow || !incomeDays.count(e.day) || saleDays.count(e.day)))
                    break;
                IncomeRow r;
                r.id = e.id;
                r.date = e.date;
                r.isin = e.named;
                r.interest = e.kind == Kind::Interest;
                r.tax = e.kind == Kind::TaxPaid;
                double value = e.value;
                if (e.valueCur != "EUR") {
                    auto it = price.find("FX;" + e.valueCur + ";" + dayOf(e.date));
                    r.priced = it != price.end();
                    value = r.priced ? e.value * it->second : 0.0;
                }
                if (r.tax) {
                    r.withheld = value;
                } else {
                    r.gross = grossOf(e, value, e.date.tm_year + 1900);
                    r.withheld = r.gross - value;
                    if (!r.isin.empty() && out.held.count(r.isin))
                        r.heldQty = std::max(0.0, out.held[r.isin]);
                }
                out.rows.push_back(std::move(r));
                break;
            }
            default:
                break;
        }
    }
    for (auto it = out.held.begin(); it != out.held.end();) {
        if (it->second <= 1e-9) it = out.held.erase(it);
        else ++it;
    }
    return out;
}

} // namespace Tax
