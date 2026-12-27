#include "Tax.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>

#include "E1kv.h"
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
using Tax::detail::merge;
using Tax::detail::moveLots;
using Tax::detail::dayOf;
using Tax::detail::Event;
using Tax::detail::Holding;
using Tax::detail::Kind;
using Tax::detail::num;
using Tax::detail::kInterestRate;
using Tax::detail::kNeuFromDay;
using Tax::detail::kOldRegimeEndDay;
using Tax::detail::kOptionFromDay;
using Tax::detail::kOptionYear;
using Tax::detail::kRate;
using Tax::detail::kNewDerivativesFromDay;
using Tax::detail::kNewSharesFromDay;
using Tax::detail::kWithheldFromDay;
using Tax::detail::kWithheldFromYear;
using Tax::detail::Unpriced;

struct Year {
    double gains = 0, losses = 0, taxFreeAlt = 0;
    //! Lending interest received (current income at 27.5 %), EUR.
    double income = 0;
    //! Speculation income (§ 31) of the old regime, before netting.
    double specGains = 0, specLosses = 0;
    int disposals = 0, rewards = 0;
    //! Neu sales of 1.1.-28.2.2022 (the option's subject) and rewards
    //! received before the regime end.
    int optionSales = 0, oldRewards = 0;
    //! The part of the figures above an Austrian provider withheld the KESt
    //! on, the KESt withheld (EUR, any provider's), and the domestic gains
    //! whose file does not name it.
    double domesticGains = 0, domesticLosses = 0, domesticIncome = 0, withheld = 0, domesticWithheld = 0;
    int taxUnknown = 0;
    bool domestic = false;
};

//! A security position: the moving-average pool.
struct Position {
    //! [cost] = that of the units under the present rules only.
    double qty = 0, cost = 0;
    //! Of [qty]: units bought before the tax on realized gains, sold first
    //! (§ 124b Z 185 EStG, EStR: the oldest when the depot does not tell).
    double altQty = 0, altCost = 0;
    double newQty() const { return qty - altQty; }
    //! Held at a bank that withholds the KESt in every year.
    bool domestic = false;
    //! Held at Trade Republic, which withholds from kWithheldFromDay on.
    bool broker = false;
    Unpriced unpriced;
};

//! The E1kv figures of one scope of a year: income the KESt was withheld
//! on (domestic, "mit KESt-Abzug") or self-declared ("ohne KESt-Abzug").
struct Scope {
    double gains = 0, losses = 0, dividends = 0, fundDistributions = 0, interest = 0, deemed = 0, withheld = 0;
    double derivGains = 0, derivLosses = 0;
    //! Of [dividends]: shown by a statement after the foreign tax.
    double netDividends = 0;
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
double grossOf(const Event &e, double eurValue) {
    if (!(e.net && e.day >= kWithheldFromDay)) return eurValue;
    return eurValue / (1.0 - (e.kind == Kind::Interest ? kInterestRate : kRate));
}

} // namespace

namespace Tax {

std::vector<std::string> needs(const std::vector<BaseTransaction> &rows, int thisYear,
                               const std::vector<Received> &received, const AssetKinds &entered) {
    std::set<std::string> out;
    const AssetKinds kinds = assetKinds(rows, entered);
    const auto isFund = [&](const std::string &isin) {
        const auto it = kinds.find(isin);
        return it != kinds.end() && it->second == AssetKind::Fund;
    };
    const std::vector<Event> events = allEvents(rows, received, kinds);
    // Funds held at the end of a withholding year: the flat estimate of
    // their deemed distribution needs the year's first and last price.
    const int openFrom = thisYear > 0 ? thisYear : events.empty() ? 0 : events.back().date.tm_year + 1900;
    std::map<std::string, double> fundQty;
    // Coins with an Alt acquisition: a swap of them after the old regime
    // realizes the Alt part at its market value.
    std::set<std::string> altCoins;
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
        const std::string &day = e.priceDay;
        closeYearsBefore(e.date.tm_year + 1900);
        if (e.day < kNeuFromDay && (e.kind == Kind::Buy || e.kind == Kind::Reward || e.kind == Kind::TransferIn ||
                                    e.kind == Kind::SwapIn))
            altCoins.insert(e.coin);
        // A gift continues the donor's acquisition day.
        if (e.kind == Kind::TransferIn && !e.split) {
            const Received *mark = detail::markOf(received, e);
            int y = 0, m = 0, d = 0;
            if (mark != nullptr && mark->gift && SheetSerde::parseDate(mark->acqDay, y, m, d) &&
                DateUtil::epochDay(y, m, d) < kNeuFromDay)
                altCoins.insert(e.coin);
        }
        if (e.kind == Kind::SecBuy && isFund(e.coin)) fundQty[e.coin] += e.qty;
        if (e.kind == Kind::SecSell && isFund(e.coin)) fundQty[e.coin] = std::max(0.0, fundQty[e.coin] - e.qty);
        const bool trade = e.kind == Kind::Buy || e.kind == Kind::Sell;
        if ((trade && !e.valueCur.empty()) || e.kind == Kind::SecBuy || e.kind == Kind::SecSell ||
            e.kind == Kind::Dividend || e.kind == Kind::Interest || e.kind == Kind::TaxPaid ||
            ((e.kind == Kind::TransferIn || e.kind == Kind::Income) && !e.valueCur.empty())) {
            if (e.valueCur != "EUR") out.insert("FX;" + e.valueCur + ";" + day);
        } else if (trade || e.kind == Kind::TransferIn || e.kind == Kind::Income ||
                   (e.kind == Kind::SwapOut && (e.day < kOldRegimeEndDay || altCoins.count(e.coin) > 0))) {
            // A swap realizes the out coin at its market value: wholly in
            // the old regime, its Alt part after it.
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
    Unpriced unpriced;
    // The swap realizes (old regime): the in legs are fresh
    // acquisitions at market value, Alt or Neu by their own day.
    bool realizes = false;
};

// One compute() run: the inputs, the per-year accumulators and the
// drill-down ids, with the passes that book the events into them.
struct Computation {
    const DeemedEntries &deemed;
    const std::vector<Received> &received;
    const AssetKinds &entered;
    const AssetKinds kinds;
    const std::map<int, double> &foreignWht;
    const std::map<std::string, double> price;   // "FX;USD;2024-03-01" -> value
    const std::vector<Event> events;
    const bool option2022;
    const int openFrom;
    //! The years the taxpayer sells Neu before Alt.
    const std::set<int> &neuFirst;

    std::set<std::string> missing;
    std::map<std::string, std::vector<int>> missingRows;   // the rows each of them values
    //! Year -> the missing prices its figures count as 0 €: of its own rows
    //! and in the cost of what it sold.
    std::map<int, Unpriced> incomplete;
    int bookYear = 0;   // the tax year of the event being booked
    int bookId = 0;     // and its row
    // coin -> wallet -> lots: the moving average is kept per wallet.
    std::map<std::string, std::map<std::string, Holding>> holdings;
    std::map<int, Year> years;
    std::map<std::string, int> skipped;
    std::map<std::string, double> uncovered;
    std::map<int, int> uncoveredSales;   // year -> sales whose gain has no cost for a part
    std::map<int, int> leftOut;      // year -> sales and gifts of assets no rule here covers
    std::map<int, int> unpairedIn;   // year -> deposits with no matching withdrawal
    std::map<int, double> paidIn;    // year -> coins received as a payment, EUR
    std::set<std::string> giftBasis; // "coin;day" of gifts without the donor's cost
    std::vector<std::string> disposals;
    // ISIN -> depot -> position: the moving average is kept per depot.
    std::map<std::string, std::map<std::string, Position>> positions;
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
    // The years a broker row for the fund was booked in: an entry dated in
    // one of them would count that row's income twice.
    std::set<std::pair<int, std::string>> bookedIn;
    // The years a bank here booked the fund in: it answers for the units
    // there only, another broker's row or a missing one stays its own matter.
    std::set<std::pair<int, std::string>> bankBooked;
    // The entries with a day, by it: booked when the events pass that day.
    std::vector<std::pair<long, std::pair<int, std::string>>> dated;
    size_t nextDated = 0;
    // Year -> the funds held in it where nobody withheld.
    std::map<int, std::set<std::string>> heldOwn;
    // Per fund: the last broker deemed distribution per share held, and its day.
    std::map<std::string, std::pair<double, std::string>> lastPerShare;
    int lastYear = 0;
    std::map<int, int> legsOfRow;   // id -> 1 out, 2 in, 3 both
    std::map<std::string, SwapGroup> swaps;

    Computation(const std::vector<BaseTransaction> &rows, const std::string &prices,
                const DeemedEntries &deemed, const std::set<int> &options,
                const std::vector<Received> &received, int thisYear, const std::set<int> &neuFirst,
                const AssetKinds &entered, const std::map<int, double> &foreignWht)
        : deemed(deemed), received(received), entered(entered), kinds(assetKinds(rows, entered)), foreignWht(foreignWht),
          price(parsePrices(prices)), events(allEvents(rows, received, kinds)),
          option2022(options.count(kOptionYear) > 0),
          openFrom(thisYear > 0 ? thisYear : events.empty() ? 0 : events.back().date.tm_year + 1900),
          neuFirst(neuFirst) {
        for (const auto &e: events)
            if (e.kind == Kind::TaxPaid && e.deemedTax && e.domestic && isFund(e.coin)) {
                bankBooked.insert({e.date.tm_year + 1900, e.coin});
            } else if (e.kind == Kind::TaxPaid && e.deemedTax && e.day >= kWithheldFromDay && isFund(e.coin)) {
                covered.insert({e.date.tm_year + 1900 - 1, e.coin});
                bookedIn.insert({e.date.tm_year + 1900, e.coin});
            }
        for (const auto &[key, entry]: deemed) {
            int y = 0, m = 0, d = 0;
            if (!entry.day.empty() && SheetSerde::parseDate(entry.day, y, m, d))
                dated.push_back({DateUtil::epochDay(y, m, d), key});
        }
        std::sort(dated.begin(), dated.end());
        for (const auto &e: events) {
            if (e.kind == Kind::SwapOut) legsOfRow[e.id] |= 1;
            if (e.kind == Kind::SwapIn) legsOfRow[e.id] |= 2;
        }
        for (const auto &e: events)
            if (e.kind == Kind::SwapIn) ++swaps[swapKey(e)].ins;
    }

    void miss(const std::string &key, Unpriced *unpriced) {
        missing.insert(key);
        incomplete[bookYear].insert(key);
        note("NOPRICE", bookId);
        auto &rows = missingRows[key];
        if (rows.empty() || rows.back() != bookId) rows.push_back(bookId);
        if (unpriced != nullptr) unpriced->insert(key);
    }

    //! [amount] in EUR; a missing rate counts 0 and is named in [unpriced].
    double eur(double amount, const std::string &cur, const std::string &day, Unpriced *unpriced = nullptr) {
        if (cur == "EUR") return amount;
        auto it = price.find("FX;" + cur + ";" + day);
        if (it == price.end()) {
            miss(cur + ";" + day, unpriced);
            return 0.0;
        }
        return amount * it->second;
    }

    //! The market value of [e]'s coins when it happened, a missing price like in [eur].
    double marketValue(const Event &e, Unpriced &unpriced) {
        auto it = price.find("PX;" + e.coin + ";" + e.priceDay);
        if (it != price.end()) return e.qty * it->second;
        miss(e.coin + ";" + e.priceDay, &unpriced);
        return 0.0;
    }

    //! What [e] was worth in EUR: the value its row carries, else the market's.
    double valueOf(const Event &e, Unpriced &unpriced) {
        return e.valueCur.empty() ? marketValue(e, unpriced) : eur(e.value, e.valueCur, e.priceDay, &unpriced);
    }

    //! A disposal of [year] whose basis lacks these prices: its gain is too high.
    void inflatedBy(int year, const Unpriced &unpriced) {
        if (!unpriced.empty()) incomplete[year].insert(unpriced.begin(), unpriced.end());
    }

    //! [qty] of [coin] taken from [wallet]'s lots; a shortfall comes from the
    //! coin's other wallets (a transfer the files do not show) before it
    //! counts as sold beyond the known lots.
    Consumed take(const std::string &coin, const std::string &wallet, double qty, long specFrom, bool neuFirstSale) {
        auto &pools = holdings[coin];
        Consumed c = consume(pools[wallet], qty, specFrom, neuFirstSale);
        for (auto &[other, h]: pools) {
            if (c.uncovered <= 0) break;
            if (other == wallet) continue;
            merge(c, consume(h, c.uncovered, specFrom, neuFirstSale));
        }
        return c;
    }

    AssetKind kindOf(const std::string &isin) const {
        const auto it = kinds.find(isin);
        return it == kinds.end() ? AssetKind::Share : it->second;
    }

    bool isFund(const std::string &isin) const { return kindOf(isin) == AssetKind::Fund; }

    //! The ISIN's quantity held over all depots.
    double heldQty(const std::string &isin) {
        double qty = 0;
        for (const auto &[depot, p]: positions[isin]) qty += p.qty;
        return qty;
    }

    void note(const std::string &ref, int id) {
        auto &list = ids[ref];
        if (list.empty() || list.back() != id) list.push_back(id);
    }

    //! An entered deemed distribution on the [qty] units held: income of its
    //! year, self-declared but for the part a bank here withheld the tax on,
    //! and more cost for each depot's units. [bankDone] = the bank's own row
    //! booked its units already.
    void bookDeemed(int year, const std::string &isin, double eurValue, double qty, bool bankDone) {
        double atBank = 0;
        for (auto &[depot, p]: positions[isin]) {
            atBank += p.domestic ? p.qty : 0;
            if (p.domestic && bankDone) continue;
            // The units outside the tax on gains need no cost.
            p.cost += eurValue * p.newQty() / qty;
        }
        SecYear &sy = secYears[year];
        const double bankPart = eurValue * atBank / qty;
        const double withheldPart = bankDone ? 0 : bankPart;
        sy.deemed += eurValue - bankPart + withheldPart;
        if (withheldPart > 0) {
            sy.domestic.deemed += withheldPart;
            sy.domestic.withheld += withheldPart * kRate;
            sy.domestic.any = true;
            sy.withheld += withheldPart * kRate;
        }
        if (qty - atBank > 1e-9) {
            sy.foreign.deemed += eurValue - bankPart;
            sy.foreign.any = true;
        }
    }

    //! Every unit of [isin] lies at a bank here.
    bool allAtBank(const std::string &isin) {
        bool any = false;
        for (const auto &[depot, p]: positions[isin]) {
            if (p.qty <= 1e-9) continue;
            if (!p.domestic) return false;
            any = true;
        }
        return any;
    }

    //! Books the dated entries whose day lies before [day] (all of that day's trades are in).
    void bookDatedBefore(long day) {
        for (; nextDated < dated.size() && dated[nextDated].first < day; ++nextDated) {
            const auto &key = dated[nextDated].second;
            if (!isFund(key.second)) continue;   // the user calls it a share
            const Deemed &entry = deemed.at(key);
            const std::string head = std::to_string(key.first) + ";" + key.second + ";" + num(entry.eur);
            if (dated[nextDated].first >= kWithheldFromDay && bookedIn.count(key) > 0) {
                deemedFunds.push_back("TDC;" + head);
                continue;
            }
            const double qty = heldQty(key.second);
            const bool bankDone = bankBooked.count(key) > 0;
            if (bankDone && allAtBank(key.second)) {
                deemedFunds.push_back("TDC;" + head);
                continue;
            }
            if (qty > 1e-9) bookDeemed(key.first, key.second, entry.eur, qty, bankDone);
            deemedFunds.push_back("TDF;" + head + ";" + entry.day + (qty > 1e-9 ? "" : ";NOTHELD"));
        }
    }

    //! Notes the funds held at [day], the first of a year or a buy's, where nobody withholds then.
    void noteHeldOwn(const std::string &isin, const Position &p, int year, long day) {
        if (p.qty > 1e-9 && !p.domestic && !(p.broker && day >= kWithheldFromDay) && isFund(isin)) heldOwn[year].insert(isin);
    }

    //! An entry the broker's own row stands for: counted too, it would count twice.
    void noteCovered(int year, const std::string &isin, double eurValue) {
        deemedFunds.push_back("TDC;" + std::to_string(year) + ";" + isin + ";" + num(eurValue));
    }

    //! The entry lines of a fund of the closing year that was sold before its end.
    void closeSold(int year) {
        const auto own = heldOwn.find(year);
        if (own == heldOwn.end()) return;
        for (const auto &isin: own->second) {
            if (heldQty(isin) > 1e-9) continue;
            const std::string head = "TDF;" + std::to_string(year) + ";" + isin + ";";
            const auto it = deemed.find({year, isin});
            if (bookedIn.count({year, isin}) > 0) {
                if (it != deemed.end() && it->second.day.empty()) noteCovered(year, isin, it->second.eur);
            } else if (it == deemed.end()) {
                deemedYears.insert(year);
                deemedFunds.push_back(head + "-");
            } else if (it->second.day.empty()) {
                deemedFunds.push_back(head + num(it->second.eur) + ";-;NOTHELD");
            }
        }
    }

    // The deemed pass: closes the years before [year] for the funds held.
    void closeYearsBefore(int year) {
        if (lastYear == 0) lastYear = year;
        for (; lastYear < year; ++lastYear) {
            const long nextYear = DateUtil::epochDay(lastYear + 1, 1, 1);
            bookDatedBefore(nextYear);
            for (const auto &[isin, depots]: positions)
                for (const auto &[depot, p]: depots) noteHeldOwn(isin, p, lastYear + 1, nextYear);
            if (lastYear >= kWithheldFromYear && lastYear >= openFrom) continue;
            closeSold(lastYear);
            const bool withheldYear = lastYear >= kWithheldFromYear;
            for (auto &[isin, depots]: positions) {
                const double qty = heldQty(isin);
                if (!isFund(isin) || qty <= 1e-9) continue;
                const std::string y4 = std::to_string(lastYear);
                const std::string head = "TDF;" + y4 + ";" + isin + ";";
                auto it = deemed.find({lastYear, isin});
                if (it != deemed.end() && !it->second.day.empty()) continue;   // booked on its day
                // Held before the broker withheld: only a row booked in the year itself answers, next
                // year's stands for next year's report.
                const bool own = heldOwn[lastYear].count(isin) > 0;
                if (withheldYear && (own ? bookedIn : covered).count({lastYear, isin}) > 0) {
                    if (it != deemed.end()) noteCovered(lastYear, isin, it->second.eur);
                    continue;
                }
                // The bank books a year's income with the fund's report, the year after.
                const bool bankDone = bankBooked.count({lastYear + 1, isin}) > 0;
                if (bankDone && allAtBank(isin)) {
                    if (it != deemed.end()) noteCovered(lastYear, isin, it->second.eur);
                    continue;
                }
                double atBank = 0;   // of [qty]: taxed by the bank, nothing for the user to look up
                for (const auto &[depot, p]: depots) atBank += p.domestic ? p.qty : 0;
                if (it == deemed.end()) {
                    if (!withheldYear && qty - atBank <= 1e-9) continue;
                    if (!withheldYear || own) {
                        deemedYears.insert(lastYear);
                        deemedFunds.push_back(head + "-");
                        continue;
                    }
                    // Not yet booked by the broker: an estimate, in no total.
                    std::string line = "TDE;" + y4 + ";" + isin + ";" + num(qty) + ";";
                    const auto share = lastPerShare.find(isin);
                    const auto first = price.find("PX;" + isin + ";" + std::to_string(lastYear - 1) + "-12-31");
                    const auto last = price.find("PX;" + isin + ";" + y4 + "-12-31");
                    if (share != lastPerShare.end()) {
                        line += num(share->second.first * qty) + ";SHARE;" + num(share->second.first) + ";" +
                                share->second.second;
                    } else if (first != price.end() && last != price.end()) {
                        // The rule for a fund without reports: 90 % of the
                        // year's gain, at least 10 % of the year-end price.
                        const double perShare = std::max(0.9 * (last->second - first->second), 0.1 * last->second);
                        line += num(perShare * qty) + ";FLAT;" + num(perShare) + ";-";
                    } else {
                        line += "-;NONE;-;-";
                    }
                    deemedFunds.push_back(line);
                    continue;
                }
                bookDeemed(lastYear, isin, it->second.eur, qty, bankDone);
                deemedFunds.push_back(head + num(it->second.eur));
            }
        }
    }

    // Books a disposal's consumed portions: Alt held over a year tax-free,
    // the old regime's (held at most a year) as speculation, Neu at 27.5 %.
    void realize(const Event &e, const std::string &day, double proceeds, const Consumed &c, Year &y) {
        inflatedBy(e.date.tm_year + 1900, c.unpriced);
        const bool oldRegime = e.day < kOldRegimeEndDay;
        const bool neuAtRate = !oldRegime || (option2022 && e.day >= kOptionFromDay);
        auto row = [&](double qty, double share, double basis, const char *tag) {
            disposals.push_back("TD;" + day + ";" + e.coin + ";" + num(qty) + ";" + num(share) + ";" +
                                num(basis) + ";" + num(share - basis) + ";" + tag + (e.domestic ? ";D" : ""));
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
                if (e.domestic) {
                    y.domestic = true;
                    if (gain >= 0) y.domesticGains += gain; else y.domesticLosses += -gain;
                    if (e.taxUnknown && gain > 0.005) ++y.taxUnknown;
                }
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
        bookYear = year;
        bookId = e.id;
        closeYearsBefore(year);
        bookDatedBefore(e.day);
        if (e.kind == Kind::TaxPaid && e.cryptoTax) {
            const double paid = eur(e.value, e.valueCur, e.priceDay);
            years[year].withheld += paid;
            if (e.domestic) {
                years[year].domestic = true;
                years[year].domesticWithheld += paid;
            }
            note("TAXPAID:" + y4, e.id);
            return;
        }
        if (e.kind == Kind::SecBuy || e.kind == Kind::SecSell || e.kind == Kind::Dividend ||
            e.kind == Kind::Interest || e.kind == Kind::TaxPaid) {
            SecYear &sy = secYears[year];
            Position &p = positions[e.coin][e.wallet];
            Scope &scope = e.domestic || (e.broker && e.day >= kWithheldFromDay) ? sy.domestic : sy.foreign;
            scope.any = true;
            switch (e.kind) {
                case Kind::SecBuy: {
                    const double cost = eur(e.value, e.valueCur, e.priceDay, &p.unpriced);
                    const long newFrom = kindOf(e.coin) == AssetKind::Derivative ? kNewDerivativesFromDay : kNewSharesFromDay;
                    if (e.split) {
                        // New shares of a split are as old as the ones they split.
                        if (p.qty > 1e-9) p.altQty += e.qty * p.altQty / p.qty;
                    } else if (e.day < newFrom) {
                        p.altQty += e.qty;
                    }
                    p.qty += e.qty;
                    (!e.split && e.day < newFrom ? p.altCost : p.cost) += cost;
                    p.domestic = e.domestic;
                    p.broker = e.broker;
                    noteHeldOwn(e.coin, p, year, e.day);
                    break;
                }
                case Kind::SecSell: {
                    const double proceeds = eur(e.value, e.valueCur, e.priceDay);
                    // This depot's average first; a shortfall from the
                    // ISIN's other depots (a transfer the files do not show).
                    double sold = 0, basis = 0, altSold = 0, altBasis = 0;
                    auto sellFrom = [&](Position &from) {
                        double part = std::min(e.qty - sold, std::max(0.0, from.qty));
                        const double alt = std::min(part, from.altQty);
                        if (alt > 0) {
                            const double cost = from.altCost * alt / from.altQty;
                            from.altCost -= cost;
                            from.altQty -= alt;
                            from.qty -= alt;
                            altSold += alt;
                            altBasis += cost;
                            sold += alt;
                            part -= alt;
                        }
                        const double cost = part > 0 ? from.cost * part / from.newQty() : 0;
                        if (part > 0) inflatedBy(year, from.unpriced);
                        from.cost -= cost;
                        from.qty -= part;
                        if (from.qty <= 1e-9) from = Position{};
                        sold += part;
                        basis += cost;
                    };
                    sellFrom(p);
                    for (auto &[depot, other]: positions[e.coin]) {
                        if (e.qty - sold <= 1e-9) break;
                        if (depot != e.wallet) sellFrom(other);
                    }
                    if (e.qty - sold > 1e-9) {
                        uncovered[e.coin] += e.qty - sold;
                        ++uncoveredSales[year];
                    }
                    auto sale = [&](double qty, double share, double cost, const std::string &tag) {
                        secDisposals.push_back("TSD;" + day + ";" + e.coin + ";" + num(qty) + ";" + num(share) + ";" +
                                               num(cost) + ";" + num(share - cost) + ";" + tag);
                    };
                    const double altShare = altSold > 0 ? proceeds * altSold / e.qty : 0;
                    if (altSold > 0) sale(altSold, altShare, altBasis, "ALT");
                    ++sy.disposals;
                    if (e.qty - altSold > 1e-9) {
                        const double share = proceeds - altShare;
                        const double gain = share - basis;
                        if (gain >= 0) sy.gains += gain; else sy.losses += -gain;
                        if (gain >= 0) scope.gains += gain; else scope.losses += -gain;
                        if (kindOf(e.coin) == AssetKind::Derivative)
                            (gain >= 0 ? scope.derivGains : scope.derivLosses) += std::fabs(gain);
                        if (e.statementSale && gain > 0.005 && e.day >= kWithheldFromDay) taxedSales.push_back({year, e.day});
                        const int kz = E1kv::securitySaleKennzahl(year, &scope == &sy.domestic,
                                                                  kindOf(e.coin) == AssetKind::Derivative, gain);
                        sale(e.qty - altSold, share, basis, kz > 0 ? std::to_string(kz) : "-");
                    }
                    note("SSELL:" + y4, e.id);
                    if (e.qty - sold > 1e-9) note("UNCOVERED:" + e.coin, e.id);
                    break;
                }
                case Kind::Dividend:
                case Kind::Interest: {
                    const bool interest = e.kind == Kind::Interest;
                    double gross = eur(e.value, e.valueCur, e.priceDay);
                    if (e.net && e.day >= kWithheldFromDay) {
                        // The statement credits the income NET of the KESt
                        // (no tax row of its own): gross it up, the
                        // difference is tax already paid.
                        const double net = gross;
                        gross = grossOf(e, net);
                        sy.withheld += gross - net;
                        scope.withheld += gross - net;
                        note("TAXPAID:" + y4, e.id);
                    }
                    (interest ? sy.interest : sy.dividends) += gross;
                    (interest ? scope.interest : e.fund ? scope.fundDistributions : scope.dividends) += gross;
                    if (e.net && !interest && !e.fund) scope.netDividends += gross;
                    note((interest ? "INT:" : "DIV:") + y4, e.id);
                    break;
                }
                case Kind::TaxPaid: {
                    const double paid = eur(e.value, e.valueCur, e.priceDay);
                    sy.withheld += paid;
                    scope.withheld += paid;
                    // The KESt withheld on a deemed distribution stands for
                    // the distribution itself: count the income it taxed.
                    if (e.deemedTax && (e.domestic || e.day >= kWithheldFromDay)) {
                        sy.deemed += paid / kRate;
                        scope.deemed += paid / kRate;
                        // Taxed now, so a later sale must not tax it again.
                        if (p.qty > 1e-9) {
                            p.cost += paid / kRate * p.newQty() / p.qty;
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
        Holding &h = holdings[e.coin][e.wallet];
        // The taxpayer's choice for the year: Neu sold before Alt (new regime only).
        const bool neuFirstSale = e.day >= kOldRegimeEndDay && neuFirst.count(year) > 0;
        switch (e.kind) {
            case Kind::Buy: {
                Unpriced unpriced;
                const double cost = valueOf(e, unpriced);
                acquire(h, e.day, e.qty, cost, false, unpriced);
                break;
            }
            case Kind::Income: {
                // Taxed on receipt at its value then, which is also its cost.
                Unpriced unpriced;
                const double value = valueOf(e, unpriced);
                acquire(h, e.day, e.qty, value, false, unpriced);
                years[year].income += value;
                if (e.domestic) {
                    years[year].domestic = true;
                    years[year].domesticIncome += value;
                }
                note("INCOME:" + y4, e.id);
                break;
            }
            case Kind::Reward:
                acquire(h, e.day, e.qty, 0, false);
                ++years[year].rewards;
                if (e.day < kOldRegimeEndDay) ++years[year].oldRewards;
                note("REWARD:" + y4, e.id);
                break;
            case Kind::TransferIn: {
                const Received *mark = e.split ? nullptr : detail::markOf(received, e);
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
                Unpriced unpriced;
                const double value = valueOf(e, unpriced);
                acquire(h, e.day, e.qty, value, false, unpriced);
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
                // A move takes out only its fee; its lots keep their days
                // and cost in the wallet they reach.
                if (e.qty > 0) take(e.coin, e.wallet, e.qty, std::numeric_limits<long>::max(), false);
                if (e.moved && e.moveQty > 0 && e.moveTo != e.wallet) {
                    auto &pools = holdings[e.coin];
                    double left = moveLots(pools[e.wallet], pools[e.moveTo], e.moveQty);
                    for (auto &[other, from]: pools) {
                        if (left <= 0) break;
                        if (other != e.wallet && other != e.moveTo) left = moveLots(from, pools[e.moveTo], left);
                    }
                }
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
                    const Consumed c = take(e.coin, e.wallet, e.qty, std::numeric_limits<long>::max(), neuFirstSale);
                    carried += c.neuBasis;
                    Unpriced unpriced = c.unpriced;
                    if (c.altQty > 0) {
                        // Alt swapped: a (tax-free) sale at the market value,
                        // which is the in coin's cost (EStR Rz 6103k).
                        const double value = marketValue(e, unpriced);
                        Consumed alt;
                        alt.altQty = c.altQty;
                        alt.altCost = c.altCost;
                        alt.oldestAltDay = c.oldestAltDay;
                        Year &y = years[year];
                        ++y.disposals;
                        note("SELL:" + y4, e.id);
                        realize(e, day, value, alt, y);
                        carried += value * c.altQty / e.qty;
                    }
                    g.unpriced.insert(unpriced.begin(), unpriced.end());
                    if (c.uncovered > 0) {
                        uncovered[e.coin] += c.uncovered;
                        note("UNCOVERED:" + e.coin, e.id);
                    }
                    break;
                }
                // Old regime: a swap is a sale at the out coin's market value.
                g.realizes = true;
                Consumed c = take(e.coin, e.wallet, e.qty, DateUtil::sameDayYearBefore(e.day), false);
                // With the option a Neu swap is tax-neutral: its basis carries,
                // only Alt coins in it are sold and need the market value.
                const bool neutral = option2022 && e.day >= kOptionFromDay;
                Unpriced unpriced;
                Year &y = years[year];
                double value = 0;
                if (!neutral || c.altQty + c.specAltQty > 0) {
                    value = marketValue(e, unpriced);
                    ++y.disposals;
                    note("SELL:" + y4, e.id);
                }
                if (neutral) {
                    const double neuShare = value * (c.neuQty + c.uncovered) / e.qty;
                    carried += c.neuBasis + (value - neuShare);
                    if (c.neuQty + c.uncovered > 0) ++y.optionSales;
                    g.unpriced.insert(c.unpriced.begin(), c.unpriced.end());
                    Consumed alt = c;
                    alt.neuQty = alt.uncovered = alt.neuBasis = 0;
                    realize(e, day, value, alt, y);
                } else {
                    carried += value;
                    realize(e, day, value, c, y);
                }
                g.unpriced.insert(unpriced.begin(), unpriced.end());
                if (c.uncovered > 0) {
                    uncovered[e.coin] += c.uncovered;
                    if (!neutral) ++uncoveredSales[year];
                    note("UNCOVERED:" + e.coin, e.id);
                }
                break;
            }
            case Kind::SwapIn: {
                // An unpaired credit (no out leg before it) carries nothing.
                const SwapGroup &g = swaps[swapKey(e)];
                const double cost = g.outSeen && g.ins > 0 ? g.carried / g.ins : 0;
                acquire(h, e.day, e.qty, cost, !(g.realizes && g.outSeen), g.unpriced);
                break;
            }
            case Kind::Sell: {
                Unpriced unpriced;
                const double proceeds = valueOf(e, unpriced);
                const long specFrom = e.day < kOldRegimeEndDay ? DateUtil::sameDayYearBefore(e.day)
                                                               : std::numeric_limits<long>::max();
                const Consumed c = take(e.coin, e.wallet, e.qty, specFrom, neuFirstSale);
                Year &y = years[year];
                ++y.disposals;
                note("SELL:" + y4, e.id);
                realize(e, day, proceeds, c, y);
                if (c.uncovered > 0) {
                    uncovered[e.coin] += c.uncovered;
                    ++uncoveredSales[year];
                    note("UNCOVERED:" + e.coin, e.id);
                }
                break;
            }
            case Kind::LeftOut:
                ++leftOut[year];
                note("LEFTOUT:" + y4, e.id);
                break;
            case Kind::Skip:
                ++skipped[e.skipped];
                note("SKIPPED:" + e.skipped, e.id);
                break;
            default:
                break;
        }
    }

    //! Dividends a statement showed after the foreign tax, before any KESt:
    //! the tax is due on the gross, so the entered foreign tax goes on top -
    //! its share, when other dividends of the year came gross.
    void grossUpForeignTax() {
        for (auto &[year, sy]: secYears) {
            const auto entry = foreignWht.find(year);
            const double net = sy.foreign.netDividends;
            const double all = sy.foreign.dividends + sy.domestic.dividends;
            if (entry == foreignWht.end() || net <= 0 || all <= 0) continue;
            const double tax = entry->second * net / all;
            sy.foreign.dividends += tax;
            sy.dividends += tax;
        }
    }

    std::vector<std::string> report() const {
        std::vector<std::string> out;
        for (const auto &[year, y]: years) {
            const double net = y.gains - y.losses + y.income;
            out.push_back("TY;" + std::to_string(year) + ";" + num(y.gains) + ";" + num(y.losses) + ";" +
                          num(y.taxFreeAlt) + ";" + num(net) + ";" + num(std::max(0.0, net) * kRate) + ";" +
                          std::to_string(y.disposals) + ";" + std::to_string(y.rewards) + ";" + num(y.specGains) +
                          ";" + num(y.specLosses) + ";" + num(y.income));
            if (y.domestic)
                out.push_back("TX;" + std::to_string(year) + ";" + num(y.domesticGains) + ";" + num(y.domesticLosses) +
                              ";" + num(y.domesticIncome) + ";" + num(y.domesticWithheld) + ";" +
                              std::to_string(y.taxUnknown));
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
                              num(s->deemed) + ";" + num(s->withheld) + ";" + num(s->derivGains) + ";" +
                              num(s->derivLosses) + ";" + num(s->netDividends));
            }
        }
        for (const auto &[isin, depots]: positions)
            if (IdUtil::isIsin(isin))
                out.push_back("TSK;" + isin + ";" + nameOf(kindOf(isin)) + ";" + (entered.count(isin) > 0 ? "SET" : "AUTO"));
        // The year's 27.5 % income offset across crypto and securities
        // (§ 27 Abs 8 EStG, in the assessment): losses of one side reduce
        // the other's gains; bank interest (25 %) takes no loss.
        std::set<int> allYears;
        for (const auto &[year, y]: years) allYears.insert(year);
        for (const auto &[year, sy]: secYears) allYears.insert(year);
        for (const int year: allYears) {
            double base = 0, interest = 0, withheld = 0;
            if (const auto y = years.find(year); y != years.end()) {
                base += y->second.gains - y->second.losses + y->second.income;
                withheld += y->second.withheld;
            }
            if (const auto sy = secYears.find(year); sy != secYears.end()) {
                base += sy->second.gains - sy->second.losses + sy->second.dividends + sy->second.deemed;
                interest = sy->second.interest;
                withheld += sy->second.withheld;
            }
            const double estimate = std::max(0.0, base) * kRate + std::max(0.0, interest) * kInterestRate;
            out.push_back("TC;" + std::to_string(year) + ";" + num(base) + ";" + num(interest) + ";" + num(estimate) +
                          ";" + num(withheld));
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
        for (const auto &[year, count]: uncoveredSales)
            out.push_back("TW;UNCOVEREDIN;" + std::to_string(year) + ";" + std::to_string(count));
        for (const auto &m: missing) out.push_back("TW;NOPRICE;" + m);
        for (const auto &[year, prices]: incomplete)
            out.push_back("TW;INCOMPLETE;" + std::to_string(year) + ";" + std::to_string(prices.size()));
        for (const auto &[year, count]: leftOut)
            out.push_back("TW;LEFTOUT;" + std::to_string(year) + ";" + std::to_string(count));
        for (const auto &[kind, count]: skipped) out.push_back("TW;SKIPPED;" + kind + ";" + std::to_string(count));
        for (const auto &[year, count]: unpairedIn)
            out.push_back("TW;UNPAIREDIN;" + std::to_string(year) + ";" + std::to_string(count));
        for (const auto &[year, value]: paidIn) out.push_back("TOI;" + std::to_string(year) + ";" + num(value));
        for (const auto &g: giftBasis) out.push_back("TW;GIFTBASIS;" + g);
        // A year's own list: its rows and those behind the cost of what it sold.
        for (const auto &[year, prices]: incomplete) {
            std::set<int> rows;
            for (const auto &key: prices)
                if (const auto at = missingRows.find(key); at != missingRows.end()) rows.insert(at->second.begin(), at->second.end());
            std::string list;
            for (const int id: rows) list += (list.empty() ? "" : ",") + std::to_string(id);
            if (!list.empty()) out.push_back("TI;NOPRICE:" + std::to_string(year) + ";" + list);
        }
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
                                 const DeemedEntries &deemed,
                                 const std::set<int> &options,
                                 const std::vector<Received> &received, int thisYear,
                                 const std::set<int> &neuFirst, const AssetKinds &entered,
                                 const std::map<int, double> &foreignWht) {
    Computation run(rows, prices, deemed, options, received, thisYear, neuFirst, entered, foreignWht);
    for (const auto &e: run.events) run.book(e);
    // Funds still held run up to the year before the broker withholds, or
    // up to the open year when it is known.
    if (run.lastYear != 0) run.closeYearsBefore(std::max({run.lastYear + 1, kWithheldFromYear, thisYear}));
    run.bookDatedBefore(std::numeric_limits<long>::max());
    run.grossUpForeignTax();
    return run.report();
}

IncomeData income(const std::vector<BaseTransaction> &rows, const std::string &prices) {
    const std::map<std::string, double> price = parsePrices(prices);
    IncomeData out;
    const std::vector<Event> events = allEvents(rows, {}, assetKinds(rows));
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
                out.held[e.coin] = std::max(0.0, out.held[e.coin] - e.qty);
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
                    auto it = price.find("FX;" + e.valueCur + ";" + e.priceDay);
                    r.priced = it != price.end();
                    value = r.priced ? e.value * it->second : 0.0;
                }
                if (r.tax) {
                    r.withheld = value;
                } else {
                    r.gross = grossOf(e, value);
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
