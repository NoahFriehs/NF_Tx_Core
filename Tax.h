// The Austrian tax overview (informational, not tax advice).
// Crypto: lots per coin and wallet (the moving average is kept per wallet,
// § 2 KryptowährungsVO; a move between own wallets carries the lots, a sale
// beyond a wallet's lots draws on the coin's other wallets), consumed FIFO
// across Alt- and Neuvermögen or, by the year's choice, Neu first; Neu
// realized against the moving-average basis. Crypto -> crypto is
// tax-neutral with the cost carried; an Alt portion swapped after the old
// regime is a tax-free sale at its market value, the in coin Neu at that
// cost (EStR Rz 6103k). Staking, airdrops, bounties and cashback at 0 cost;
// lending interest (from 1.3.2022) is income when received, its value the
// coins' cost; transfers in at their market value. Sales and swaps before
// 1.3.2022 follow the old speculation rule (§ 31): a portion held at most a
// year is speculation income, a longer-held one tax-free; such a swap is a
// sale at the out coin's market value and its in coin a fresh acquisition
// at that value. With the 2022 option, Neu sold or swapped 1.1.-28.2.2022
// follows the 27.5 % rules instead. Crypto and securities offset each other
// in the year's combined estimate (TC).
// Securities (ISIN wallets: the broker import, manual Stock/ETF trades):
// realized against the moving-average basis per ISIN and depot, plus the broker's
// dividends ("Ertrag") at 27.5 % KESt and interest ("Zinsen", bank-deposit
// interest) at 25 % without loss offset; the broker's tax rows ("Steuern")
// are what it withheld. From 24 April 2025 on Trade Republic withholds the KESt for
// Austrians (the statement shows that income net, the transaction export
// gross with a tax row; a withheld deemed-distribution KESt implies its
// income and raises the fund's basis); earlier years are owed through the
// E1kv. A fund's deemed distributions are not in the statement: the
// user enters them per fund and year (the OeKB report) with the day they count
// as received; each is taxed if the fund was held that day and raises its
// basis then. A year a fund was held in without withholding and without an
// entry is flagged.
// Amounts in another currency than EUR and transfer-in values the rows do
// not carry come from the caller (the app's price caches): needs() lists
// them, compute() takes them.

#ifndef NF_TX_CORE_TAX_H
#define NF_TX_CORE_TAX_H

#include <ctime>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Transaction/BaseTransaction.h"

namespace Tax {

//! What an ISIN stands for: the E1kv point, and whether deemed distributions apply.
enum class AssetKind { Share, Fund, Derivative };
using AssetKinds = std::map<std::string, AssetKind>;

//! "SHARE" / "FUND" / "DERIVATIVE".
const char *nameOf(AssetKind kind);
bool assetKindOf(const std::string &name, AssetKind &out);

//! The kind of every ISIN in [rows]: [entered] by the user, else read off
//! the names the rows give it, else a fund for an Irish or Luxembourg ISIN.
AssetKinds assetKinds(const std::vector<BaseTransaction> &rows, const AssetKinds &entered = {});

//! A fund's deemed distribution as entered: EUR and the day it counts as
//! received - for a reporting fund the day its data were published (§ 186
//! Abs 2 InvFG). "" = 31 December, the day of a fund that does not report.
struct Deemed {
    double eur = 0;
    std::string day;   // "YYYY-MM-DD"
    Deemed() = default;
    Deemed(double eur) : eur(eur) {}   // NOLINT: an amount alone is an entry
    Deemed(double eur, std::string day) : eur(eur), day(std::move(day)) {}
};
using DeemedEntries = std::map<std::pair<int, std::string>, Deemed>;

//! An incoming transfer someone else sent (the user's mark, sheet kind "GI"),
//! found by coin + minute + amount. A gift continues the donor's cost and
//! acquisition day (none entered: basis 0); a payment is income at its
//! arrival value.
struct Received {
    std::string coin;
    std::string minute;    // "YYYY-MM-DD HH:MM"
    double amount = 0;
    bool gift = false;
    double basisEur = -1;  // < 0 = not entered
    std::string acqDay;    // "YYYY-MM-DD", "" = not entered
};

//! The prices compute() needs for [rows] (the manager's parsed rows):
//! "FX;<cur>;<YYYY-MM-DD>" (EUR per unit of a currency on a day) and
//! "PX;<coin>;<YYYY-MM-DD>" (EUR per coin on a transfer-in day, and a
//! fund's price at the ends of a withholding year it was held through).
//! [thisYear] and [received] as for compute().
std::vector<std::string> needs(const std::vector<BaseTransaction> &rows, int thisYear = 0,
                               const std::vector<Received> &received = {}, const AssetKinds &entered = {});

//! The overview of [rows]; [prices] = needs() lines with ";<value>"
//! appended, '|'-joined. Lines:
//!   "TY;<year>;<gainsNeu>;<lossesNeu>;<taxFreeAlt>;<net>;<estimate>;<disposals>;<rewards>;<specGains>;<specLosses>;<income>"
//!       per year with a disposal, a reward or income (taxFreeAlt = the
//!       proceeds of tax-free Alt disposals, incl. an Alt swap after the old
//!       regime at its market value; income = lending interest valued on
//!       receipt, from 1.3.2022; net = gains - losses + income; estimate =
//!       27.5 % of a positive net; rewards = coins received at cost 0;
//!       spec* = the old regime's speculation income, taxed at the
//!       progressive rate - not in net or estimate)
//!   "TX;<year>;<gains>;<losses>;<income>;<withheld>;<unknown>" the part of
//!       the TY figures an Austrian provider withheld the KESt on (a domestic
//!       mapping profile, Bitpanda from 2024) and that KESt; unknown = gains
//!       whose file does not name it (BlockPit's copy)
//!   "TD;<YYYY-MM-DD>;<coin>;<qty>;<proceeds>;<basis>;<gain>;<ALT|NEU|SPEC>[;D]" per
//!       disposal portion, chronological; D = at a provider that withholds
//!   "TS;<year>;<gains>;<losses>;<dividends>;<interest>;<net>;<kest>;<withheld>;<WITHHELD|OWED>;<disposals>;<deemed>"
//!       per year with a security sale, dividend, interest, tax row or
//!       deemed distribution (net = gains - losses + dividends + interest +
//!       deemed; kest = 27.5 % of a positive (gains - losses + dividends +
//!       deemed) + 25 % of the interest (bank-deposit interest: no loss
//!       offset); withheld = the broker's tax rows, the tax inside the
//!       statement's net income (grossed up) and the deemed-distribution
//!       KESt, whose deemed income (tax / 27.5 %) counts in deemed)
//!   "TC;<year>;<base>;<interest>;<estimate>;<withheld>" per year: crypto and
//!       securities offset (base = crypto net + securities gains - losses +
//!       dividends + deemed; estimate = 27.5 % of a positive base + 25 % of
//!       the interest; withheld = the KESt withheld on both)
//!   "TK;<year>;<F|D>;<gains>;<losses>;<dividends>;<fundDistributions>;<interest>;<deemed>;<withheld>;<derivGains>;<derivLosses>;<netDividends>"
//!       the year's securities figures split for the E1kv: D = the KESt was
//!       withheld (Trade Republic from 24 April 2025, a domestic mapping
//!       profile, flatex),
//!       F = self-declared; fund distributions = income naming a fund;
//!       deriv* = the part of gains / losses from derivatives;
//!       netDividends = the part of the dividends a statement showed after
//!       the foreign tax
//!   "TSK;<isin>;<SHARE|FUND|DERIVATIVE>;<AUTO|SET>" per security bought or sold
//!   "TDF;<year>;<isin>;<eur|->[;<day|->[;NOTHELD]]" per fund held in a year
//!       at a place that did not withhold: its entered deemed distribution,
//!       "-" = none; at a withholding broker only an entered one it did not
//!       book (a broker deemed-distribution tax row for the ISIN in the next
//!       calendar year covers the year; for a fund held before the broker
//!       withheld only a row booked in the year itself does). [day] = the entered day; NOTHELD =
//!       no units held on it (31 December without a day): not counted
//!   "TDE;<year>;<isin>;<qty>;<estimate|->;<SHARE|FLAT|NONE>;<perShare|->;<sourceDay|->"
//!       per fund held at the end of a withholding year that is neither
//!       covered nor entered: an estimate in no total. SHARE = the fund's
//!       last broker deemed distribution per share held (sourceDay = its
//!       row) x qty; FLAT = the rule for funds without reports, 90 % of the
//!       year's price gain, at least 10 % of the year-end price (an upper
//!       bound); NONE = no price
//!   "TDC;<year>;<isin>;<eur>" an entry for a covered year: not counted
//!   "TSD;<YYYY-MM-DD>;<isin>;<qty>;<proceeds>;<basis>;<gain>;<Kennzahl|-|ALT>" per
//!       security sale (Kennzahl: E1kv::securitySaleKennzahl); ALT = the part bought before 2011 (derivatives:
//!       before April 2012), tax-free and in no total
//!   "TW;<code>;<subject>;<value>" warnings: UNCOVERED (coin or ISIN, qty sold
//!       beyond the known lots - basis 0), NOPRICE (cur or coin, day - valued
//!       0), SKIPPED (row kind, count - rows the rules do not cover), DEEMED
//!       (year, 0 - a fund held in the year at a place that did not withhold
//!       has no deemed distribution entered), NETSALE (year, count -
//!       statement sales (hash "trs:") with a gain in a withholding year
//!       without a broker tax row that day: the statement shows proceeds
//!       after any tax withheld, the gain may be understated), UNCOVEREDIN
//!       (year, count - its sales beyond the known buys, taxed without a
//!       cost for that part), INCOMPLETE
//!       (year, count - the year's figures value that many missing prices
//!       (NOPRICE) at 0 €), OPT2022 / OPT2022ON (year, count - Neu sales of
//!       1.1.-28.2.2022: speculation unless the option is on / taxed at
//!       27.5 % by the option), OLDREWARD (year, count - rewards received
//!       before 1.3.2022: their old-regime treatment is contested, here
//!       0 cost and taxed on sale), LEFTOUT (year, count - sales and gifts
//!       of Bitpanda shares, ETFs and metals: in no figure, the rule that
//!       applies to them is not settled)
//!   "TI;<ref>;<id,id,...>" the rows behind a figure, for the drill-down:
//!       SELL:<year>, REWARD:<year>, INCOME:<year> (crypto), SSELL:<year>, DIV:<year>,
//!       INT:<year>, TAXPAID:<year> (securities / broker), SKIPPED:<kind>, LEFTOUT:<year>,
//!       UNCOVERED:<coin>, NOPRICE, NOPRICE:<year>
//!   "TOI;<year>;<eur>" coins received as a payment (marked INCOME): income
//!       outside the KESt (progressive rate), valued on arrival; drill ref
//!       PAIDIN:<year>. Warning GIFTBASIS (coin, day - a gift without the
//!       donor's cost: basis 0 until it is entered).
//! [deemed] = (year, ISIN) -> the entered deemed distribution in EUR;
//! [options] = the years whose tax option is on (only 2022 has one);
//! [received] = the user's marks on incoming transfers from someone else;
//! [thisYear] = the open calendar year: years before it close (0 = up to
//! the last row's year); [neuFirst] = the years whose sales take Neu lots
//! before Alt ones (the taxpayer's choice; default FIFO); [entered] = the
//! kinds of securities the user set; [foreignWht] = year -> the foreign tax
//! on dividends the user entered: dividends a statement showed after it are
//! raised by it (the tax is due on the gross).
struct Received;
std::vector<std::string> compute(const std::vector<BaseTransaction> &rows, const std::string &prices,
                                 const DeemedEntries &deemed = {},
                                 const std::set<int> &options = {},
                                 const std::vector<Received> &received = {}, int thisYear = 0,
                                 const std::set<int> &neuFirst = {}, const AssetKinds &entered = {},
                                 const std::map<int, double> &foreignWht = {});

//! One income payment (a dividend, a fund distribution, interest) or the
//! broker's tax row on it, classified and valued as compute() does.
struct IncomeRow {
    int id = 0;
    std::tm date{};
    //! The security the row names ("" = none, e.g. the cash account's interest).
    std::string isin;
    bool interest = false;
    //! A broker tax row on a day with income and no security sale.
    bool tax = false;
    //! EUR; a statement's net income in a withholding year grossed up.
    double gross = 0;
    //! EUR withheld: inside [gross] (the gross-up), or the tax row's amount.
    double withheld = 0;
    //! The named security's quantity held when it paid (0 = unknown).
    double heldQty = 0;
    //! false = a foreign amount without its FX line (valued 0).
    bool priced = true;
};

//! The income rows of [rows] in date order, plus the securities still held
//! (ISIN -> quantity) after the last row. [prices] as for compute(). A
//! deemed distribution's KESt is not a payment and is left out.
struct IncomeData {
    std::vector<IncomeRow> rows;
    std::map<std::string, double> held;
};
IncomeData income(const std::vector<BaseTransaction> &rows, const std::string &prices);

} // namespace Tax

#endif //NF_TX_CORE_TAX_H
