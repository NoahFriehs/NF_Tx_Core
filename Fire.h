// The FIRE (financial independence) tracker: the FIRE number from yearly
// expenses and a safe withdrawal rate, the way there at a return plus a
// monthly saving, Coast FIRE, a Monte Carlo spread of the way, and the phase
// after the saving stops (withdrawing the expenses minus a pension). The
// math runs in today's euros: the real return = (1 + nominal) / (1 +
// inflation) - 1, and every past input (spending, saving, measured months,
// the history) is grown by the inflation from its month to today. The settings are one sheet line; the figures are computed
// on every query.

#ifndef NF_TX_CORE_FIRE_H
#define NF_TX_CORE_FIRE_H

#include <ctime>
#include <string>
#include <vector>

#include "FlowAnalysis.h"
#include "Spending.h"

//! The user's FIRE inputs. A negative override = unset (the automatic
//! figure applies); a 0 age / year field = unset.
struct FireSettings {
    double swrPct = 4.0;
    double expensesMonthly = -1.0;
    double savingsMonthly = -1.0;
    //! Nominal; the default is a 5 % real return at the default inflation.
    double returnPct = 7.1;
    double volatilityPct = 15.0;
    int birthYear = 0;
    int retireAge = 0;
    double inflationPct = 2.0;
    //! Today's euros, indexed with inflation (0 = none).
    double pensionMonthly = 0.0;
    //! 0 = the pension runs from the phase start.
    int pensionAge = 0;
    //! The horizon of the withdrawal phase (0 = 100, or 50 years without a birth year).
    int endAge = 0;
    //! When the saving stops: a month (stopYear + stopMonth), an age
    //! (stopAge), or neither = the FIRE month.
    int stopYear = 0;
    int stopMonth = 0;
    int stopAge = 0;
    //! true = the saving rises with inflation (constant in today's euros);
    //! false = a flat amount in euros that loses value each year.
    bool savingsIndexed = true;
};

namespace Fire {

//! Parse + validate one settings line:
//! "FI;<swrPct>;<expensesMonthly|->;<savingsMonthly|->;<returnPct>;
//!  <volatilityPct>;<birthYear|->;<retireAge|->;<inflationPct>;
//!  <pensionMonthly|->;<pensionAge|->;<endAge|->;<stop YYYY-MM|age|->[;<indexed|flat>]".
//! SWR in (0, 20], return (nominal) in [-10, 25], volatility in [0, 60],
//! inflation in [-5, 20], amounts >= 0, birth year 1900..[currentYear], ages
//! 30..100 (end age 50..120), a stop month 1900..2200. The older 8-field
//! line held a REAL return: it loads as the nominal return that gives the
//! same real one at the default 2 % inflation. The saving field (absent =
//! indexed; lineOf writes it only for flat): indexed = the saving rises with
//! inflation, flat = the same euros every month, worth less each year.
//! false = rejected, [out] untouched.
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
//!   "FN;<investable>;<expensesYear|->;<AUTO|MEASURED|MANUAL|NONE>;<expenseMonths>;
//!    <fireNumber|->;<progress|->;<savingsMonth|->;<AUTO|MEASURED|MANUAL|NONE>;
//!    <months|->;<fireMonth YYYY-MM|->"
//!       expenses AUTO = the net spend of the 12 complete months up to the
//!       latest one with a row (the running month is left out), annualized when fewer months have data (at least 3 -
//!       below that NONE, <expenseMonths> still the span); no FIRE number
//!       without positive expenses. savings AUTO = the series' inflow of its
//!       last 365 days per month (scaled to a shorter span, NONE below 30 days). months = until
//!       the FIRE number at the real return, "-" beyond 100 years. A flat
//!       saving shrinks by the inflation every month here and in every
//!       section below (CO's monthlyNeeded = its first month).
//!   "CO;<age>;<retireAge>;<coastNumber>;<reached 0|1>;<monthlyNeeded|->" when
//!       both ages are set and there is a FIRE number; monthlyNeeded = the
//!       monthly saving that reaches the FIRE number by the retire age (0 when
//!       growth alone does, "-" when the retire age is already reached)
//!   "PJ;<year>;<deterministic>;<p10>;<p50>;<p90>;<probability|->" per year
//!       from 1 to the later of 10 and the FIRE year + 5 (at most 50):
//!       1000 Monte Carlo paths of monthly log-normal returns with the real
//!       return as mean and the volatility as spread, a fixed seed (the same
//!       input gives the same lines on every platform); probability = the
//!       share of paths that reached the FIRE number by then. All amounts
//!       are today's euros (the real return)
//!   "CD;<YYYY-MM|now|->" the coast date when both ages are set and there is a
//!       FIRE number: the first month the saving could stop with growth
//!       alone still reaching the FIRE number by the retire age ("-" = not
//!       even when saving until then)
//!   "WD;<start YYYY-MM>;<withdrawYear>;<pensionFrom YYYY-MM|->;
//!    <lastsMonths|forever>;<depletion YYYY-MM|->;<successShare>;<end YYYY-MM>"
//!       the phase after the saving stops (only with a FIRE number and a
//!       start: the stop setting, else the FIRE month): no saving, a monthly
//!       withdrawal of the expenses minus the pension (floored at 0; the
//!       year figure at the start); lasts = the months the deterministic pot
//!       pays in full, "forever" when it holds to the end (the end age);
//!       successShare = the share of Monte Carlo paths above 0 at the end
//!       (the end month's year; the paths step a year at a time)
//!   "WP;<year>;<deterministic>;<p10>;<p50>;<p90>;<aliveShare>" per year from
//!       1 (the PJ count) to the end: the WD model the whole way (its own
//!       fixed-seed 1000 paths, saving until the start, then withdrawing -
//!       a start beyond the PJ horizon still gets its way there);
//!       aliveShare = paths above 0 then
//!   "AH;<YYYY-MM>;<V>" the series' value at each month's last day, in today's euros
std::vector<std::string> compute(const FireSettings &settings, double investableEur,
                                 const std::vector<SpendRow> &rows, const std::string &series,
                                 const std::tm &today);

//! compute with the measured cash flows: when [measured] is valid (12 bank
//! months) its expenses and saving (its months in today's euros) replace the automatic ones (MEASURED,
//! 12 expense months); an override still wins.
std::vector<std::string> compute(const FireSettings &settings, double investableEur,
                                 const std::vector<SpendRow> &rows, const std::string &series,
                                 const std::tm &today, const Flow::Measured &measured);

} // namespace Fire

#endif //NF_TX_CORE_FIRE_H
