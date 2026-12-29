#ifndef NF_TX_CORE_SPENDING_H
#define NF_TX_CORE_SPENDING_H

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Transaction/BaseTransaction.h"

//! The spending category of a card payment. The core owns the
//! vocabulary: the serde carries the token, the app renders it.
enum class SpendCategory {
    Groceries,      //!< "GROCERIES"
    Dining,         //!< "DINING"
    Transport,      //!< "TRANSPORT"
    Shopping,       //!< "SHOPPING"
    Subscriptions,  //!< "SUBSCRIPTIONS"
    Utilities,      //!< "UTILITIES"
    Entertainment,  //!< "ENTERTAINMENT"
    Travel,         //!< "TRAVEL"
    Health,         //!< "HEALTH"
    Housing,        //!< "HOUSING" (rent, running costs)
    Insurance,      //!< "INSURANCE"
    Loans,          //!< "LOANS" (loan and leasing rates)
    Taxes,          //!< "TAXES" (tax office, social insurance, levies)
    Cash,           //!< "CASH"
    Other,          //!< "OTHER"
};

//! The serde token of [c] ("GROCERIES", ...).
const char *spendCategoryToken(SpendCategory c);

//! Parse a serde category token (case-sensitive). false = unknown token.
bool spendCategoryFromToken(const std::string &token, SpendCategory &out);

//! All categories in display order.
const std::vector<SpendCategory> &allSpendCategories();

//! One card payment (or refund) as the spending views see it.
struct SpendRow {
    //! The merchant as exported (first spelling seen wins in the views).
    std::string merchant;
    //! The normalized merchant (see Spending::merchantKey) - the override key.
    std::string key;
    int year = 0;
    int month = 0;
    //! Days since 1970-01-01 (the recurring cadence math).
    long long epochDay = 0;
    //! EUR spent: > 0 a payment, < 0 a refund.
    double eur = 0.0;
    //! The category the export itself carries (Curve), empty = none.
    std::string exportCategory;
    //! More text the keyword table reads after the merchant (a bank row's
    //! purpose: "Miete", "Kreditrate"), empty = none.
    std::string keywordText;
    //! A bank statement row (see Flow::spendRows), not a card payment.
    bool bank = false;
    //! The transaction the row stands for.
    int transactionId = 0;
};

namespace Spending {

//! The grouping key of one vendor: lower-case, trimmed, inner whitespace
//! collapsed, Curve's name before a shop ("Crv*", "Curve ") and the refund prefixes and the per-payment references
//! removed, then the vendor normalized - a web suffix off each word
//! ("yfood.eu" -> "yfood", at least 3 characters stay) and trailing legal
//! forms / sales-channel words off the end while another word stays
//! ("yfood labs gmbh" -> "yfood", "Spotify AB" -> "spotify"). The keyword
//! table matches the form before that normalization ("apple.com" stays a
//! subscription).
std::string merchantKey(const std::string &merchant);

//! Who a bank payment went to when Curve only routed it: [partner] without
//! Curve's prefix, or the shop [text] names behind it when the partner is
//! Curve itself; else [partner].
std::string behindCurve(const std::string &partner, const std::string &text);

//! True for a card payment of one of [sources] (RowSourceTag) whose text says that Curve routed it.
bool namesCurve(const BaseTransaction &tx, const std::set<std::string> &sources);

//! The payments that [rows] hold twice, as (the row of a card of [sources],
//! the row of Curve's own export). A card row that does not name Curve is
//! never paired: two real purchases can have one amount and one day. The card
//! has it 1 day before (the time zone) to 7 days after the payment, a row of
//! the same shop first, the oldest open payment first; 8 to 31 days only for
//! the same shop and when neither side has another candidate. A Curve row
//! whose notes name the card row it stands for is taken.
using CurvePairs = std::vector<std::pair<const BaseTransaction *, const BaseTransaction *>>;
CurvePairs curvePairs(const std::vector<const BaseTransaction *> &rows, const std::set<std::string> &sources);

//! The pairs of the cards whose row stays beside Curve's: a broker's own card
//! and a mapped file. Their row moves that place's cash, but the payment is
//! Curve's: the spending figures leave the card's row out.
CurvePairs keptCurvePairs(const std::vector<BaseTransaction> &cardTransactions);

//! [merchant] for display: the per-payment references and the card /
//! refund prefixes removed, case kept ("PAYPAL *SPOTIFY 1111" -> "PAYPAL SPOTIFY").
//! A reference is a heuristic: a token starting with '#', with 3+ digits, or
//! 6+ characters mixing digits and letters. A shorter mixed reference
//! ("1A2B") stays and splits the merchant; a numeric part of a name
//! ("Cafe 1234") is dropped and merges two shops.
std::string displayMerchant(const std::string &merchant);

//! The category of [merchant]: an export category that maps onto the
//! vocabulary wins, else the built-in keyword table, else OTHER.
SpendCategory categorize(const std::string &merchant, const std::string &exportCategory);

//! The built-in keyword table in match order, as (keyword, category).
std::vector<std::pair<std::string, SpendCategory>> keywords();

//! The payments and refunds of the card bucket. Top-ups, transfers,
//! excluded rows (REFUNDED/Declined) and other credits are left out. Sign:
//! a CDC card or manual row books a payment negative, a Curve row
//! positive (told apart by the row source, see RowSource.h). A row
//! dated outside kFirstSpendYear..kLastSpendYear is left out (and logged),
//! which keeps history() to a bounded month range. [bankRows] false skips
//! the bank statement rows of the card ledger: the spending views take
//! those classified (Flow::spendRows), not every outflow. A card row that
//! repeats a Curve payment is left out (see keptCurvePairs).
constexpr int kFirstSpendYear = 2000;
constexpr int kLastSpendYear = 2100;
std::vector<SpendRow> rowsFrom(const std::vector<BaseTransaction> &cardTransactions, bool bankRows = true);

//! [rows] with the user's merchant merges applied ([aliases] = merchant
//! key -> group key, see BalanceSheet::aliasMap): a merged row takes its
//! group's key, and every row of a group (merged or one key) shows the
//! text of the group's newest payment - the name the vendor uses now.
void applyAliases(std::vector<SpendRow> &rows, const std::map<std::string, std::string> &aliases);

//! The category of one row: the user override for its key, else categorize
//! (the merchant, then the row's keywordText).
SpendCategory categoryOf(const SpendRow &row,
                         const std::map<std::string, SpendCategory> &overrides);

//! "YYYY-MM" -> (year, month); false on a malformed month.
bool parseMonth(const std::string &ym, int &year, int &month);

//! Spend per category in [year]/[month] (year 0 = all time; net of refunds), every category
//! with activity, in vocabulary order: "CAT;<token>;<eur>;<payments>".
std::vector<std::string> byCategory(const std::vector<SpendRow> &rows,
                                    const std::map<std::string, SpendCategory> &overrides,
                                    int year, int month);

//! Net spend of [category] in [year]/[month].
double spentIn(const std::vector<SpendRow> &rows,
               const std::map<std::string, SpendCategory> &overrides,
               SpendCategory category, int year, int month);

//! Net spend per month from the first to the last month with a row (months
//! in between without one included as 0), oldest first:
//! "HIS;<YYYY-MM>;<eur>". [all] = every category, else only [category].
std::vector<std::string> history(const std::vector<SpendRow> &rows,
                                 const std::map<std::string, SpendCategory> &overrides,
                                 bool all, SpendCategory category);

//! Net spend per day with a row, oldest first: "DAY;<YYYY-MM-DD>;<eur>".
//! The days of a month sum to its byCategory total.
std::vector<std::string> daily(const std::vector<SpendRow> &rows);

//! The merchants of [year]/[month] (year 0 = all time), the largest spend
//! first: "MER;<merchant>;<token>;<eur>;<payments>;<overridden 0|1>"
//! (the merchant in its display form, see displayMerchant; ';;'-escaped).
std::vector<std::string> merchants(const std::vector<SpendRow> &rows,
                                   const std::map<std::string, SpendCategory> &overrides,
                                   int year, int month);

//! The payments and refunds of the merchant shown as [merchant] in
//! merchants(), over all months: "MROW;<transactionId>" in row order.
std::vector<std::string> merchantRows(const std::vector<SpendRow> &rows, const std::string &merchant);

//! Recurring payments: a merchant whose payments come at a steady rhythm -
//! WEEKLY (median gap 5-9 days), MONTHLY (25-35), YEARLY (350-380, two
//! payments suffice) or any other interval of 10-120 days (DAYS) - with
//! every gap inside that window except one per four payments, and no gap
//! over three times the run's median one. A pause (over three times the
//! rhythm of the whole history, at least 5 days, and of the run after it)
//! ends a run: a payment that restarted is judged on its payments since
//! the last pause. Three
//! payments must also agree on the amount (within 25 % of the median);
//! from four on a varying amount is flagged, not rejected, and its
//! typicalEur is the average (a steady one shows the median). Still active =
//! the next payment at most one interval overdue, or the wait since the
//! last one within its longest gap so far, judged as of the earlier
//! of [todayEpochDay] and the newest date of any row in [rows]. Largest monthly cost
//! first:
//! "REC;<merchant>;<token>;<typicalEur>;<WEEKLY|MONTHLY|YEARLY|DAYS>;
//!  <lastDate>;<nextDate>;<payments>;<intervalDays>;<variable 0|1>"
//! (dates YYYY-MM-DD; the merchant without its payment references).
std::vector<std::string> recurring(const std::vector<SpendRow> &rows,
                                   const std::map<std::string, SpendCategory> &overrides,
                                   long long todayEpochDay);

} // namespace Spending

#endif //NF_TX_CORE_SPENDING_H
