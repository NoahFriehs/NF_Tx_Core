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

#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "BalanceSheetTypes.h"
#include "Fire.h"
#include "SheetSerde.h"
#include "Spending.h"

class BalanceSheet {
public:
    //! The liability collection (active; input order, which the line list
    //! keeps).
    const std::vector<Liability> &getLiabilities() const { return liabilities_; }

    //! The non-financial asset collection (active; input order).
    const std::vector<Asset> &getAssets() const { return assets_; }

    //! The goal collection (active; input order).
    const std::vector<Goal> &getGoals() const { return goals_; }

    //! The price alert collection (active; input order).
    const std::vector<PriceAlert> &getPriceAlerts() const { return priceAlerts_; }

    //! The manual transaction collection (active; input order).
    const std::vector<ManualTx> &getManualTxs() const { return manualTxs_; }

    //! The category overrides as the merchant key -> category map the
    //! spending views take (a later entry for the same key - or the same
    //! merged group, under its group key - wins).
    std::map<std::string, SpendCategory> overrideMap() const;
    //! The ids of the category entries that file [merchant]'s group (any of its names).
    std::vector<std::string> overrideIdsOf(const std::string &merchant) const;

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
    const std::vector<TaxAssetKind> &getTaxAssetKinds() const { return taxAssetKinds_; }
    const std::vector<TaxPrice> &getTaxPrices() const { return taxPrices_; }
    const std::vector<BankBalance> &getBankBalances() const { return bankBalances_; }
    //! The account of a renamed import profile keeps its known balance.
    void renameBankAccount(const std::string &from, const std::string &to);
    const std::vector<FlowMark> &getFlowMarks() const { return flowMarks_; }
    const std::vector<OwnAccount> &getOwnAccounts() const { return ownAccounts_; }
    //! Depot key -> the user's name for it.
    std::map<std::string, std::string> depotNameMap() const;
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

    //! The core-owned subscription-raise latches: creditor + mandate -> the
    //! day ("YYYY-MM-DD") of the raised payment already notified. Never
    //! user-editable (setLine rejects "RX"); persisted as
    //! "RX;<creditor>;<mandate>;<day>", kept out of the own export (a
    //! restore re-notifies at most the raises of the last weeks).
    std::string raiseLatch(const std::string &creditor, const std::string &mandate) const;
    void setRaiseLatch(const std::string &creditor, const std::string &mandate, const std::string &day);

    //! The user's accounts the imported files name: an IBAN or the digits it
    //! ends with -> the depot. Core-owned (setLine rejects "XA"), persisted as
    //! "XA;<account>;<depot>"; an "OA" entry of the user wins over it.
    const std::map<std::string, std::string> &getFoundAccounts() const { return foundAccounts_; }
    //! True when [account] was not known yet.
    bool addFoundAccount(const std::string &account, const std::string &depot);
    void clearFoundAccounts() { foundAccounts_.clear(); }

    //! The core-owned goal-achieved latches (goal id -> latch). A latch
    //! EXISTS only while its goal is latched as reached (the fired state
    //! is the only non-default state; it re-arms automatically when the
    //! progress drops below 1). Core-managed (never user-editable -
    //! setLine rejects the "GA" kind).
    const std::map<std::string, GoalLatch> &getGoalLatches() const { return goalLatches_; }

    //! When the user last changed an entry: "<kind>;<id>" -> epoch ms. Two
    //! devices that edited one entry are told apart by it. Core-owned (kind
    //! "CT", setLine rejects it), out of the own export; none = changed
    //! before the core kept it.
    int64_t changedAt(const std::string &line) const;

    //! "MK;CM;<id>;<key>" and "MK;MA;<id>;<key>;<key>": the merchant keys (Spending::merchantKey)
    //! the entries are matched by here, for a reader who compares two sheets. Never stored.
    std::vector<std::string> merchantKeyLines() const;
    //! An entry the user deleted here, or did not take from another device: its kind, a [key] the asker
    //! makes (opaque here) and when. The later of two times stays. Core-owned like the times (kind "NW"),
    //! out of the own export. false = no kind, key or time.
    bool noteUnwanted(const std::string &kind, const std::string &key, int64_t ms);
    //! [ms] 0 = not known.
    void setChangedAt(const std::string &line, int64_t ms);
    //! The stored line [line] would replace by its id, "" = none.
    std::string storedLine(const std::string &line, const std::tm &asOf) const;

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
    //! the records older than kSheetValueDays but the last of each month.
    //! true = the stored state changed.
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
    //! count as a change. [assetsComplete] = false: a held position has no
    //! price, so [trackedAssetsEur] is a lower bound - a goal it reaches
    //! still fires, one it misses keeps its latch.
    std::vector<std::string> alertCheck(
            double trackedAssetsEur,
            const std::function<bool(const std::string &, double &)> &currentPrice,
            const std::tm &asOf, bool &stateChangedOut, bool assetsComplete = true);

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
    //! The depot name line (kind "DP"):
    //!   DP;<id>;<depot key>;<name>   (both escaped labels; one name per depot)
    //! The watchlist line (kind "W"):
    //!   W;<id>;<symbol>;<added YYYY-MM-DD>[;<COIN|STOCK>;<name>]   (without the two: an older line, the kind is guessed)
    //! The KIND PREFIX selects the collection; this build activates
    //! "L", "A", "G", "AL", "S", "T", "CM", "MA", "BG", "W", "DD", "QW", "TO", "AK", "TP", "GI", "FS", "BK", "FL", "OA", "DP" and "MP" (a mapping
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
    //! "BK;<id>;<account>;<YYYY-MM-DD>;<eur>" - a label, a signed finite eur.
    static bool parseBankBalanceLine(const std::string &line, std::string &outId, BankBalance &out);
    static std::string bankBalanceLine(const BankBalance &b);
    //! "FL;<id>;<bankKey>;<otherKey|->;<KIND|NONE>" - labels for the keys, a
    //! Flow::Kind token or NONE (a rejection takes no other key).
    static bool parseFlowMarkLine(const std::string &line, std::string &outId, FlowMark &out);
    static std::string flowMarkLine(const FlowMark &m);
    //! "OA;<id>;<IBAN>;<label|->" - an IBAN of 15-34 letters and digits
    //! (two letters first; spaces dropped, upper-cased).
    static bool parseOwnAccountLine(const std::string &line, std::string &outId, OwnAccount &out);
    static std::string ownAccountLine(const OwnAccount &a);
    static bool parseDepotNameLine(const std::string &line, std::string &outId, DepotName &out);
    static std::string depotNameLine(const DepotName &n);
    //! "GI;<id>;<coin>;<YYYY-MM-DD HH:MM>;<amount>;<GIFT|INCOME>;<basisEur|->;<YYYY-MM-DD|->" -
    //! amount > 0; basis >= 0 and the day only on a GIFT, both or neither.
    static bool parseReceivedLine(const std::string &line, std::string &outId, ReceivedMark &out);
    static std::string receivedLine(const ReceivedMark &r);
    //! "TO;<id>;<year>[;NEUFIRST]" - year 1900..2100; no kind = the 2022
    //! option, NEUFIRST = the year's sales take Neu before Alt.
    static bool parseTaxOptionLine(const std::string &line, std::string &outId, TaxOption &out);
    static std::string taxOptionLine(const TaxOption &t);
    static bool parseTaxAssetKindLine(const std::string &line, std::string &outId, TaxAssetKind &out);
    static std::string taxAssetKindLine(const TaxAssetKind &k);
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
    //! One stored line into this (fresh) sheet; false = rejected. Kinds the
    //! next save drops on purpose (a retired or redundant line) count as read.
    bool loadLine(const std::string &line);

    std::vector<Liability> liabilities_;
    std::vector<Asset> assets_;
    std::vector<Goal> goals_;
    std::vector<PriceAlert> priceAlerts_;
    std::map<std::string, GoalLatch> goalLatches_;
    std::vector<ManualTx> manualTxs_;
    std::map<std::string, int64_t> changedAt_;
    std::map<std::string, int64_t> unwanted_;   // "<kind>;<key>" -> epoch ms
    std::vector<CategoryOverride> overrides_;
    std::vector<MerchantAlias> aliases_;
    std::vector<Budget> budgets_;
    std::vector<WatchItem> watchlist_;
    std::vector<DeemedDistribution> deemed_;
    std::vector<ForeignTax> foreignTax_;
    std::vector<TaxOption> taxOptions_;
    std::vector<TaxAssetKind> taxAssetKinds_;
    std::vector<TaxPrice> taxPrices_;
    std::vector<BankBalance> bankBalances_;
    std::vector<FlowMark> flowMarks_;
    std::vector<OwnAccount> ownAccounts_;
    std::vector<DepotName> depotNames_;
    std::vector<std::string> laterLines_;   // of kinds only a later build knows
    std::vector<ReceivedMark> receivedMarks_;
    std::vector<FundSplit> fundSplits_;
    //! The user's mapping profiles (kind "MP"), stored as their normalized
    //! lines (MappedCsv::toLine), id -> line in stored order.
    std::vector<std::pair<std::string, std::string>> mappedProfiles_;
    FireSettings fire_;
    bool fireSet_ = false;
    std::map<std::string, int> budgetLatches_;
    void dropBudgetLatches(const std::string &budgetId);
    std::map<std::pair<std::string, std::string>, std::string> raiseLatches_;
    std::map<std::string, double> sheetValues_;
    std::map<std::string, std::string> foundAccounts_;
};

#endif //NF_TX_CORE_BALANCESHEET_H
