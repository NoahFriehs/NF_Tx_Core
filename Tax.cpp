#include "Tax.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>
#include <map>
#include <regex>
#include <set>

#include "BalanceSheet.h"
#include "FlatexNote.h"
#include "TradeRepublic.h"
#include "Util/Util.h"

namespace {

// Neuvermögen begins on this day (KryptowährungsVO).
constexpr long kNeuFromDay = 18687;   // 2021-03-01
// Sales and swaps before this day fall under the speculation rule
// (§ 31 EStG): held at most a year -> speculation income, else tax-free.
constexpr long kOldRegimeEndDay = 19052;   // 2022-03-01
// Neu sales from this day to the regime end may be taxed at 27.5 % on
// application (§ 124b Z 384 lit. c EStG): the year's "TO" option.
constexpr long kOptionFromDay = 18993;   // 2022-01-01
constexpr int kOptionYear = 2022;
constexpr double kRate = 0.275;
// Interest on bank deposits (the broker's cash account) is taxed at 25 %
// and securities losses do not offset it.
constexpr double kInterestRate = 0.25;
// Trade Republic withholds the Austrian KESt from this year on.
constexpr int kWithheldFromYear = 2025;

long epochDay(const std::tm &t) {
    // days_from_civil (Howard Hinnant)
    int y = t.tm_year + 1900;
    const unsigned m = static_cast<unsigned>(t.tm_mon + 1);
    const unsigned d = static_cast<unsigned>(t.tm_mday);
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<long>(era) * 146097 + static_cast<long>(doe) - 719468;
}

//! The same calendar day a year earlier (29 Feb -> 28 Feb).
long oneYearBefore(long day) {
    // civil_from_days (Howard Hinnant), then days_from_civil via epochDay.
    const long z = day + 719468;
    const long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    const long y = static_cast<long>(yoe) + era * 400 + (m <= 2);
    std::tm t{};
    t.tm_year = static_cast<int>(y - 1 - 1900);
    t.tm_mon = static_cast<int>(m) - 1;
    t.tm_mday = (m == 2 && d == 29) ? 28 : static_cast<int>(d);
    return epochDay(t);
}

std::string dayOf(const std::tm &t) {
    return SheetSerde::formatDate(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

std::string num(double v) { return SheetSerde::formatDecimalSigned(v); }

enum class Kind {
    Buy, Sell, Reward, TransferIn, TransferOut, SwapOut, SwapIn, Ignore, Skip,
    // securities (an ISIN) and the broker's cash income / tax rows
    SecBuy, SecSell, Dividend, Interest, TaxPaid
};

//! One tax event of a row. A BlockPit swap row yields two (out + in).
struct Event {
    Kind kind = Kind::Skip;
    int id = 0;   // the row's transaction id (the drill-down lists)
    std::tm date{};
    long day = 0;
    long long minute = 0;
    std::string coin;
    double qty = 0;
    //! The value side: EUR after pricing; [valueCur] empty = none carried.
    double value = 0;
    std::string valueCur;
    std::string skipped;   // the row kind, for Kind::Skip
    //! One leg of a move between the user's own wallets (paired in allEvents).
    bool moved = false;
    //! A stock split's new shares (never one side of a move).
    bool split = false;
    //! Coins spent on a fee or lost: out of the lots, never one side of a move.
    bool cost = false;
    //! Broker income as the statement shows it: net of the withheld KESt
    //! (the PDF) or gross with its own tax row (the transaction export).
    bool net = false;
    //! A broker tax row of its own ("Steuern"), not a deemed-distribution tax.
    bool brokerTaxRow = false;
    //! The KESt withheld on a fund's deemed distribution.
    bool deemedTax = false;
    //! A sale booked from the broker's statement (proceeds after its tax).
    bool statementSale = false;
    //! An Austrian source (a domestic mapping profile): the KESt is withheld.
    bool domestic = false;
    //! A Trade Republic row: it withholds the KESt from kWithheldFromYear on.
    bool broker = false;
    //! Income from a fund (an IE/LU ISIN named in the row).
    bool fund = false;
    //! The security an income row names ("" = none, e.g. cash interest).
    std::string named;
};

bool isIsin(const std::string &c) {
    static const std::regex isin("^[A-Z]{2}[A-Z0-9]{9}[0-9]$");
    return std::regex_match(c, isin);
}

//! Fiat, or a security wallet (an ISIN): neither is crypto, the crypto
//! rules leave them out.
bool isFiat(const std::string &c) {
    return c.empty() || BaseTransaction::isFiatCurrency(c) || isIsin(c);
}

//! A fund (ETF) ISIN: Irish or Luxembourg domicile.
bool isFundIsin(const std::string &c) {
    return isIsin(c) && (c.rfind("IE", 0) == 0 || c.rfind("LU", 0) == 0);
}

//! A CDC row's amounts are in its native currency (kept in notes; a row
//! converted at import reads "EUR (USD -12.5)"). Notes that are no
//! currency code (a manual row's note, a Curve category) mean EUR.
std::string nativeCurrencyOf(const BaseTransaction &tx, const TransactionData &d) {
    (void) tx;
    // A manual row's notes are the user's text ("DCA buy"), never a code.
    if (d.transactionHash.rfind("manual:", 0) == 0) return "EUR";
    const std::string code = leadingNotesCurrency(d.notes);
    return code.empty() ? "EUR" : code;
}

//! The Trade Republic cash row kind ("Trade Republic Ertrag" -> "Ertrag").
std::string brokerKindOf(const TransactionData &d, const std::string &typeString) {
    static const std::string prefix = "Trade Republic ";
    if (d.currencyType != "EUR" || typeString.rfind(prefix, 0) != 0) return {};
    return typeString.substr(prefix.size());
}

//! The row kind a mapped import wrote into the hash ("mp:<profile>:<KIND>[:<id>]").
std::string mappedKindOf(const std::string &hash) {
    const bool mapped = hash.rfind("mp:", 0) == 0 || hash.rfind("mpd:", 0) == 0;
    if (!mapped) return {};
    const size_t a = hash.find(':');
    const size_t b = hash.find(':', a + 1);
    if (b == std::string::npos) return {};
    const size_t c = hash.find(':', b + 1);
    return hash.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
}

std::vector<Event> eventsOf(const BaseTransaction &tx) {
    const TransactionData d = tx.getTransactionData();
    Event e;
    // flatex.at is an Austrian bank: it withholds the KESt.
    e.domestic = d.transactionHash.rfind("mpd:", 0) == 0 || FlatexNote::isFlatexHash(d.transactionHash);
    e.broker = TrStatement::isTradeRepublicHash(d.transactionHash);
    e.date = d.transactionDate;
    e.day = epochDay(d.transactionDate);
    e.minute = static_cast<long long>(e.day) * 1440 + d.transactionDate.tm_hour * 60 + d.transactionDate.tm_min;
    const std::string coin = d.currencyType;
    const std::string to = d.toCurrencyType;
    const double amount = static_cast<double>(d.amount);
    const double toAmount = static_cast<double>(d.toAmount);
    const double native = std::fabs(static_cast<double>(d.nativeAmount));
    const std::string nativeCur = nativeCurrencyOf(tx, d);
    e.id = d.transactionId;

    auto make = [&](Kind k, const std::string &c, double q, double v, const std::string &vc) {
        Event x = e;
        x.kind = k;
        x.coin = c;
        x.qty = q;
        x.value = v;
        x.valueCur = vc;
        return x;
    };
    auto skip = [&](const std::string &why) {
        Event x = e;
        x.kind = Kind::Skip;
        x.skipped = why;
        return std::vector<Event>{x};
    };

    if (isIsin(coin)) {
        // A security: bought (a positive purchase), sold (a negative manual
        // purchase or the broker's sale with its EUR proceeds).
        switch (tx.getTransactionType()) {
            case crypto_purchase:
                if (amount > 0) return {make(Kind::SecBuy, coin, amount, native, nativeCur)};
                if (amount < 0) return {make(Kind::SecSell, coin, -amount, native, nativeCur)};
                return {};
            case crypto_viban_exchange: {
                Event x = make(Kind::SecSell, coin, std::fabs(amount), to == "EUR" ? toAmount : native,
                               to == "EUR" ? "EUR" : nativeCur);
                x.statementSale = d.transactionHash.rfind(TrStatement::kStatementTag, 0) == 0;
                // A flatex sale: its proceeds before the KESt (to-side), the cash after it (native).
                if (FlatexNote::isFlatexHash(d.transactionHash) && to == "EUR" && toAmount - native > 0.005) {
                    Event tax = make(Kind::TaxPaid, "EUR", 0, toAmount - native, "EUR");
                    tax.brokerTaxRow = true;
                    return {x, tax};
                }
                return {x};
            }
            default:
                return {};
        }
    }
    // Income names its security: a fund's distribution is reported apart.
    static const std::regex isinIn("[A-Z]{2}[A-Z0-9]{9}[0-9]");
    {
        std::smatch m;
        if (std::regex_search(d.description, m, isinIn)) {
            e.named = m.str();
            e.fund = isFundIsin(e.named);
        }
    }
    // A mapped file's cash income and tax rows (gross, the tax its own row).
    const std::string mapped = isFiat(coin) && !isIsin(coin) ? mappedKindOf(d.transactionHash) : std::string();
    if (mapped == "DIVIDEND" || mapped == "INTEREST") {
        return {make(mapped == "DIVIDEND" ? Kind::Dividend : Kind::Interest, "EUR", 0, amount, coin.empty() ? "EUR" : coin)};
    }
    if (mapped == "TAX") {
        Event x = make(Kind::TaxPaid, "EUR", 0, -amount, coin.empty() ? "EUR" : coin);
        x.brokerTaxRow = true;
        return {x};
    }
    const std::string broker = brokerKindOf(d, tx.getTransactionTypeString());
    // A debit typed "Ertrag" (TR's "Dividend equivalent") is the KESt the
    // broker withholds on a fund's deemed distribution - tax paid, not a
    // negative dividend.
    if (broker == "Ertrag" && amount < 0) {
        // "Dividend equivalent for ISIN IE00...": the fund it was for.
        std::smatch m;
        const std::string fund = std::regex_search(d.description, m, isinIn) ? m.str() : "EUR";
        Event x = make(Kind::TaxPaid, fund, 0, -amount, "EUR");
        x.deemedTax = true;
        return {x};
    }
    // "(brutto)": the transaction export's gross income, its tax a row of its own.
    if (broker == "Ertrag" || broker == "Ertrag (brutto)") {
        Event x = make(Kind::Dividend, "EUR", 0, amount, "EUR");
        x.net = broker == "Ertrag";
        return {x};
    }
    if (broker == "Zinsen" || broker == "Zinsen (brutto)") {
        Event x = make(Kind::Interest, "EUR", 0, amount, "EUR");
        x.net = broker == "Zinsen";
        return {x};
    }
    if (broker == "Steuern") {
        Event x = make(Kind::TaxPaid, "EUR", 0, -amount, "EUR");
        x.brokerTaxRow = true;
        return {x};
    }

    switch (tx.getTransactionType()) {
        case crypto_purchase:
            if (isFiat(coin)) return {};
            if (!to.empty() && isFiat(to) && toAmount > 0) {
                // BlockPit trade against fiat: signed amount, fiat to-side.
                if (amount >= 0) return {make(Kind::Buy, coin, amount, toAmount, to)};
                return {make(Kind::Sell, coin, -amount, toAmount, to)};
            }
            // A negative purchase is a sale (a manual Sell): its native is the proceeds.
            if (amount < 0) return {make(Kind::Sell, coin, -amount, native, nativeCur)};
            if (amount == 0) return skip("crypto_purchase");
            return {make(Kind::Buy, coin, amount, native, nativeCur)};
        case viban_purchase:
            if (to.empty() || isFiat(to) || toAmount <= 0) return skip("viban_purchase");
            return {make(Kind::Buy, to, toAmount, coin == "EUR" ? std::fabs(amount) : native,
                         coin == "EUR" ? "EUR" : nativeCur)};
        case crypto_viban_exchange:
            if (isFiat(coin)) return {};
            return {make(Kind::Sell, coin, std::fabs(amount), to == "EUR" ? toAmount : native,
                         to == "EUR" ? "EUR" : nativeCur)};
        case crypto_withdrawal:
            if (isFiat(coin)) return {};
            return {make(Kind::TransferOut, coin, std::fabs(amount), 0, "")};
        case crypto_deposit:
            if (isFiat(coin)) return {};
            // CDC carries the arrival value; BlockPit does not.
            return {make(Kind::TransferIn, coin, std::fabs(amount), native, native > 0 ? nativeCur : "")};
        case crypto_transfer:
            if (isFiat(coin)) return {};
            if (amount >= 0) return {make(Kind::TransferIn, coin, amount, 0, "")};
            return {make(Kind::TransferOut, coin, -amount, 0, "")};
        case stock_split:
            // The new shares at 0 €: the basis spreads over them (a moving
            // average halves on a 2:1 split); no price needed, no income.
            if (isFiat(coin) || amount <= 0) return {};
            {
                Event x = make(Kind::TransferIn, coin, amount, 0, "EUR");
                x.split = true;
                return {x};
            }
        case supercharger_reward_to_app_credited:
        case crypto_earn_interest_paid:
        case referral_card_cashback:
        case reimbursement:
        case admin_wallet_credited:
        case crypto_airdrop_credited:
        case crypto_bounty_credited:
        case crypto_gift_received:
            if (isFiat(coin)) return {};
            if (amount < 0) return {make(Kind::TransferOut, coin, -amount, 0, "")};
            return {make(Kind::Reward, coin, amount, 0, "")};
        case card_cashback_reverted:
            if (isFiat(coin)) return {};
            return {make(Kind::TransferOut, coin, std::fabs(amount), 0, "")};
        case crypto_wallet_swap_debited:
        case dust_conversion_debited:
            if (isFiat(coin)) return {};
            return {make(Kind::SwapOut, coin, std::fabs(amount), 0, "")};
        case crypto_wallet_swap_credited:
        case dust_conversion_credited:
            if (isFiat(coin)) return {};
            return {make(Kind::SwapIn, coin, std::fabs(amount), 0, "")};
        case supercharger_deposit:
        case supercharger_withdrawal:
        case crypto_earn_program_created:
        case crypto_earn_program_withdrawn:
        case lockup_lock:
        case rewards_platform_deposit_credited:
            return {};   // moves inside the exchange
        case STRING:
            if (!to.empty() && toAmount > 0 && !coin.empty()) {
                if (isFiat(to)) {
                    if (isFiat(coin)) return {};
                    return {make(Kind::Buy, coin, std::fabs(amount), toAmount, to)};
                }
                if (isFiat(coin)) return {make(Kind::Sell, to, toAmount, std::fabs(amount), coin)};
                // BlockPit crypto -> crypto: the out leg first.
                return {make(Kind::SwapOut, to, toAmount, 0, ""), make(Kind::SwapIn, coin, std::fabs(amount), 0, "")};
            }
            if (isFiat(coin)) return {};
            if (amount < 0 && (d.transactionTypeString == "Fee" || d.transactionTypeString == "Lost")) {
                // A network fee or a lost balance: the coins leave the lots
                // at their cost, with no proceeds and no price needed.
                Event x = make(Kind::TransferOut, coin, -amount, 0, "");
                x.cost = true;
                return {x};
            }
            return skip(d.transactionTypeString.empty() ? "unknown" : d.transactionTypeString);
        default:
            if (isFiat(coin)) return {};
            return skip(d.transactionTypeString.empty() ? "unknown" : d.transactionTypeString);
    }
}

struct Lot {
    long day;
    double qty;
    bool alt;
    double altCost;   // the Alt lot's acquisition cost (carried by a swap)
};

struct Holding {
    std::deque<Lot> lots;   // acquisition order = date order
    double neuQty = 0;
    double neuCost = 0;     // the moving-average pool of the Neu lots
};

struct Consumed {
    double altQty = 0, altCost = 0, neuQty = 0, neuBasis = 0, uncovered = 0;
    //! Alt lots bought on or after the consume's [specFrom]: held at most a year.
    double specAltQty = 0, specAltCost = 0;
    long oldestAltDay = 0;
};

//! Takes [qty] FIFO; Alt lots bought on or after [specFrom] count as
//! specAlt (the default: none).
Consumed consume(Holding &h, double qty, long specFrom = std::numeric_limits<long>::max()) {
    Consumed c;
    double left = qty;
    while (left > 1e-12 && !h.lots.empty()) {
        Lot &lot = h.lots.front();
        const double part = std::min(left, lot.qty);
        if (lot.alt) {
            const double cost = lot.qty > 0 ? lot.altCost * part / lot.qty : 0;
            lot.altCost -= cost;
            if (lot.day >= specFrom) {
                c.specAltCost += cost;
                c.specAltQty += part;
            } else {
                if (c.altQty == 0) c.oldestAltDay = lot.day;
                c.altCost += cost;
                c.altQty += part;
            }
        } else {
            const double basis = h.neuQty > 0 ? h.neuCost * part / h.neuQty : 0;
            c.neuBasis += basis;
            c.neuQty += part;
            h.neuCost -= basis;
            h.neuQty -= part;
        }
        lot.qty -= part;
        left -= part;
        if (lot.qty <= 1e-12) h.lots.pop_front();
    }
    if (h.lots.empty()) {
        h.neuQty = 0;   // rounding dust
        h.neuCost = 0;
    }
    // A remainder this small is the float residue of earlier part-sales and
    // swaps, not a sale beyond the known buys.
    const double dust = std::max(1e-12, qty * 1e-9);
    c.uncovered = left > dust ? left : 0.0;
    return c;
}

void acquire(Holding &h, long day, double qty, double cost, bool forceNeu) {
    if (qty <= 0) return;
    const bool alt = !forceNeu && day < kNeuFromDay;
    h.lots.push_back({day, qty, alt, alt ? cost : 0});
    if (!alt) {
        h.neuQty += qty;
        h.neuCost += cost;
    }
}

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
    size_t start = 0;
    while (start <= prices.size()) {
        const size_t end = std::min(prices.find('|', start), prices.size());
        const std::string line = prices.substr(start, end - start);
        const size_t semi = line.rfind(';');
        double v = 0;
        if (semi != std::string::npos && SheetSerde::parseDecimal(line.substr(semi + 1), v) && v > 0)
            price[line.substr(0, semi)] = v;
        start = end + 1;
    }
    return price;
}

//! A statement's NET income in a withholding year stands for this gross
//! (no tax row of its own); otherwise the amount is the gross.
double grossOf(const Event &e, double eurValue, int year) {
    if (!(e.net && year >= kWithheldFromYear)) return eurValue;
    return eurValue / (1.0 - (e.kind == Kind::Interest ? kInterestRate : kRate));
}

//! How far apart a withdrawal and its deposit may be, and how much less may
//! arrive (the network fee), for the two to be one move between own wallets.
constexpr long long kMoveWindowMinutes = 48 * 60;
constexpr double kMoveFeeShare = 0.02;
//! A deposit this close to its withdrawal may lack more: a small transfer's
//! network fee (0.00002 BTC on 0.0003 BTC). The save keeps no fee amount,
//! so the rule cannot read the withdrawal's own fee.
constexpr long long kQuickMoveMinutes = 15;
constexpr double kQuickMoveFeeShare = 0.10;

//! Pairs each withdrawal with the nearest-in-time deposit of the same coin
//! that fits the window and the fee share: a move keeps the coins' lots
//! (acquisition day, basis), so the deposit is dropped and the withdrawal
//! only takes out what the fee cost. Unpaired legs stay transfers.
void pairMoves(std::vector<Event> &events) {
    std::vector<bool> taken(events.size(), false);
    for (size_t o = 0; o < events.size(); ++o) {
        Event &out = events[o];
        if (out.kind != Kind::TransferOut || out.cost || out.qty <= 0) continue;
        size_t best = events.size();
        long long bestGap = 0;
        for (size_t i = 0; i < events.size(); ++i) {
            const Event &in = events[i];
            if (taken[i] || in.kind != Kind::TransferIn || in.split || in.coin != out.coin) continue;
            const long long gap = std::llabs(in.minute - out.minute);
            if (gap > kMoveWindowMinutes) continue;
            const double feeShare = gap <= kQuickMoveMinutes ? kQuickMoveFeeShare : kMoveFeeShare;
            if (in.qty > out.qty * (1 + 1e-9) || out.qty - in.qty > feeShare * out.qty) continue;
            if (best == events.size() || gap < bestGap) {
                best = i;
                bestGap = gap;
            }
        }
        if (best == events.size()) continue;
        taken[best] = true;
        Event &in = events[best];
        in.kind = Kind::Ignore;
        in.moved = true;
        out.moved = true;
        out.qty = std::max(0.0, out.qty - in.qty);
    }
}

std::vector<Event> allEvents(const std::vector<BaseTransaction> &rows) {
    std::vector<Event> events;
    for (const auto &tx: rows) {
        for (auto &e: eventsOf(tx)) events.push_back(std::move(e));
    }
    // Chronological; within one minute the out legs of a swap come first.
    std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) {
        if (a.minute != b.minute) return a.minute < b.minute;
        return (a.kind == Kind::SwapIn) < (b.kind == Kind::SwapIn);
    });
    pairMoves(events);
    return events;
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
        if (isFundIsin(e.coin) && e.kind == Kind::SecBuy) fundQty[e.coin] += e.qty;
        if (isFundIsin(e.coin) && e.kind == Kind::SecSell) fundQty[e.coin] = std::max(0.0, fundQty[e.coin] - e.qty);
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

std::vector<std::string> compute(const std::vector<BaseTransaction> &rows, const std::string &prices,
                                 const std::map<std::pair<int, std::string>, double> &deemed,
                                 const std::set<int> &options,
                                 const std::vector<Received> &received, int thisYear) {
    const std::map<std::string, double> price = parsePrices(prices);   // "FX;USD;2024-03-01" -> value

    std::vector<std::string> warnings;
    std::set<std::string> missing;
    auto eur = [&](double amount, const std::string &cur, const std::string &day) {
        if (cur == "EUR") return amount;
        auto it = price.find("FX;" + cur + ";" + day);
        if (it == price.end()) {
            missing.insert(cur + ";" + day);
            return 0.0;
        }
        return amount * it->second;
    };

    std::map<std::string, Holding> holdings;
    std::map<int, Year> years;
    std::map<std::string, int> skipped;
    std::map<std::string, double> uncovered;
    std::map<int, int> unpairedIn;   // year -> deposits with no matching withdrawal
    std::map<int, double> paidIn;    // year -> coins received as a payment, EUR
    std::set<std::string> giftBasis; // "coin;day" of gifts without the donor's cost
    auto markOf = [&received](const Event &e) -> const Received * {
        char minute[64]; // room for any int tm field, not only real dates
        std::snprintf(minute, sizeof(minute), "%04d-%02d-%02d %02d:%02d", e.date.tm_year + 1900,
                      e.date.tm_mon + 1, e.date.tm_mday, e.date.tm_hour, e.date.tm_min);
        for (const auto &r: received)
            if (r.coin == e.coin && r.minute == minute && std::fabs(r.amount - e.qty) <= 1e-9 * std::max(1.0, r.amount))
                return &r;
        return nullptr;
    };
    std::vector<std::string> disposals;
    std::map<std::string, Position> positions;
    std::map<int, SecYear> secYears;
    std::vector<std::string> secDisposals;
    // Drill-down: the rows behind each figure ("SELL:2024" -> ids).
    std::map<std::string, std::vector<int>> ids;
    auto note = [&ids](const std::string &ref, int id) {
        auto &list = ids[ref];
        if (list.empty() || list.back() != id) list.push_back(id);
    };
    const std::vector<Event> events = allEvents(rows);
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
    for (const auto &e: events)
        if (e.kind == Kind::TaxPaid && e.deemedTax && isFundIsin(e.coin))
            covered.insert({e.date.tm_year + 1900 - 1, e.coin});
    int lastYear = 0;
    const int openFrom = thisYear > 0 ? thisYear : events.empty() ? 0 : events.back().date.tm_year + 1900;
    auto closeYearsBefore = [&](int year) {
        if (lastYear == 0) lastYear = year;
        for (; lastYear < year; ++lastYear) {
            if (lastYear >= kWithheldFromYear && lastYear >= openFrom) continue;
            const bool withheldYear = lastYear >= kWithheldFromYear;
            for (auto &[isin, p]: positions) {
                if (!isFundIsin(isin) || p.qty <= 1e-9) continue;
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
    };
    // Books a disposal's consumed portions: Alt held over a year tax-free,
    // the old regime's (held at most a year) as speculation, Neu at 27.5 %.
    // Returns the proceeds of the portions that were realized.
    const bool option2022 = options.count(kOptionYear) > 0;
    auto realize = [&](const Event &e, const std::string &day, double proceeds, const Consumed &c, Year &y) {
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
    };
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
    std::map<int, int> legsOfRow;   // id -> 1 out, 2 in, 3 both
    for (const auto &e: events) {
        if (e.kind == Kind::SwapOut) legsOfRow[e.id] |= 1;
        if (e.kind == Kind::SwapIn) legsOfRow[e.id] |= 2;
    }
    auto swapKey = [&legsOfRow](const Event &e) {
        return legsOfRow[e.id] == 3 ? "r" + std::to_string(e.id) : "m" + std::to_string(e.minute);
    };
    std::map<std::string, SwapGroup> swaps;
    for (const auto &e: events)
        if (e.kind == Kind::SwapIn) ++swaps[swapKey(e)].ins;
    for (size_t i = 0; i < events.size(); ++i) {
        const Event &e = events[i];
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
            continue;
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
                        acquire(h, epochDay(acq), e.qty, mark->basisEur, false);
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
                Consumed c = consume(h, e.qty, oneYearBefore(e.day));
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
                const long specFrom = e.day < kOldRegimeEndDay ? oneYearBefore(e.day)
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
    // Funds still held run up to the year before the broker withholds, or
    // up to the open year when it is known.
    if (lastYear != 0) closeYearsBefore(std::max({lastYear + 1, kWithheldFromYear, thisYear}));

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
