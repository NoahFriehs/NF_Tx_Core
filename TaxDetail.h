// The tax computation's internals shared by Tax.cpp, TaxEvents.cpp and
// TaxLots.cpp: the rule constants, the event model and the lot pool.

#ifndef NF_TX_CORE_TAXDETAIL_H
#define NF_TX_CORE_TAXDETAIL_H

#include <ctime>
#include <deque>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include "SheetSerde.h"
#include "Tax.h"
#include "Transaction/BaseTransaction.h"
#include "Util/Date.h"

namespace Tax::detail {

// Neuvermögen begins on this day (KryptowährungsVO).
inline constexpr long kNeuFromDay = 18687;   // 2021-03-01
// Sales and swaps before this day fall under the speculation rule
// (§ 31 EStG): held at most a year -> speculation income, else tax-free.
inline constexpr long kOldRegimeEndDay = 19052;   // 2022-03-01
// Neu sales from this day to the regime end may be taxed at 27.5 % on
// application (§ 124b Z 384 lit. c EStG): the year's "TO" option.
inline constexpr long kOptionFromDay = 18993;   // 2022-01-01
inline constexpr int kOptionYear = 2022;
inline constexpr double kRate = 0.275;
// Interest on bank deposits (the broker's cash account) is taxed at 25 %
// and securities losses do not offset it.
inline constexpr double kInterestRate = 0.25;
// Trade Republic withholds the Austrian KESt from this day on (its Austrian
// branch opened; what came in before is the customer's to declare).
inline constexpr long kWithheldFromDay = 20202;   // 2025-04-24
inline constexpr int kWithheldFromYear = 2025;
// Shares and fund units bought before this day stay outside the tax on
// realized gains (§ 124b Z 185 EStG); derivatives have their own day.
inline constexpr long kNewSharesFromDay = 14975;        // 2011-01-01
inline constexpr long kNewDerivativesFromDay = 15431;   // 2012-04-01
// Austrian crypto providers (Bitpanda) must withhold it on income from this
// year on (income after 31.12.2023).
inline constexpr int kCryptoWithheldFromYear = 2024;

inline std::string dayOf(const std::tm &t) {
    return DateUtil::isoDay(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

inline std::string num(double v) { return SheetSerde::formatDecimalSigned(v); }

enum class Kind {
    // Reward: received at cost 0, taxed on sale (staking, airdrops, bounties,
    // cashback). Income: lending interest - taxed when received at its value
    // then, which is also the coins' cost (§ 27b Abs 2 Z 1 EStG).
    Buy, Sell, Reward, Income, TransferIn, TransferOut, SwapOut, SwapIn, Ignore, Skip,
    // securities (an ISIN) and the broker's cash income / tax rows
    SecBuy, SecSell, Dividend, Interest, TaxPaid,
    // LeftOut: a sale or gift of an asset the figures leave out on purpose
    LeftOut
};

//! One tax event of a row. A BlockPit swap row yields two (out + in).
struct Event {
    Kind kind = Kind::Skip;
    int id = 0;   // the row's transaction id (the drill-down lists)
    //! When it counts for the tax: Austrian time ([day] = its day number).
    std::tm date{};
    long day = 0;
    //! The row's time as stored (UTC for most exchanges): what a mark names
    //! and the order of the events; [priceDay] = its day, since the price
    //! sources close their days in UTC.
    std::tm at{};
    long long minute = 0;
    std::string priceDay;
    std::string coin;
    //! The wallet (exchange account, BlockPit integration) or depot the row
    //! belongs to: the moving average is kept per wallet / depot.
    std::string wallet;
    double qty = 0;
    //! The value side: EUR after pricing; [valueCur] empty = none carried
    //! (a transfer in, or a trade against a left-out asset: the market value).
    double value = 0;
    std::string valueCur;
    std::string skipped;   // the row kind, for Kind::Skip
    //! One leg of a move between the user's own wallets (paired in allEvents).
    bool moved = false;
    //! A paired withdrawal: [moveQty] arrived in [moveTo] (the rest was the fee).
    double moveQty = 0;
    std::string moveTo;
    //! A stock split's new shares (never one side of a move).
    bool split = false;
    //! Coins spent on a fee or lost: out of the lots, never one side of a move.
    bool cost = false;
    //! Broker income as the statement shows it: net of the withheld KESt
    //! (the PDF) or gross with its own tax row (the transaction export).
    bool net = false;
    //! A broker tax row of its own ("Steuern"), not a deemed-distribution tax.
    bool brokerTaxRow = false;
    //! KESt withheld on crypto income (a crypto figure, not a securities one).
    bool cryptoTax = false;
    //! A domestic sale from a file that does not name the KESt withheld.
    bool taxUnknown = false;
    //! The KESt withheld on a fund's deemed distribution.
    bool deemedTax = false;
    //! A sale booked from the broker's statement (proceeds after its tax).
    bool statementSale = false;
    //! An Austrian source (a domestic mapping profile): the KESt is withheld.
    bool domestic = false;
    //! A Trade Republic row: it withholds the KESt from kWithheldFromYear on.
    bool broker = false;
    //! Income from a fund (the security named in the row is one).
    bool fund = false;
    //! The security an income row names ("" = none, e.g. cash interest).
    std::string named;
};

//! The missing prices ("coin;day") a cost counts as 0 EUR.
using Unpriced = std::set<std::string>;

struct Lot {
    long day;
    double qty;
    bool alt;
    double altCost;   // the Alt lot's acquisition cost (carried by a swap)
    Unpriced unpriced = {};
};

struct Holding {
    std::deque<Lot> lots;   // by acquisition day; on one day in the order they came
    double neuQty = 0;
    double neuCost = 0;     // the moving-average pool of the Neu lots
    Unpriced neuUnpriced;
};

struct Consumed {
    double altQty = 0, altCost = 0, neuQty = 0, neuBasis = 0, uncovered = 0;
    //! Alt lots bought on or after the consume's [specFrom]: held at most a year.
    double specAltQty = 0, specAltCost = 0;
    long oldestAltDay = 0;
    //! Of the Neu and speculation parts: their gain is too high by these.
    Unpriced unpriced;
};

//! Takes [qty] FIFO - with [neuFirst] the Neu lots before any Alt lot (the
//! taxpayer's choice of which is sold); Alt lots bought on or after
//! [specFrom] count as specAlt (the default: none).
Consumed consume(Holding &h, double qty, long specFrom = std::numeric_limits<long>::max(), bool neuFirst = false);

//! Adds [b] to [a] (one disposal drawn from several wallets).
void merge(Consumed &a, const Consumed &b);

//! Moves [qty] FIFO from [from] to [to] with their days, Alt status and
//! cost; returns the quantity [from] did not hold.
double moveLots(Holding &from, Holding &to, double qty);

void acquire(Holding &h, long day, double qty, double cost, bool forceNeu, const Unpriced &unpriced = {});

//! The user's mark on the incoming transfer [e]; null = none.
const Received *markOf(const std::vector<Received> &received, const Event &e);

//! Every tax event of [rows], chronological, own-wallet moves paired - but
//! never a deposit the user marked as someone else's ([received]).
std::vector<Event> allEvents(const std::vector<BaseTransaction> &rows, const std::vector<Received> &received = {},
                             const AssetKinds &kinds = {});

} // namespace Tax::detail

#endif // NF_TX_CORE_TAXDETAIL_H
