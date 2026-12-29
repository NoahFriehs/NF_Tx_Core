
#ifndef NF_TX_CORE_DATAHOLDER_H
#define NF_TX_CORE_DATAHOLDER_H


#include <mutex>
#include <stdexcept>
#include <utility>
#include <memory>
#include <functional>
#include "Bank.h"
#include "BalanceSheet.h"
#include "FlowAnalysis.h"
#include "ParseBudget.h"
#include "Spending.h"
#include "TransactionManager.h"
#include "TransactionParser.h"
#include "RowSource.h"

//! One core: the live TransactionManager plus the user-owned sheet.
//! The app runs exactly one per process - the C surface (JNI, the
//! tester's dlsym) reaches it through getInstance(). Further instances
//! are independent cores (the tests use them for isolation). State that
//! stays per process and is shared by every instance: the wallet id
//! counter (Wallet::walletIdCounter), the FX rate table
//! (TransactionParser::setFxRates) and FileLog.
class DataHolder {

public:
    static DataHolder &getInstance() {
        static DataHolder instance;
        return instance;
    }

    DataHolder() = default;

    // Delete copy constructor and assignment operation to ensure uniqueness
    DataHolder(DataHolder const &) = delete;

    DataHolder &operator=(DataHolder const &) = delete;

    // Destructor to properly clean up resources
    ~DataHolder() {
        std::lock_guard<std::mutex> lock(mutexData);
        transactionManager.reset();
    }

    //! Set the TransactionManager (the previous instance is freed automatically)
    void setTransactionManager(std::unique_ptr<TransactionManager> tm) {
        std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
        if (!tm) throw std::invalid_argument("Null pointer to TransactionManager");
        if (transactionManager) tm->keepStateOf(*transactionManager);
        transactionManager = std::move(tm);
        initialized_ = transactionManager->isReady();
    }

    //! Get the TransactionManager (pointer owned by the DataHolder)
    TransactionManager *getTransactionManager() {
        std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
        if (!transactionManager) throw std::runtime_error("TransactionManager not initialized");
        transactionManager->checkTransactionManagerState();
        return transactionManager.get();
    }


    //! Check if the TransactionManager is initialized
    bool isInitialized() {
        std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
        return initialized_;
    }

    //! Back to the never-initialized state of a fresh process: no
    //! manager, empty sheet, no FX rates, no parse budget or cut on the
    //! calling thread. Lets a test of the C surface start cold whatever
    //! ran before it. The wallet id counter stays: it is forward-only, so
    //! ids are never re-used (a test must not pin absolute wallet ids).
    void resetForTests() {
        std::lock_guard<std::mutex> lock(mutexData);
        transactionManager.reset();
        sheet_ = BalanceSheet();
        initialized_ = false;
        TransactionParser::setFxRates({});
        ParseBudget::setMs(1);   // a fresh unit clears the cut state
        ParseBudget::setMs(0);   // and the release disarms the deadline
    }

    //! Save the data to a directory (created if it does not exist yet).
    //! Returns the result of the underlying TransactionManager::saveData.
    //! The user-owned sheet section is injected from the holder before the
    //! write (see the sheet block below).
    bool saveData(const std::string &dirPath);

    //! Load the data from a directory; the sheet section of the store is
    //! read back into the holder (pre-v5 stores load an empty sheet).
    //! false = no usable rows (see TransactionManager::loadData).
    bool loadData(const std::string &dirPath);

    //! Check if the data is saved in the given directory
    bool checkSavedData(const std::string &dirPath) {
        std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
        if (!transactionManager) throw std::runtime_error("TransactionManager not initialized");
        return transactionManager->checkSavedData(dirPath);
    }

    // -------------------------------------------------------------------
    // The user-owned balance sheet (liabilities; the serde section is
    // generic, the other collections join in later). The sheet lives HERE,
    // in the process-lifetime holder - NOT in the TransactionManager - so
    // every TM swap the app's init/restore sequence performs leaves it
    // untouched. It round-trips through the core's save as the additive
    // v5 section (the manager is the transport); a sheet mutation
    // triggers the core's own (atomic) save when a save dir is known.
    // -------------------------------------------------------------------

    //! Upsert one sheet entry from its serde line (validate + store +
    //! auto-save). false = the line was rejected (the sheet is untouched)
    //! or there is no live core. A failed auto-save does NOT fail the
    //! call (the entry is in memory; the next app save persists it).
    bool sheetSet(const std::string &line);

    //! Delete the sheet entry [kindId] (kind prefix + id, e.g. "L<uuid>").
    //! false when the entry is unknown or there is no live core.
    bool sheetDelete(const std::string &kindId);

    //! Empties the whole sheet (the delete-all-data wipe): the import
    //! state's reset keeps the sheet, so the wipe clears it here. No
    //! auto-save - the wipe deletes the save files next.
    void sheetClear();

    //! The current sheet entry lines of [kind] ("L"), the balance of each
    //! computed at today. Empty when no live core.
    std::vector<std::string> sheetList(const std::string &kind);

    //! The net-worth snapshot line(s) (see BalanceSheet::snapshot for the
    //! NW line contract): the sheet state at today + the core's own
    //! current EUR wallet value INCL. the internal EUR cash buffer, as
    //! computed on the live manager's priced state (the buffer-inclusion
    //! semantic is core-pinned HERE - every consumer of the snapshot gets
    //! the same figure). Empty when no live core (the sheet has no wallet
    //! values of its own).
    std::vector<std::string> sheetSnapshot();

    //! The full CSV export file of the core state as ONE string (see
    //! ExportCsv.h for the byte contract): the transaction table of
    //! every wallet + the balance-sheet section at one instant. EMPTY
    //! when no live core (the not-ready window: the caller reports the
    //! note, never writes a placeholder file).
    std::string exportCsv();

    //! The core's alert pass (the latched crossing automaton,
    //! core-owned) - see BalanceSheet::alertCheck for the state machine:
    //! evaluates the sheet's price alerts against the live manager's
    //! current prices (the same hierarchy the valuation uses; a symbol
    //! no longer held has no price and is skipped) and the goal-achieved
    //! state against the snapshot's GP condition (the same tracked
    //! figure sheetSnapshot injects). Returns the FIRED lines for the
    //! caller to deliver (the app renders notifications, the core owns
    //! the state, the thresholds and the math); when ANY latch flipped
    //! (fire or disarm) the core persists the sheet in its own (atomic)
    //! save - the worker cadence. EMPTY when no live core or nothing
    //! fired.
    std::vector<std::string> alertCheck();

    //! Mirrors the sheet's manual transactions into the live ledger:
    //! every row tagged "manual:" is removed (its wallet deltas undone),
    //! the current manual entries are appended as ordinary rows (crypto
    //! through the CDC wallet path, SPEND through the card path) and the
    //! balances are recomputed. Idempotent - called after every entry that
    //! replaces or extends the ledger (import, append, load, restore) and
    //! after a manual entry changes. A manager with no data yet is built
    //! from the manual rows alone (a manual-only user).
    //! [line] as an edit made at [changedMs]; 0 = not known (an entry of another device from before the times).
    bool sheetPut(const std::string &line, int64_t changedMs);
    //! BalanceSheet::noteUnwanted, stored at once.
    bool sheetUnwanted(const std::string &kind, const std::string &key, int64_t ms);
    void syncManual();

    //! The user's depot names (BalanceSheet::depotNameMap).
    std::map<std::string, std::string> depotNames();

    //! Remembers the user's accounts at [depot] a file named (BalanceSheet::getFoundAccounts).
    void noteAccounts(const std::string &depot, const std::vector<std::string> &accounts);

    //! [syncManual] only when the ledger's manual rows no longer match the
    //! sheet's entries (a restore replaced the ledger). The valuation entry
    //! point runs on every post: an unconditional re-mirror renumbers the
    //! manual rows each time, and a screen holding a row's id loses it.
    //! Entry edits keep calling [syncManual] (same ids, new content).
    void syncManualIfStale();

    //! Records today's sheet value (BalanceSheet::recordSheetValue) and
    //! saves when it changed - at most once a day plus after sheet edits.
    void recordSheetValue();

    //! Loads [text] (an export's balance-sheet section) into the sheet when
    //! the sheet is empty. A sheet that already holds entries wins: a
    //! fast-start re-parse of the restore file must not undo the user's
    //! edits since the restore.
    void restoreSheetSection(const std::string &text);

    //! The computed read views over the live core, one query string in,
    //! lines out (empty for an unknown query or no live core):
    //!   "CATEGORIES"           -> the category tokens, display order
    //!   "MONTHS"               -> "YYYY-MM" with card spending, newest first
    //!   "MERGES"               -> "MRG;<id>;<from>;<group>" per merchant merge: the
    //!                             merged text and its group's name as MERCHANTS
    //!                             shows it (both ';;'-escaped)
    //!   "SPEND;YYYY-MM|ALL"    -> Spending::byCategory lines
    //!   "SPLITCHECK"           -> TransactionManager::getUnclearSplits lines
    //!   "SWAPIN"               -> TransactionManager::getSwappedIn lines (the base of a sold-out coin's percent)
    //!   "SPENDDAYS"            -> Spending::daily lines (the chart's spending line)
    //!   "MERCHANTS;YYYY-MM|ALL"-> Spending::merchants lines
    //!   "MERCHANTROWS;<merchant>" -> Spending::merchantRows lines (the text of a
    //!                             merchants line, ';;'-escaped)
    //!   "RECURRING"            -> Spending::recurring lines (as of today)
    //!   "BUDGETS;YYYY-MM"      -> "BUD;<id>;<category>;<limit>;<spent>;<percent>;<bank part of spent>"
    //!   "HISTORY;<category>|ALL" -> Spending::history lines, then
    //!                             "LIM;<limit>" when the category has a budget
    //!   "WRAPUP;YYYY-MM"       -> the month in one go:
    //!       "WSP;<spent>;<payments>;<spentPreviousMonth>" (card spending),
    //!       the month's CAT lines, its BUD lines,
    //!       "WCR;<invested>;<rewardsEur>;<rewards>" (crypto: purchase money,
    //!       rewards at today's price), "WUNP;<currency>" per coin whose
    //!       rewards have no price (counted, not in the EUR), "WMV;<currency>;<balanceChange>" per
    //!       coin that moved, "WSKIP;<currency>" per wallet with rows in the
    //!       month but no ledger (left out of WCR / WMV)
    //!   "TAXNEEDS"             -> Tax::needs (the prices the overview needs)
    //!   "TAX;<prices>"         -> Tax::compute (prices '|'-joined)
    //!   "FIRE;<series>"        -> Fire::compute over the sheet's settings, the
    //!                             investable net worth and the card spending
    //!                             (series = the returns "R;..." lines '|'-joined)
    //!   "FXSET;<lines>"        -> TransactionParser::setFxRates ('|'-joined
    //!                             "CUR;YYYY-MM-DD;eurPerUnit", the whole
    //!                             table), "<taken>"; needs no live core
    //!   "FXNEEDS"              -> "<CUR>;<rows>" per native currency whose
    //!                             CDC rows are still unconverted (no rate)
    //! The overrides of the sheet apply to every view.
    std::vector<std::string> query(const std::string &q);

private:
    //! The views of query(), one function per verb (DataHolderQueries.cpp).
    struct Queries;

    //! The bank anchors of the sheet in the Bank module's shape.
    std::vector<Bank::Anchor> bankAnchorsLocked() const;
    //! The depots' names without the joins between depots that have an entry each: every entry keeps its amount,
    //! and every payment and trade moves one of them.
    std::map<std::string, std::string> cashNamesLocked() const;
    //! One "depot:" balance entry with what moved its cash; [booked] = a file books that cash already.
    Bank::DepotCash depotCashLocked(const BankBalance &entry, bool &booked) const;
    //! The entered depot balances the net worth counts: no file books that cash, and rows name the depot.
    std::vector<Bank::DepotCash> countedDepotCashLocked() const;
    //! The net-worth "tracked assets": the wallets incl. the EUR buffer +
    //! the bank accounts' balances. Caller holds mutexData.
    double trackedAssetsLocked();

    //! The cash-flow pass's input: both ledgers, the taught rulings, the own
    //! accounts of the sheet plus [ownIbans] ('|'-joined).
    Flow::Input flowInputLocked(const std::string &ownIbans) const;
    //! The rows of every spending view: the card payments plus the bank's
    //! classified spend (Flow::spendRows), the user's merges applied over both.
    std::vector<SpendRow> spendRowsLocked() const;
    std::vector<std::string> wrapUpLocked(
            const std::vector<SpendRow> &rows, const std::map<std::string, SpendCategory> &overrides,
            int year, int month, const std::function<void(std::vector<std::string> &)> &budgetLines);

public:

    //! The ledger rows of one manual entry (crypto bucket or card
    //! bucket, see syncManual); public for the tests.
    static BaseTransaction manualRow(const ManualTx &t);

    //! The transaction-hash prefix that tags a manual row.
    static constexpr const char *kManualHashPrefix = RowHash::kManual;

    //! The sheet state (read path of the save plumbing + the tests).
    const BalanceSheet &getSheet() {
        std::lock_guard<std::mutex> lock(mutexData);
        return sheet_;
    }

private:
    // The auto-save of a sheet mutation (the caller holds mutexData).
    void sheetAutoSave() const;

    // syncManual with mutexData already held.
    void syncManualLocked();

    // The budget part of the alert pass (mutexData held): fires
    // "FIRED;BUDGET;<id>;<category>;<80|100>;<spent>;<limit>" once per
    // budget, month and level (only the highest new level of a pass);
    // [changed] = a latch was set or pruned.
    std::vector<std::string> budgetCheckLocked(const std::tm &today, bool &changed);
    //! "FIRED;RAISE;<creditor>;<mandate>;<partner>;<prevEur>;<lastEur>;<lastDay>"
    //! per raised mandate whose raised payment is recent and not notified yet.
    std::vector<std::string> raiseCheckLocked(const std::tm &today, bool &changed);

    bool initialized_ = false;
    mutable std::mutex mutexData; // mutable allows locking in const functions

    std::unique_ptr<TransactionManager> transactionManager;
    BalanceSheet sheet_;

};


#endif //NF_TX_CORE_DATAHOLDER_H
