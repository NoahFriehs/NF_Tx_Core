// The FIRE (financial independence) tracker: the FIRE number from yearly
// expenses and a safe withdrawal rate, the way there at a real return plus
// a monthly saving, Coast FIRE, and a Monte Carlo spread of the way. The
// settings are one sheet line; the figures are computed on every query.

#ifndef NF_TX_CORE_FIRE_H
#define NF_TX_CORE_FIRE_H

#include <ctime>
#include <string>
#include <vector>

#include "Spending.h"

//! The user's FIRE inputs. A negative override = unset (the automatic
//! figure applies); a 0 age field = unset (no Coast FIRE).
struct FireSettings {
    double swrPct = 4.0;
    double expensesMonthly = -1.0;
    double savingsMonthly = -1.0;
    double realReturnPct = 5.0;
    double volatilityPct = 15.0;
    int birthYear = 0;
    int retireAge = 0;
};

namespace Fire {

//! Parse + validate one settings line:
//! "FI;<swrPct>;<expensesMonthly|->;<savingsMonthly|->;<realReturnPct>;
//!  <volatilityPct>;<birthYear|->;<retireAge|->". SWR in (0, 20], return in
//! [-10, 20], volatility in [0, 60], overrides >= 0, birth year 1900..[currentYear],
//! retire age 30..100. false = rejected, [out] untouched.
bool parseLine(const std::string &line, int currentYear, FireSettings &out);

//! The settings as a line (the inverse of parseLine).
std::string lineOf(const FireSettings &s);

//! The tracker for [settings] over:
//!  [investableEur] = net worth without the non-financial assets,
//!  [rows] = the card spending rows (the automatic expenses),
//!  [series] = the returns series lines "R;<YYYY-MM-DD>;<V>;<CF>" '|'-joined
//!             (the automatic saving and the actual history),
//!  [today] = the projection start.
//! Lines:
//!   the settings line (lineOf)
//!   "FN;<investable>;<expensesYear|->;<AUTO|MANUAL|NONE>;<expenseMonths>;
//!    <fireNumber|->;<progress|->;<savingsMonth|->;<AUTO|MANUAL|NONE>;
//!    <months|->;<fireMonth YYYY-MM|->"
//!       expenses AUTO = the net spend of the 12 months up to the latest month
//!       with a row, annualized when fewer months have data (at least 3 -
//!       below that NONE, <expenseMonths> still the span); no FIRE number
//!       without positive expenses. savings AUTO = the series' inflow of its
//!       last 365 days per month (scaled to a shorter span). months = until
//!       the FIRE number at the real return, "-" beyond 100 years.
//!   "CO;<age>;<retireAge>;<coastNumber>;<reached 0|1>;<monthlyNeeded|->" when
//!       both ages are set and there is a FIRE number; monthlyNeeded = the
//!       monthly saving that reaches the FIRE number by the retire age (0 when
//!       growth alone does, "-" when the retire age is already reached)
//!   "PJ;<year>;<deterministic>;<p10>;<p50>;<p90>;<probability|->" per year
//!       from 1 to the later of 10 and the FIRE year + 5 (at most 50):
//!       1000 Monte Carlo paths of monthly log-normal returns with the real
//!       return as mean and the volatility as spread, a fixed seed (the same
//!       input gives the same lines on every platform); probability = the
//!       share of paths that reached the FIRE number by then
//!   "AH;<YYYY-MM>;<V>" the series' value at each month's last day
std::vector<std::string> compute(const FireSettings &settings, double investableEur,
                                 const std::vector<SpendRow> &rows, const std::string &series,
                                 const std::tm &today);

} // namespace Fire

#endif //NF_TX_CORE_FIRE_H
