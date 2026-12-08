// What the portfolio pays: every dividend, fund distribution and interest
// payment by month (gross, tax, net), the last 12 months, and the next 12
// months projected from each position's own payments and today's quantity.
// The rows and their gross / tax come from Tax::income (one place decides
// what an income row is); this module only groups and projects them.
// An estimate, not a forecast of dividend growth.

#ifndef NF_TX_CORE_INCOME_H
#define NF_TX_CORE_INCOME_H

#include <string>
#include <vector>

#include "Tax.h"

namespace Income {

//! The income lines of [data] as of [today] (days since 1970-01-01). A
//! source is the ISIN a payment names, "CASH" (interest without one) or
//! "OTHER" (a dividend without one). Lines:
//!   "IM;<YYYY-MM>;<gross>;<tax>;<net>" per month with a payment, oldest first
//!   "IS;<source>;<gross12m>;<grossAll>;<payments>;<cadence>;<lastDay>;<projected>"
//!       per source, the largest projection first; cadence = MONTHLY,
//!       QUARTERLY, SEMIANNUAL, ANNUAL or IRREGULAR (the payment gaps of
//!       the last 24 months); projected = the next 12 months (0 = sold)
//!   "IT;<gross12m>;<net12m>;<projected>" the totals (the last 12 months
//!       end today)
//!   "IX;<YYYY-MM-DD>;<source>;<gross>" an expected payment in the next 12
//!       months: each payment of the last 12 months a year later, scaled
//!       from the shares held then to the shares held today
//!   "II;<ref>;<id,id,...>" the rows behind a figure: M:<YYYY-MM>, S:<source>
//!   "IW;<code>;<arg>" NOPRICE (count - foreign amounts without their FX
//!       line, valued 0), NOQTY (source - paid while no purchase of it was
//!       known: projected at the amount paid)
std::vector<std::string> compute(const Tax::IncomeData &data, long long today);

} // namespace Income

#endif //NF_TX_CORE_INCOME_H
