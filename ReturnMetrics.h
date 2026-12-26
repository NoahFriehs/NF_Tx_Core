#ifndef NF_TX_CORE_RETURN_METRICS_H
#define NF_TX_CORE_RETURN_METRICS_H

#include <string>

//! \brief The portfolio return metrics over a priced daily series - the
//! pure core math (stateless, no DataHolder access, callable from any
//! thread).
//!
//! Input ([series]): one line per calendar day,
//! "R;<YYYY-MM-DD>;<V>;<CF>[;<B>]" with V = the end-of-day portfolio
//! value in EUR, CF = the net EXTERNAL EUR inflow of that day (a deposit
//! positive, a withdrawal negative, 0 allowed) and the optional B = a
//! benchmark's EUR close of the day ("-" = none that day). The caller prices the
//! series (the metric values the same prices a chart would - agreement
//! by construction); the core owns only the math and the honesty guards.
//!
//! Output: lines separated by a single '\n' (empty result for an empty
//! input):
//!   "TWR;<absolute>;<annualized>;<periods>;<skipped>"
//!   "MWR;<absolute>;<annualized>;<spandays>"
//! The values are signed fractions with four decimals (0.2100 = +21 %):
//! TWR = the chain of period returns, each the gain over the opening value
//! plus what was paid in that day; the benchmark's is its price return (a period with V_{t-1} <= 0 is
//! skipped, its count reported in <skipped>); MWR/IRR = the window rate
//! r that grows the initial value and the post-start flows into the end
//! value (the annualized field is the 365-day geometric of the window;
//! <spandays> is the window's calendar length). The core never emits a
//! percentage it cannot back:
//!   - a window of < 30 days, or no computable TWR period, or an
//!     all-zero CF stream (pure drift: the IRR carries nothing beyond
//!     the TWR line next to it), or no MWR root in the bisection
//!     bracket -> the numbers are replaced by the marker:
//!     "TWR;INSUFFICIENT;<periods>;<skipped>" respectively
//!     "MWR;INSUFFICIENT;<spandays>";
//!   - a series with a negative day value (negative balances from a
//!     partial export) or with more than 25 % of its periods unvalued
//!     (V_{t-1} <= 0) backs neither metric: both lines carry the marker
//!     plus the reason, "TWR;INSUFFICIENT;<periods>;<skipped>;VALUATION"
//!     and "MWR;INSUFFICIENT;<spandays>;VALUATION";
//!   - a TWR product <= 0 has no real 365-geometric: the annualized
//!     field carries the marker "-" (product == 0 -> "-1.0000"), the
//!     absolute value is still reported.
//! A line may end in ";C<eur>": nothing was held when that day ended (no
//! missing price), and <eur> was paid in on it before the sales. A day after
//! such a one counts from the money paid: its spread and fees are a loss. A
//! series that opens with one starts at the first purchase's payment.
//! A third line always follows: "PNL;<eur>" - the window's profit in EUR
//! (V_end - V_0 - the post-start flows, two decimals), defined for any
//! window length (no marker).
//! When the first day carries a benchmark close, two more lines follow
//! in the same formats, "BTWR;..." and "BMWR;...": the public-market
//! equivalent - the first day's value and every later flow bought into
//! (sold out of) the benchmark at that day's close (a missing close
//! carries the last one). BTWR is the benchmark's price return over the
//! window, BMWR the money-weighted return the same money would have
//! earned there; a withdrawal larger than the benchmark position drives
//! it negative and marks both with VALUATION.
class ReturnMetrics {
public:
    //! Compute the two-line metric result of [series] (see the class
    //! doc for the exact line contract). Malformed lines are skipped and
    //! logged (the input is built by the caller); the valid lines are
    //! sorted by date, a repeated day keeps its first line.
    static std::string compute(const std::string &series);
};

#endif // NF_TX_CORE_RETURN_METRICS_H
