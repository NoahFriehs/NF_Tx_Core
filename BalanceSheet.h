// The user-owned balance-sheet state of the core (ruling: offline
// functionality lives in the core). The sheet holds the collections the
// user maintains by hand - liabilities, non-financial assets, goals and
// price alerts in this build - the core-owned per-goal alert latch -
// plus the core-owned line-serde that is ALSO the v5 save-section
// format: the on-disk section, the C-surface lines and the UI rows are
// the same text, so the app never re-implements the contract.
//
// The sheet is NOT import state: clearAll() (the import-state reset) must
// never touch it. It is stored alongside the import state in the core's
// save (the additive v5 balanceSheet section) and survives every
// init/restore/clearAll sequence the app runs.

#ifndef NF_TX_CORE_BALANCESHEET_H
#define NF_TX_CORE_BALANCESHEET_H

#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Fire.h"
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

class BalanceSheet {
public:
    //! The liability collection (active; input order, which the line list
    //! keeps).
    const std::vector<Liability> &getLiabilities() const { return liabilities_; }
    std::vector<Liability> &mutableLiabilities() { return liabilities_; }

    //! The non-financial asset collection (active; input order).
    const std::vector<Asset> &getAssets() const { return assets_; }
    std::vector<Asset> &mutableAssets() { return assets_; }

    //! The goal collection (active; input order).
    const std::vector<Goal> &getGoals() const { return goals_; }
    std::vector<Goal> &mutableGoals() { return goals_; }

    //! The price alert collection (active; input order).
    const std::vector<PriceAlert> &getPriceAlerts() const { return priceAlerts_; }
    std::vector<PriceAlert> &mutablePriceAlerts() { return priceAlerts_; }

    //! The manual transaction collection (active; input order).
    const std::vector<ManualTx> &getManualTxs() const { return manualTxs_; }

    //! The category overrides (active; input order) and as the
    //! merchant key -> category map the spending views take (a later
    //! entry for the same key - or the same merged group, under its group
    //! key - wins).
    const std::vector<CategoryOverride> &getCategoryOverrides() const { return overrides_; }
    std::map<std::string, SpendCategory> overrideMap() const;

    //! The merchant merges (active; input order) and as the merchant key ->
    //! group key map (every merged key except the group key itself; the
    //! group key = the group's smallest key).
    const std::vector<MerchantAlias> &getMerchantAliases() const { return aliases_; }
    std::map<std::string, std::string> aliasMap() const;

    //! The watchlist (active; input order).
    const std::vector<WatchItem> &getWatchlist() const { return watchlist_; }

    //! The deemed distributions (active; input order).
    const std::vector<DeemedDistribution> &getDeemed() const { return deemed_; }
    const std::vector<ForeignTax> &getForeignTax() const { return foreignTax_; }
    const std::vector<TaxOption> &getTaxOptions() const { return taxOptions_; }
    const std::vector<TaxPrice> &getTaxPrices() const { return taxPrices_; }
    const std::vector<ReceivedMark> &getReceivedMarks() const { return receivedMarks_; }
    const std::vector<FundSplit> &getFundSplits() const { return fundSplits_; }

    //! The budget collection (active; input order).
    const std::vector<Budget> &getBudgets() const { return budgets_; }

    //! The core-owned budget latches: "<budgetId>;<YYYY-MM>" -> the highest
    //! level (80 or 100) already notified that month. Never user-editable
    //! (setLine rejects "BX"); persisted as "BX;<budgetId>;<YYYY-MM>;<level>".
    int budgetLatch(const std::string &budgetId, const std::string &month) const;
    void setBudgetLatch(const std::string &budgetId, const std::string &month, int level);
    //! Drops latches of other months and of deleted budgets; true = any dropped.
    bool pruneBudgetLatches(const std::string &month);

    //! The core-owned goal-achieved latches (goal id -> latch). A latch
    //! EXISTS only while its goal is latched as reached (the fired state
    //! is the only non-default state; it re-arms automatically when the
    //! progress drops below 1). Core-managed (never user-editable -
    //! setLine rejects the "GA" kind).
    const std::map<std::string, GoalLatch> &getGoalLatches() const { return goalLatches_; }

    //! The sum of the declared asset values (the non-financial part of
    //! the net-worth snapshot).
    double assetsTotal() const;

    //! The sheet's value per day (kind "SV", core-owned, never
    //! user-editable): non-financial assets minus liabilities, "YYYY-MM-DD"
    //! -> EUR. The hero percent divides by the net worth as it was on its
    //! basis day; the wallet series cannot know what the sheet held then.
    //! Persisted as "SV;<day>;<eur>", kept OUT of the own export (derived).
    const std::map<std::string, double> &getSheetValues() const { return sheetValues_; }

    //! Upserts [asOf]'s sheet value (the last call of a day wins) and drops
    //! the records older than kSheetValueDays. true = the stored state changed.
    bool recordSheetValue(const std::tm &asOf);

    //! Enough for the longest hero basis (30 days) plus a few quiet days.
    static constexpr int kSheetValueDays = 35;

    //! The net worth without the non-financial assets (the FIRE base: a
    //! house or a car does not pay for living).
    double investableNetWorth(double trackedAssetsEur, const std::tm &asOf) const {
        return netWorth(trackedAssetsEur, asOf) - assetsTotal();
    }

    //! The FIRE settings (kind "FI", one line; the defaults until set).
    const FireSettings &fireSettings() const { return fire_; }

    //!
    //! The net-worth snapshot - the read-only contract the net-worth
    //! screen shows. Consumers dispatch on the KIND PREFIX, never the
    //! position (each collection appends its lines after the NW line):
    //!   NW;<trackedAssets>;<nonFinancial>;<liabilities>;<net>
    //! followed by one GP line per goal, in stored goal order:
    //!   GP;<id>;<current>;<target>;<progress|->;<reached|->>
    //! then one line per recorded sheet value, oldest first:
    //!   SV;<YYYY-MM-DD>;<sheetNet>
    //! [trackedAssetsEur] = the core's own current EUR wallet value, the
    //! internal "EUR" cash buffer INCLUDED - injected by the caller (the
    //! sheet holds no wallet state of its own; the buffer-inclusion
    //! semantic is core-pinned at the injection point, so the display can
    //! never drift from it). SIGNED: a negative buffer or a negative
    //! wallet can make it negative; [nonFinancial] = assetsTotal();
    //! [liabilities] = the sum of the closed-form current balances at
    //! [asOf]; [net] = tracked + nonFinancial - liabilities (SIGNED -
    //! debts above assets stay negative, never clamped).
    //! GP line fields: [current] = the goal's METRIC value (NET_WORTH =
    //! the net field, ASSETS = the tracked value - both SIGNED); [target]
    //! as declared; [progress] = current / target (SIGNED, unclamped),
    //! OR "-" for a degenerate target (<= 0: the insufficient marker -
    //! the core never divides); [reached] = "reached" when progress >= 1,
    //! "-" otherwise (and on a degenerate target: no progress, no
    //! crossing).
    std::vector<std::string> snapshot(double trackedAssetsEur,
                                      const std::tm &asOf) const;

    //! The edge-triggered alert check (the latched crossing automaton,
    //! core-owned and fixture-pinned). For every price alert with latch
    //! [fired] and current price [L] (from [currentPrice]; false = the
    //! core has no current price for the symbol - a symbol no longer
    //! held - so the alert is SKIPPED ENTIRELY: untouched, never firing
    //! or disarming, no invented "last price"):
    //!   ABOVE: cond = L > threshold     BELOW: cond = L < threshold
    //!   !cond          -> fired = false, fired stamp cleared (disarm)
    //!   cond && !fired -> fire: fired = true, fired stamp = [asOf],
    //!                     emit a FIRED line (shape below)
    //! A condition already TRUE at creation therefore fires EXACTLY ONCE
    //! on the first pass (latched first-true - the rejected
    //! crossings-only alternative would never fire it). For every goal,
    //! the goal-achieved state keyed per goal id: cond = the snapshot's
    //! GP condition on the goal's metric over the SAME values (NET_WORTH
    //! reads the snapshot's net (netWorth), ASSETS reads [trackedAssetsEur] -
    //! never a recomputation); the latch re-arms automatically when the
    //! progress drops below 1 (a goal can swing - no user edit needed),
    //! a degenerate target (<= 0) has no crossing and no latch.
    //! The FIRED lines are the ONLY part of this check that crosses the
    //! C boundary - the state, the prices and the math never do:
    //!   FIRED;PRICE;<id>;<symbol>;<ABOVE|BELOW>;<threshold>;<price>
    //!   FIRED;GOAL;<id>;<label>;<metric>;<current>;<target>
    //! ([label] is ';;'-escaped like every sheet text field; [current]
    //! is SIGNED, formatted like the snapshot's values.)
    //! [stateChangedOut] = true when ANY latch changed (a fire OR a
    //! disarm - both are persistable sheet state). Latches of goals that
    //! no longer exist are pruned (defensive: a hand-edited store) and
    //! count as a change.
    std::vector<std::string> alertCheck(
            double trackedAssetsEur,
            const std::function<bool(const std::string &, double &)> &currentPrice,
            const std::tm &asOf, bool &stateChangedOut);

    //!
    //! The line-serde (the house string-line contract, core-owned):
    //!   L;<id>;<label>;<principalEur>;<annualRatePct>;<start>;<end|->;<payment|->
    //! optionally followed by the core-computed trailer
    //!   ;bal;<balanceEur>
    //! (recomputed on emit, ignored on set, so a list line round-trips
    //! through set as-is). Fields:
    //!   id      - non-empty, ASCII [A-Za-z0-9-], max 64, no ';'
    //!   label   - any UTF-8 text, max 512 chars; a ';' is escaped as ';;'
    //!             (the single escape rule of the line format)
    //!   numbers - decimal values >= 0 (finite), '-' for the optional
    //!             end date / payment
    //!   dates   - YYYY-MM-DD, a real calendar day (validated)
    //! The non-financial asset line (kind "A", also active in this
    //! build; no trailer - nothing is core-computed for a static value):
    //!   A;<id>;<label>;<category>;<valueEur>;<updatedISO>;<note|->
    //!     category  - one of the six AssetCategory tokens (case-
    //!                 sensitive; anything else is rejected)
    //!     updatedISO- YYYY-MM-DDTHH:MM:SS, a real local wall-clock time
    //!     note      - escaped text, max 512 chars, "-" for none
    //! The goal line (kind "G", also active in this build; no trailer -
    //! the progress lives in the snapshot, not the line):
    //!   G;<id>;<label>;<targetEur>;<targetDate|->;<metric>
    //!     targetEur  - decimal >= 0 (finite); 0 is legal but degenerate
    //!     targetDate - YYYY-MM-DD (validated) or "-" for none
    //!     metric     - "NET_WORTH" or "ASSETS" (case-sensitive; anything
    //!                  else is rejected)
    //! The manual transaction line (kind "T", no trailer):
    //!   T;<id>;<timeISO>;<type>;<symbol>;<amount>;<eur>;<note|->
    //!     timeISO - YYYY-MM-DDTHH:MM:SS (validated)
    //!     type    - BUY SELL REWARD TRANSFER_IN TRANSFER_OUT SPEND
    //!     symbol  - crypto: 1..16 ASCII letters/digits; SPEND: the
    //!               merchant, escaped text, max 512
    //!     amount  - decimal > 0 (SPEND: >= 0, ignored)
    //!     eur     - decimal >= 0 (SPEND: > 0)
    //!     note    - escaped text, max 512, "-" for none
    //! The category override line (kind "CM"):
    //!   CM;<id>;<merchant>;<category>   (merchant escaped, max 512;
    //!   category one of the Spending tokens)
    //! The merchant merge line (kind "MA"):
    //!   MA;<id>;<fromMerchant>;<toMerchant>   (both escaped, max 512, keys
    //!   differ; a merge of two keys already in one group is rejected)
    //! The budget line (kind "BG"):
    //!   BG;<id>;<category>;<limitEur>   (limit decimal > 0)
    //! The watchlist line (kind "W"):
    //!   W;<id>;<symbol>;<added YYYY-MM-DD>
    //! The KIND PREFIX selects the collection; this build activates
    //! "L", "A", "G", "AL", "S", "T", "CM", "MA", "BG", "W", "DD", "QW", "TO", "TP", "GI", "FS" and "MP" (a mapping
    //! profile, MappedCsv::toLine) ("BX" is core-owned). setLine is a validator-fronted UPSERT BY id: a
    //! rejected line (bad shape/text/number/date/category, or a kind this
    //! build does not activate) leaves the sheet completely untouched and
    //! returns false.
    bool setLine(const std::string &line);

    //! Delete the entry [kindId] = kind prefix + id (as entered in the
    //! line, e.g. "L<uuid>" or "A<uuid>"). false when the kind or the
    //! entry is unknown.
    bool deleteEntry(const std::string &kindId);

    //! The current entry lines of [kind] ("L", "A" and "G" now; other
    //! kinds resolve to the empty list until their phase activates
    //! them), in stored order, the trailing ;bal; value computed at
    //! [asOf] (assets and goals carry no trailer).
    std::vector<std::string> listLines(const std::string &kind, const std::tm &asOf) const;

    //! The full save-section text: every collection, one line per entry,
    //! '\n'-joined, the same shape as listLines (all kinds, so a later
    //! phase adds entries WITHOUT a format change). Empty sheet = "".
    //! [withSheetValues] = false leaves the derived SV records out (the own
    //! export, and the "does the sheet hold entries" checks).
    std::string serialize(const std::tm &asOf, bool withSheetValues = true) const;

    //! Parse the save-section text (inverse of serialize; lines are
    //! dispatched by kind prefix, order-independent). Returns the number
   //! of REJECTED lines (logged in the cpp; the good lines load). The
    //! parse replaces the previous content.
    size_t parse(const std::string &text);

    //! The line of one entry (same shape as listLines uses).
    static std::string lineOf(const Liability &l, const std::tm &asOf);

    //! Serialize one entry WITHOUT the balance trailer (the set form).
    static std::string lineOf(const Liability &l);

    //! The line of one asset (no trailer possible - nothing is
    //! core-computed).
    static std::string lineOf(const Asset &a);

    //! The line of one goal (no trailer - the progress is core-computed
    //! in the snapshot, not the line).
    static std::string lineOf(const Goal &g);

    //! The line of one manual transaction.
    static std::string lineOf(const ManualTx &t);

private:
    //! net = tracked + nonFinancial - liabilities at [asOf]: the
    //! ONE net-worth formula the snapshot and the goal pass share.
    double netWorth(double trackedAssetsEur, const std::tm &asOf) const;
    //! The current liability as a line (the public single-entry form).
    static std::string liabilityLine(const Liability &l);
    //! The current asset as a line (the single-entry form).
    static std::string assetLine(const Asset &a);
    //! Parse + validate one liability (the single source of truth; shared
    //! by setLine and parse). false on a bad line, out untouched
    //! semantics.
    static bool parseLiabilityLine(const std::string &line, std::string &outId,
                                   Liability &out);
    //! Parse + validate one asset (same contract for the "A" kind).
    static bool parseAssetLine(const std::string &line, std::string &outId,
                               Asset &out);
    //! Parse + validate one goal (same contract for the "G" kind).
    static bool parseGoalLine(const std::string &line, std::string &outId,
                              Goal &out);
    //! The current goal as a line (the single-entry form).
    static std::string goalLine(const Goal &g);
    //! The current alert as a line (the single-entry form).
    static std::string alertLine(const PriceAlert &a);
    //! Parse + validate one alert (the single source of truth; shared by
    //! setLine and parse). false on a bad line.
    static bool parseAlertLine(const std::string &line, std::string &outId,
                               PriceAlert &out);
    //! Parse + validate one category override / budget / budget latch.
    static bool parseOverrideLine(const std::string &line, std::string &outId,
                                  CategoryOverride &out);
    static bool parseBudgetLine(const std::string &line, std::string &outId, Budget &out);
    static bool parseWatchLine(const std::string &line, std::string &outId, WatchItem &out);
    //! "DD;<id>;<year>;<isin>;<eur>" - year 1900..2100, a well-formed ISIN, eur >= 0.
    static bool parseDeemedLine(const std::string &line, std::string &outId, DeemedDistribution &out);
    static bool parseBudgetLatchLine(const std::string &line, std::string &outKey, int &outLevel);
    static std::string overrideLine(const CategoryOverride &o);
    //! Parse + validate one merchant merge (shape, texts, distinct keys).
    static bool parseAliasLine(const std::string &line, std::string &outId, MerchantAlias &out);
    static std::string aliasLine(const MerchantAlias &a);
    //! A well-formed merge line whose two texts share one merchant key.
    static bool aliasOfOneKey(const std::string &line);
    //! [aliases]' merchant key -> group key map; false when a merge links
    //! two keys that are already one group (the map is filled either way).
    static bool resolveAliases(const std::vector<MerchantAlias> &aliases,
                               std::map<std::string, std::string> &out);
    static std::string budgetLine(const Budget &b);
    static std::string watchLine(const WatchItem &w);
    static std::string deemedLine(const DeemedDistribution &d);
    //! "QW;<id>;<year>;<eur>" - year 1900..2100, eur >= 0.
    static bool parseForeignTaxLine(const std::string &line, std::string &outId, ForeignTax &out);
    static std::string foreignTaxLine(const ForeignTax &t);
    //! "TP;<id>;<PX|FX>;<symbol>;<YYYY-MM-DD>;<eur>" - a ticker symbol, eur > 0.
    static bool parseTaxPriceLine(const std::string &line, std::string &outId, TaxPrice &out);
    static std::string taxPriceLine(const TaxPrice &t);
    //! "GI;<id>;<coin>;<YYYY-MM-DD HH:MM>;<amount>;<GIFT|INCOME>;<basisEur|->;<YYYY-MM-DD|->" -
    //! amount > 0; basis >= 0 and the day only on a GIFT, both or neither.
    static bool parseReceivedLine(const std::string &line, std::string &outId, ReceivedMark &out);
    static std::string receivedLine(const ReceivedMark &r);
    //! "TO;<id>;<year>" - year 1900..2100.
    static bool parseTaxOptionLine(const std::string &line, std::string &outId, TaxOption &out);
    static std::string taxOptionLine(const TaxOption &t);
    //! "FS;<id>;<isin>;<COUNTRY|REGION|SECTOR>;<key>=<pct>|<key>=<pct>..." -
    //! keys without '=' / '|', percents > 0, at most 100 in sum.
    static bool parseFundSplitLine(const std::string &line, std::string &outId, FundSplit &out);
    static std::string fundSplitLine(const FundSplit &s);
    //! Parse + validate one manual transaction (the "T" kind).
    static bool parseManualLine(const std::string &line, std::string &outId,
                                ManualTx &out);
    //! The goal latch as a line (emitted ONLY while latched):
    //! "GA;<goalId>;1;<firedISO>".
    static std::string goalLatchLine(const std::string &goalId,
                                     const std::string &firedIso);
    //! Parse + validate one goal latch line (core-owned state; see
    //! goalLatchLine for the shape). false on a bad line.
    static bool parseGoalLatchLine(const std::string &line, std::string &outGoalId,
                                   std::string &outFiredIso);

    std::vector<Liability> liabilities_;
    std::vector<Asset> assets_;
    std::vector<Goal> goals_;
    std::vector<PriceAlert> priceAlerts_;
    std::map<std::string, GoalLatch> goalLatches_;
    std::vector<ManualTx> manualTxs_;
    std::vector<CategoryOverride> overrides_;
    std::vector<MerchantAlias> aliases_;
    std::vector<Budget> budgets_;
    std::vector<WatchItem> watchlist_;
    std::vector<DeemedDistribution> deemed_;
    std::vector<ForeignTax> foreignTax_;
    std::vector<TaxOption> taxOptions_;
    std::vector<TaxPrice> taxPrices_;
    std::vector<ReceivedMark> receivedMarks_;
    std::vector<FundSplit> fundSplits_;
    //! The user's mapping profiles (kind "MP"), stored as their normalized
    //! lines (MappedCsv::toLine), id -> line in stored order.
    std::vector<std::pair<std::string, std::string>> mappedProfiles_;
    FireSettings fire_;
    bool fireSet_ = false;
    std::map<std::string, int> budgetLatches_;
    std::map<std::string, double> sheetValues_;
};

// The line-format text helpers (the single escape rule, both directions).
namespace SheetSerde {

//! Escape a text field for the line format (';' -> ';;').
std::string escapeField(const std::string &s);

//! Split one line on its UNESCAPED field separators. A lone ';' ends the
//! field, a ';;' is a literal ';' inside it - the inverse of escaping.
std::vector<std::string> splitLine(const std::string &line);

//! Strict decimal parse: the WHOLE token must be a finite number.
bool parseDecimal(const std::string &s, double &out);

//! Strict wall-clock date parse (YYYY-MM-DD, real calendar day).
bool parseDate(const std::string &s, int &year, int &month, int &day);

//! Format wall-clock date (the inverse of parseDate).
std::string formatDate(int year, int month, int day);

//! Format a non-negative decimal for the line (10 significant digits -
//! exact for any user-entered money/rate value, re-parses to the same
//! double).
std::string formatDecimal(double v);

//! Format a SIGNED decimal for the line (same 10-significant-digit form,
//! no negative clamp - the net-worth values may legitimately be negative
//! (the tracked value and the net); non-finite input still formats as
//! "0").
std::string formatDecimalSigned(double v);

//! Strict wall-clock timestamp parse (YYYY-MM-DDTHH:MM:SS, a real
//! calendar day and clock time - the asset "updated" field).
bool parseTimestamp(const std::string &s, int &year, int &month, int &day,
                    int &hour, int &minute, int &second);

//! Format the inverse of parseTimestamp.
std::string formatTimestamp(int year, int month, int day, int hour,
                            int minute, int second);

//! Today as a wall-clock tm (the asOf the callers pass for "now").
std::tm todayWallClock();

} // namespace SheetSerde

#endif //NF_TX_CORE_BALANCESHEET_H
