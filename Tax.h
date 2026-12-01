// The Austrian crypto tax overview (informational, not tax advice): lots per
// coin consumed FIFO across Alt- and Neuvermögen, Neu realized against the
// moving-average basis, crypto -> crypto tax-neutral (an Alt portion becomes
// Neu with its cost carried), rewards at 0 cost, transfers in at their market
// value. Amounts in another currency than EUR and transfer-in values the
// rows do not carry come from the caller (the app's price caches): needs()
// lists them, compute() takes them.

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
//!   "TW;<code>;<subject>;<value>" warnings: UNCOVERED (coin, qty sold beyond
//!       the known lots - basis 0), NOPRICE (cur or coin, day - valued 0),
//!       SKIPPED (row kind, count - rows the rules do not cover)
std::vector<std::string> compute(const std::vector<BaseTransaction> &rows, const std::string &prices);

} // namespace Tax

#endif //NF_TX_CORE_TAX_H
