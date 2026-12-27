// Cash flows: where every euro of the bank account comes from and where it
// goes. Each bank row (RowSourceTag::kBank) is classified - INTERNAL (to or
// from one of the user's own accounts), INVEST (linked to a deposit or buy at
// a broker / exchange, or a payout from one), FEE, CASH, SPEND, INCOME - and
// the card rows join as spend. A bank row that settles a card payment (or
// tops up a card) is linked to it and left out of the spend: the card row is
// the counted one. The links are derived on every query; the user's taught
// links (sheet kind "FL") overlay them. Pure: no TransactionManager access.

#ifndef NF_TX_CORE_FLOWANALYSIS_H
#define NF_TX_CORE_FLOWANALYSIS_H

#include <map>
#include <set>
#include <string>
#include <vector>

#include "Spending.h"
#include "Transaction/BaseTransaction.h"

namespace Flow {

enum class Kind { Invest, Internal, Spend, Income, Fee, Cash, Unknown };

//! The serde token of [k] ("INVEST", "INTERNAL", ...).
const char *kindToken(Kind k);

//! Parse a kind token (case-sensitive). false = unknown token.
bool kindFromToken(const std::string &token, Kind &out);

//! A user's ruling on one bank row (sheet kind "FL"): a link to [otherKey]
//! (a downstream row) with [kind], a re-tag ([otherKey] empty), or a
//! rejection of the derived link ([rejected]: the row is classified as if
//! no link had been found).
struct Taught {
    std::string id;
    std::string bankKey;
    std::string otherKey;
    Kind kind = Kind::Unknown;
    bool rejected = false;
};

//! The key a link names a row by: its hash (a domestic mapped row as a
//! mapped one), its day and its amount in cents; a row whose hash is no
//! mapped row's own id (a Curve card's hash is the card, a CDC row has none)
//! adds its description. Survives a re-import: none of these change.
std::string rowKey(const BaseTransaction &tx);

//! The figures the FIRE tracker takes from measured flows: the monthly
//! averages of the last 12 months the bank data covers.
struct MeasuredMonth {
    int month = 0;                // year * 12 + month - 1
    double expenses = 0;
    double savings = 0;
};

struct Measured {
    bool valid = false;
    double expensesMonthly = 0;   // spend + fees + cash
    double savingsMonthly = 0;    // income - expenses
    int months = 0;               // bank months available; when valid, the averaged ones
    //! The averaged months, in the euros of their month.
    std::vector<MeasuredMonth> monthly;
};

//! A direct-debit mandate (the subscription key: creditor + mandate id)
//! and its last two payments; the FA line's record.
struct Mandate {
    std::string creditor;
    std::string mandate;
    std::string partner;          // the newest payment's partner
    int payments = 0;
    long long lastCents = 0;      // the newest payment, positive
    long long prevCents = 0;      // the one before (= last with one payment)
    long long firstDay = 0;
    long long lastDay = 0;
    //! The newest payment is over 1 % and over 0.50 EUR above the one before.
    bool raised = false;
};

//! What the user keeps another account for: what a transfer no broker row
//! explains is. Own = a move between own accounts; Invest = an investment
//! (a broker without an import); Card = spending, a move once a card import
//! covers the month (its payments are the spending then); NotMine = the
//! user's answer to a suggestion, the account counts like any partner's.
enum class OwnUse { Own, Invest, Card, NotMine };

struct OwnAccountUse {
    OwnUse use = OwnUse::Own;
    std::string label;   // may be empty
};

struct Input {
    const std::vector<BaseTransaction> *card = nullptr;     // the card ledger (bank rows included)
    const std::vector<BaseTransaction> *ledger = nullptr;   // the exchange / broker rows
    std::vector<Taught> taught;
    //! The user's other accounts by IBAN (the imported own IBAN column adds itself).
    std::map<std::string, OwnAccountUse> ownAccounts;
    //! The user's accounts the imported files name: an IBAN or the digits it
    //! ends with -> the depot. An entry in ownAccounts wins.
    std::map<std::string, std::string> foundAccounts;
    //! The user's depot names (Depot::Names).
    std::map<std::string, std::string> depotNames;
    //! The user's merchant categories and merges (the card spend's categories).
    std::map<std::string, SpendCategory> categoryOverrides;
    std::map<std::string, std::string> aliases;
};

//! The FLOWS query lines (amounts EUR, cent-rounded; texts ';;'-escaped, an
//! empty text "-"):
//!   "FM;<YYYY-MM>;<income>;<spend>;<fees>;<cash>;<invest>;<internal>;<save>;<bank 0|1>"
//!       every month from the first to the last with a bank or card row;
//!       spend = card spend + bank spend (settled rows out, refunds net),
//!       invest = linked outflows less payouts, internal = to own accounts
//!       less from them, save = income - spend - fees - cash - invest (not
//!       clamped; internal is part of it); bank = the month lies inside the
//!       bank data's span (else income and save are unknown, not 0)
//!   "FS;<YYYY-MM>;<IN|OUT|OWN>;<kind>;<label|->;<eur>"
//!       a bank month's money split for the Sankey, signed (a negative OUT
//!       amount is money in: a refund over the month's spend, a payout over
//!       the deposits, a negative save); IN sums to OUT per month. IN INCOME
//!       per partner; OUT CARD per spend category token (the card and the
//!       bank spend, refunds netted - the spending views' categories), FEE,
//!       CASH, INVEST per destination, SAVE
//!       (FM's save); OWN INTERNAL per own account, outside the balance (the
//!       save holds it). Only months inside the bank span; 0 amounts left out
//!   "FD;<INVEST|INTERNAL|INCOME>;<destination>;<eur>;<rows>;<firstDay>;<lastDay>"
//!       per destination, the largest first: a broker's depot (Depot::keyOf:
//!       "tr", "kraken", "Binance", "mapped:<profile>" ...), else the partner
//!   "FK;<bankKey>;<kind>;<how>;<day>;<eur>;<text>;<otherKey|->;<otherDay|->;
//!    <otherEur>;<otherDepot|->;<taughtId|->"
//!       a bank row with a link or a ruling; how = EXACT (the closest
//!       pair first), COVER (98 % or more of the amount), PARTNER (2+ of
//!       the partner's other rows are linked, one exact or taught, and half
//!       or more of its outflows inside the linked accounts' spans), SETTLED
//!       (a card payment),
//!       BATCH (a day's card payments), TOPUP (a card top-up), TAUGHT
//!   "FG;<recipient>;<payments>;<eur>;<firstDay>;<lastDay>;<recurring 0|1>;<iban|iban|->"
//!       a recipient of plain spend nothing explains: no link, no ruling, no
//!       category (a user's category answers, OTHER too); the largest first
//!   "FU;<bankKey>;<day>;<eur>;<partner>;<purpose>;<recurring 0|1>;<recipient>"
//!       the payments of the FG line before them, by day - the rows a user
//!       may want to teach one by one
//!   "FA;<creditor>;<mandate>;<partner>;<payments>;<lastEur>;<prevEur>;
//!    <firstDay>;<lastDay>;<raised 0|1>"
//!       a direct-debit mandate (the subscription key), the newest first;
//!       raised = the last payment is over 1 % (and 0.50 EUR) above the one before
//!   "FP;<partnerKey>;<partner>;<payments>;<last12m>;<typical>;<lastDay>"
//!       a salary: an inbound partner paying at a monthly rhythm (3+
//!       payments, a median of 50 EUR or more)
//!   "FJ;<partnerKey>;<day>;<before>;<after>" a salary's level changed by
//!       5 % or more and held (two of the next three payments);
//!       a one-off (13th / 14th salary) is no level
//!   "FE;<year>;<fees>;<rows>" the bank fees per year
//!   "FF;<source>;<lastDay>;<rows>" per row source: its newest row
//!   "FR;<expensesMonthly>;<savingsMonthly>;<months>" the measured FIRE
//!       figures, only with 12 or more bank months: averaged over the last
//!       12 months that have rows (<months> of them; a month without rows
//!       is a missing statement)
//!   "FQ;<name>;<iban>;<rows>;<eur out>;<firstDay>;<lastDay>" a question: a
//!       person's name on 3 or more IBANs, one line per IBAN without an answer
//!       (an "OA" entry), the most money out first
//!   "FX;<name>;<iban>;<depot>;<FILE|LINKS>;<rows>;<eur out>;<firstDay>;<lastDay>"
//!       an account "for investing" nobody had to enter: a file named it, or
//!       two or more exact links of the user's own name go to this one depot,
//!       none to another, and they are half or more of its transfers. An "OA" entry for the IBAN replaces it
//!   "FW;FOREIGN;<n>" bank rows in another currency without an EUR rate (left out);
//!   "FW;NOBANK" no bank rows at all
std::vector<std::string> lines(const Input &input);

//! The broker rows: EUR deposits / payouts (BlockPit's EUR transfers by
//! their label), and EUR-priced buys of an account no EUR deposit funds; a
//! BlockPit withdrawal and an equal deposit within 2 days (EUR moved between
//! two exchanges) are neither.
//! The rows a user may link [bankKey] to: deposits, buys and payouts within
//! 14 days, the closest amount first, at most 20:
//! "FO;<otherKey>;<day>;<eur>;<depot>;<text>".
std::vector<std::string> candidates(const Input &input, const std::string &bankKey);

//! The bank rows the spending views count, as spend rows (SpendRow::bank,
//! merchant = the partner, keywordText = the purpose): plain spend (its
//! refunds negative) and cash (category CASH). Investments, own-account
//! moves, settled card payments, fees, income and rows without an EUR rate are left
//! out. The user's merges are NOT applied (the caller merges them with
//! the card rows).
std::vector<SpendRow> spendRows(const Input &input);

//! The spendRows() total per bank account (the row's wallet name).
std::map<std::string, double> spentByAccount(const Input &input);

//! What the bank paid in at [depot] per day (YYYY-MM-DD), cents, payouts negative.
std::map<std::string, long long> investedByDay(const Input &input, const std::string &depot);

//! The direct-debit mandates of [input], the newest payment first.
std::vector<Mandate> mandates(const Input &input);

//! The measured FIRE figures of [input] (valid with 12+ bank months).
Measured measured(const Input &input);

} // namespace Flow

#endif //NF_TX_CORE_FLOWANALYSIS_H
