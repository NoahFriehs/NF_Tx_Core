// The value types of the balance sheet: the token enums and the one
// struct per sheet kind (the class and its serde live in BalanceSheet.h).

#ifndef NF_TX_CORE_BALANCESHEETTYPES_H
#define NF_TX_CORE_BALANCESHEETTYPES_H

#include <ctime>
#include <string>
#include <utility>
#include <vector>

#include "Spending.h"

//! The user-declared category of a non-financial asset. The core is the
//! vocabulary owner: the serde line carries one of the six tokens, the
//! parser rejects anything else (the serde IS the validator), and the app
//! picker hardcodes the same six tokens to build and pick - one list, no
//! drift channel.
enum class AssetCategory {
    RealEstate,   //!< "REAL_ESTATE" - home, land, property
    Vehicle,      //!< "VEHICLE" - car, motorcycle, boat, ...
    Art,          //!< "ART" - paintings, sculpture, jewelry
    Collectible,  //!< "COLLECTIBLE" - stamps, coins, cards, figurines
    Commodity,    //!< "COMMODITY" - gold, silver, wine, timber
    Other,        //!< "OTHER" - anything that fits no bucket above
};

//! The serde token of [c] ("REAL_ESTATE", ...).
const char *categoryToken(AssetCategory c);

//! Parse a serde category token (case-sensitive). false = unknown token.
bool categoryFromToken(const std::string &token, AssetCategory &out);

//! The metric a goal tracks (the core owns the two-token vocabulary;
//! the sheet's GP progress lines carry the metric's VALUE, never a
//! recomputation of it - one source of truth, the app renders only).
enum class GoalMetric {
    NetWorth,   //!< "NET_WORTH" - the snapshot's net line
    Assets,     //!< "ASSETS" - the snapshot's tracked-assets line
};

//! The serde token of [m] ("NET_WORTH" / "ASSETS").
const char *metricToken(GoalMetric m);

//! Parse a serde metric token (case-sensitive). false = unknown token.
bool metricFromToken(const std::string &token, GoalMetric &out);

//! The crossing direction of a price alert (the core owns the two-token
//! vocabulary; the serde line carries one of the two case-sensitive
//! tokens, the parser rejects anything else, and the app picker
//! hardcodes the same two - one list, no drift channel).
enum class AlertDirection {
    Above,  //!< "ABOVE" - the condition is "price strictly above the threshold"
    Below,  //!< "BELOW" - the condition is "price strictly below the threshold"
};

//! The serde token of [d] ("ABOVE" / "BELOW").
const char *directionToken(AlertDirection d);

//! Parse a serde direction token (case-sensitive). false = unknown token.
bool directionFromToken(const std::string &token, AlertDirection &out);

//! The kind of a manually entered transaction (the core owns the
//! vocabulary; the serde carries the token, the parser rejects anything
//! else). Each maps onto an existing ledger semantic - see
//! DataHolder::syncManual.
enum class ManualType {
    Buy,          //!< "BUY" - crypto bought for EUR
    Sell,         //!< "SELL" - crypto sold for EUR
    Reward,       //!< "REWARD" - crypto received as a reward (bonus)
    TransferIn,   //!< "TRANSFER_IN" - crypto moved in from outside
    TransferOut,  //!< "TRANSFER_OUT" - crypto moved out
    Spend,        //!< "SPEND" - a card-style EUR payment to a merchant
};

//! The serde token of [t] ("BUY", ...).
const char *manualTypeToken(ManualType t);

//! Parse a serde manual type token (case-sensitive). false = unknown.
bool manualTypeFromToken(const std::string &token, ManualType &out);

//! One manually entered transaction (the manual collection). The sheet
//! is its durable home (it survives every import and restore); the core
//! mirrors it into the live ledger as ordinary rows.
struct ManualTx {
    //! App-generated id (a UUID), the upsert/delete key. Same rules as
    //! Liability::id.
    std::string id;
    //! Wall-clock "YYYY-MM-DDTHH:MM:SS" (validated, stored verbatim).
    std::string time;
    ManualType type = ManualType::Buy;
    //! Crypto types: the currency symbol (1..16 ASCII letters/digits).
    //! SPEND: the merchant (free text, escaped, max 512).
    std::string symbol;
    //! Units of [symbol] (> 0, finite); SPEND ignores it (the EUR amount is
    //! the row).
    double amount = 0.0;
    //! The EUR value of the row (>= 0, finite); SPEND: the paid amount (> 0).
    double eur = 0.0;
    //! Optional note (escaped; empty = none, "-" in the line).
    std::string note;
};

//! A user re-assignment of a merchant to a category (the category
//! override collection); keyed by the merchant's normalized key.
struct CategoryOverride {
    //! App-generated id (a UUID), the upsert/delete key.
    std::string id;
    //! The merchant as shown (escaped text, max 512); its key is
    //! Spending::merchantKey of it.
    std::string merchant;
    SpendCategory category = SpendCategory::Other;
};

//! A user merge of two merchant spellings of one vendor ("yfood labs
//! gmbh" + "yfood.eu"): the spending views group both keys' payments as
//! one merchant. Merges chain into groups (A+B, B+C = one group of three).
//! Both are texts as shown, keyed by Spending::merchantKey.
struct MerchantAlias {
    //! App-generated id (a UUID), the upsert/delete key.
    std::string id;
    //! The merged merchant (escaped text, max 512).
    std::string from;
    //! The merchant it joins (escaped text, max 512).
    std::string to;
};

//! One fund's deemed distribution for a year (ausschüttungsgleiche Erträge,
//! from the OeKB fund report), entered by the user: the broker statement
//! does not carry it. The tax overview taxes it and raises the fund's basis.
struct DeemedDistribution {
    //! App-generated id, the upsert/delete key.
    std::string id;
    int year = 0;
    std::string isin;
    //! EUR, >= 0.
    double eur = 0.0;
    //! The day it counts as received ("YYYY-MM-DD", in [year]); "" = 31 December.
    std::string day;
};

//! What the user says an ISIN stands for in the tax (kind "AK"): "SHARE",
//! "FUND" or "DERIVATIVE"; without one the core reads it off the name.
struct TaxAssetKind {
    std::string id;
    std::string isin;
    std::string kind;
};

//! The foreign withholding tax of a year the user read off the broker's
//! annual statement (kind "QW"): creditable against the E1kv's KESt.
struct ForeignTax {
    std::string id;
    int year = 0;
    double eur = 0;
};

//! A price the user entered for a tax figure the price history cannot
//! answer (kind "TP"): EUR per unit of a coin ("PX") or a currency ("FX")
//! on one day. The app uses it only where the history has no price.
struct TaxPrice {
    std::string id;
    std::string kind;     // "PX" or "FX"
    std::string symbol;
    std::string day;      // YYYY-MM-DD
    double eur = 0;
};

//! A bank account's balance the user knows on one day (kind "BK"): the
//! account (the bank wallet's name) is anchored to it instead of counting
//! its statement's net flow from 0.
struct BankBalance {
    std::string id;
    std::string account;
    std::string day;      // YYYY-MM-DD, the balance at the end of that day
    double eur = 0;       // signed: an overdrawn account is negative
};

//! One of the user's own accounts at another bank (kind "OA"): what a
//! transfer to or from its IBAN is in the cash flows follows its [use]
//! (Flow::OwnUse).
struct OwnAccount {
    std::string id;
    std::string iban;    // upper case, no spaces
    std::string label;   // may be empty
    //! "INVEST", "CARD" or "NONE" (not the user's account); empty = a plain own account.
    std::string use;
};

//! The user's name for a depot (kind "DP"): [depot] = its key (Depot::keyOf).
//! Two depots with one name are one; a name that is another depot's key joins that one.
struct DepotName {
    std::string id;
    std::string depot;
    std::string name;
};

//! The user's ruling on one bank row's cash flow (kind "FL", see
//! FlowAnalysis.h): [kind] a Flow::Kind token or "NONE" (the derived link
//! rejected); [otherKey] the linked row's key, empty for a re-tag. One per
//! bank row (keyed by its row key, which survives a re-import).
struct FlowMark {
    std::string id;
    std::string bankKey;
    std::string otherKey;
    std::string kind;
};

//! The user's mark on an incoming transfer someone else sent (kind "GI"):
//! a gift (the donor's cost and day carry over) or a payment (income at the
//! arrival value). The row is found by coin + minute + amount, which survive
//! a re-import (row ids do not).
struct ReceivedMark {
    std::string id;
    std::string coin;
    std::string minute;    // YYYY-MM-DD HH:MM
    double amount = 0;
    bool gift = false;
    double basisEur = -1;  // < 0 = not entered (gifts only)
    std::string acqDay;    // YYYY-MM-DD, "" = not entered (gifts only)
};

//! A tax option chosen for a year (kind "TO"): its line's presence turns
//! it on. Only 2022 has one - Neu crypto sold 1.1.-28.2.2022 taxed at
//! 27.5 % instead of as speculation income (§ 124b Z 384 lit. c EStG).
struct TaxOption {
    std::string id;
    int year = 0;
    //! "" = the 2022 option (§ 124b Z 384 lit. c); "NEUFIRST" = the year's
    //! sales take Neu lots before Alt ones.
    std::string kind;
};

//! A fund's manual split in one look-through dimension (kind "FS"): wins
//! over the issuer's published composition.
struct FundSplit {
    std::string id;
    std::string isin;
    //! COUNTRY, REGION or SECTOR.
    std::string dimension;
    //! key -> percent, in input order; the sum is at most 100.
    std::vector<std::pair<std::string, double>> weights;
};

//! One watched coin or ticker (the watchlist collection): followed, not held.
struct WatchItem {
    //! App-generated id (a UUID), the upsert/delete key.
    std::string id;
    //! A crypto symbol ("BTC") or a market ticker ("EUNL.DE"): 1..16 chars
    //! of [A-Z0-9.^=-] (the ticker rule).
    std::string symbol;
    //! The day it was added (YYYY-MM-DD) - the "since added" reference.
    std::string added;
    //! "COIN" / "STOCK" and the name it was picked by; "" = typed, the app guesses.
    std::string kind;
    std::string name;
};

//! A monthly spending limit for one category (the budget collection).
struct Budget {
    //! App-generated id (a UUID), the upsert/delete key.
    std::string id;
    SpendCategory category = SpendCategory::Other;
    //! The monthly limit, EUR (> 0, finite).
    double limitEur = 0.0;
};

//! One user-maintained debt line (the liability collection). The current
//! balance is core-computed (closed-form amortization) and never
//! user-declared - the user enters four numbers, the core owns the math.
struct Liability {
    //! App-generated id (a UUID), the upsert/delete key. Non-empty,
    //! ASCII letters/digits/'-', max 64 chars, no ';'.
    std::string id;
    //! Free user text (escaped as ';;' in the line format).
    std::string label;
    //! Principal at the start, EUR (>= 0).
    double principalEur = 0.0;
    //! Nominal annual rate in percent (>= 0).
    double annualRatePct = 0.0;
    //! Wall-clock start date (the loan's first day), exactly as displayed.
    int startYear = 0;
    int startMonth = 0;
    int startDay = 0;
    //! Scheduled end - hasEndDate = false means an open end.
    bool hasEndDate = false;
    int endYear = 0;
    int endMonth = 0;
    int endDay = 0;
    //! Fixed monthly payment, EUR (0 = no payment: the balance only
    //! compounds).
    double monthlyPaymentEur = 0.0;

    //!
    //! Closed-form amortized balance as of [asOf] (wall clock):
    //!   i  = annualRatePct / 1200                 (monthly rate)
    //!   n  = whole months from the start to asOf, floored at 0; capped at
    //!        the months to the end date when one is set
    //!   past the end date            -> 0
    //!   M > 0, i > 0:  B = P (1+i)^n - M ((1+i)^n - 1) / i
    //!   M > 0, i == 0: B = P - M n                (the i -> 0 limit)
    //!   M == 0,        B = P (1+i)^n   (i == 0 -> P: pure compounding)
    //!   B = max(0, B)                            (an overpay pays off)
    //! Month-level granularity (the day positions do not count); this is a
    //! smooth, hand-fixturable model of the common annuity, not a
    //! banking-grade day-count convention.
    double balanceAsOf(const std::tm &asOf) const;
};

//! One user-maintained goal (the goal collection): a declared target
//! amount on one of the two core metrics. [progress] is core-computed in
//! the snapshot from the metric's current value - the user declares the
//! TARGET, the core owns the math (no contribution projection, no
//! forecast: the target date is a reference point, not an input to any
//! computation in this build).
struct Goal {
    //! App-generated id (a UUID), the upsert/delete key. Same rules as
    //! Liability::id.
    std::string id;
    //! Free user text (escaped as ';;' in the line format).
    std::string label;
    //! The declared target, EUR (>= 0). 0 is degenerate: the GP line
    //! carries the insufficient marker instead of a progress value (the
    //! core never divides by it).
    double targetEur = 0.0;
    //! Optional target date - a reference point the display shows, never
    //! consumed by the core's math.
    bool hasTargetDate = false;
    //! The target date, exactly as displayed ("YYYY-MM-DD", the
    //! validated form, stored verbatim like Asset::updated).
    std::string targetDate;
    //! The metric the goal tracks ("NET_WORTH" / "ASSETS").
    GoalMetric metric = GoalMetric::NetWorth;
};

//! One user-maintained price alert (the alert collection): a threshold
//! on the current EUR price of one held symbol. The CROSSING IS OWNED BY
//! THE CORE (see alertCheck): the [fired] latch is armed/disarmed by the
//! automaton, and the app builds and renders lines only (the UI always
//! builds the line with fired = false = creation or a deliberate
//! re-arm by edit).
struct PriceAlert {
    //! App-generated id (a UUID), the upsert/delete key. Same rules as
    //! Liability::id.
    std::string id;
    //! A held currency symbol (the core's token, e.g. "BTC"): non-empty,
    //! ASCII letters/digits, max 16 chars.
    std::string symbol;
    //! The crossing direction.
    AlertDirection direction = AlertDirection::Above;
    //! The threshold, EUR (>= 0, finite).
    double thresholdEur = 0.0;
    //! The latched-crossing state (see alertCheck).
    bool fired = false;
    //! The wall-clock "YYYY-MM-DDTHH:MM:SS" of the pass that fired (the
    //! asOf of that evaluation); empty = never (the line carries "-").
    std::string firedIso;
};

//! The core-owned goal-achieved latch (keyed per goal id in the sheet):
//! it EXISTS only while its goal is latched as reached - the fired
//! progress is the only non-default state, and it re-arms automatically
//! when the progress drops below 1 (a goal can swing). Core-managed:
//! never user-editable (setLine rejects the "GA" kind), persisted in
//! the save section as the "GA" line while latched.
struct GoalLatch {
    bool fired = false;
    //! The fired stamp ("YYYY-MM-DDTHH:MM:SS" as wall-clock ISO), empty
    //! when unfired.
    std::string firedIso;
};

//! One user-maintained non-financial asset entry (the asset collection).
//! PURE STATIC value: no schedule math - the user re-declares the value
//! when it changes and stamps [updated], the "honesty signal" of how
//! fresh the declared value is (the core never recomputes it).
struct Asset {
    //! App-generated id (a UUID), the upsert/delete key. Same rules as
    //! Liability::id.
    std::string id;
    //! Free user text (escaped as ';;' in the line format).
    std::string label;
    //! The declared category (one of the six tokens, core-validated).
    AssetCategory category = AssetCategory::Other;
    //! User-declared current value, EUR (>= 0).
    double valueEur = 0.0;
    //! Wall-clock "last updated" stamp, local time, the validated
    //! "YYYY-MM-DDTHH:MM:SS" form (the serde stores it verbatim).
    std::string updated;
    //! Optional note (escaped; empty = none, "-" in the line).
    std::string note;
};

#endif // NF_TX_CORE_BALANCESHEETTYPES_H
