// The Austrian tax overview (informational, not tax advice).
// Crypto: lots per coin consumed FIFO across Alt- and Neuvermögen, Neu
// realized against the moving-average basis, crypto -> crypto tax-neutral
// (an Alt portion becomes Neu with its cost carried), rewards at 0 cost,
// transfers in at their market value.
// Securities (ISIN wallets: the broker import, manual Stock/ETF trades):
// realized against the moving-average basis per ISIN, plus the broker's
// dividends ("Ertrag") and interest ("Zinsen"), all at 27.5 % KESt; the
// broker's tax rows ("Steuern") are what it withheld. From 2025 on Trade
// Republic withholds the KESt for Austrians; earlier years are owed through
// the E1kv. A fund's deemed distributions are not in the statement: years
// before 2025 with a fund held at the year's end are flagged.
// Amounts in another currency than EUR and transfer-in values the rows do
// not carry come from the caller (the app's price caches): needs() lists
// them, compute() takes them.

#ifndef NF_TX_CORE_TAX_H
#define NF_TX_CORE_TAX_H

#include <string>
#include <vector>

#include "Transaction/BaseTransaction.h"

namespace Tax {

//! The prices compute() needs for [rows] (the manager's parsed rows):
//! "FX;<cur>;<YYYY-MM-DD>" (EUR per unit of a currency on a day) and
//! "PX;<coin>;<YYYY-MM-DD>" (EUR per coin on a transfer-in day).
std::vector<std::string> needs(const std::vector<BaseTransaction> &rows);

//! The overview of [rows]; [prices] = needs() lines with ";<value>"
//! appended, '|'-joined. Lines:
//!   "TY;<year>;<gainsNeu>;<lossesNeu>;<taxFreeAlt>;<net>;<estimate>;<disposals>;<rewards>"
//!       per year with a disposal or a reward (taxFreeAlt = the proceeds of
//!       Alt disposals; estimate = 27.5 % of a positive net)
//!   "TD;<YYYY-MM-DD>;<coin>;<qty>;<proceeds>;<basis>;<gain>;<ALT|NEU>" per
//!       disposal portion, chronological
//!   "TS;<year>;<gains>;<losses>;<dividends>;<interest>;<net>;<kest>;<withheld>;<WITHHELD|OWED>;<disposals>"
//!       per year with a security sale, dividend, interest or tax row
//!       (net = gains - losses + dividends + interest; kest = 27.5 % of a
//!       positive net; withheld = the broker's tax rows)
//!   "TSD;<YYYY-MM-DD>;<isin>;<qty>;<proceeds>;<basis>;<gain>" per security sale
//!   "TW;<code>;<subject>;<value>" warnings: UNCOVERED (coin or ISIN, qty sold
//!       beyond the known lots - basis 0), NOPRICE (cur or coin, day - valued
//!       0), SKIPPED (row kind, count - rows the rules do not cover), DEEMED
//!       (year, 0 - a fund held at the end of a year before the broker
//!       withheld: its deemed distributions are missing)
//!   "TI;<ref>;<id,id,...>" the rows behind a figure, for the drill-down:
//!       SELL:<year>, REWARD:<year> (crypto), SSELL:<year>, DIV:<year>,
//!       INT:<year>, TAXPAID:<year> (securities / broker), SKIPPED:<kind>,
//!       UNCOVERED:<coin>, NOPRICE
std::vector<std::string> compute(const std::vector<BaseTransaction> &rows, const std::string &prices);

} // namespace Tax

#endif //NF_TX_CORE_TAX_H
