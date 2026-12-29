
#ifndef NF_TX_CORE_TRANSACTIONMANAGER_H
#define NF_TX_CORE_TRANSACTIONMANAGER_H

#include <atomic>
#include <functional>
#include <vector>
#include <map>
#include <mutex>
#include <set>
#include "Transaction/BaseTransaction.h"
#include "Wallet/Wallet.h"
#include "Wallet/WalletBalance.h"
#include "Price/AssetValue.h"
#include "Enums.h"
#include "MappedCsv.h"
#include "TradeRepublic.h"
#include "Transaction/Bitpanda.h"

namespace TrStatement { struct Row; }

class TransactionManager {
public:
    //! Exact-tuple identity of a ledger row (the multi-file append
    //! contract). The tuple lives per bucket (the mode is implicit), and
    //! the key sets are bookkeeping over the rows the manager holds -
    //! rebuilt on every parse/append/restore, cleared by clearAll.
    //! In-memory only: no stored format is affected.
    struct AppendKey {
        //! date parts folded into one comparable field (ymdhms)
        long long time{};
        std::string description;
        long double amount{};
        std::string currency;
        //! the transaction id of a synced chain row: two own addresses paid
        //! the same in one block are two rows
        std::string reference;

        bool operator<(const AppendKey &o) const {
            if (time != o.time) return time < o.time;
            if (description != o.description) return description < o.description;
            // NaNs are normalized to 0 in appendKeyOf, so the strict
            // weak ordering is total.
            if (amount != o.amount) return amount < o.amount;
            if (currency != o.currency) return currency < o.currency;
            return reference < o.reference;
        }
    };

    TransactionManager();

    explicit TransactionManager(std::vector<BaseTransaction> &transactions);

    ~TransactionManager();

    //! Set the transactions (REPLACE of the bucket for [mode]; the
    //! append-tuple bookkeeping of that bucket is rebuilt from [transactions_])
    void setTransactions(std::vector<BaseTransaction> &transactions_, Mode mode);

    //! Appends [txs] (already parsed in [mode]) to the live manager:
    //! rows whose exact tuple (date, description, amount, currency) is
    //! already present in the bucket are SKIPPED and counted
    //! (getDuplicateSkips) instead of double-accounting an overlapping
    //! selection - exact only, never fuzzy. The mode is implicit in the
    //! bucket (crypto/card), so rows can never collide across buckets.
    //! Only the NEW rows are assigned to their wallets (re-running the
    //! full processTransactions() would add the existing rows' ledger
    //! deltas a second time). Returns the number of rows actually added.
    //! [dedup] = false skips the exact-tuple filter (rows the caller owns
    //! by id, which may legitimately repeat a tuple - the manual rows).
    size_t appendTransactions(std::vector<BaseTransaction> &txs, Mode mode, bool dedup = true);

    //! Removes every row whose transaction hash starts with [prefix] from
    //! both buckets and from every wallet, undoing each wallet's recorded
    //! ledger delta; empty wallets and currencies no row uses any more go
    //! too. The wallet balances are NOT recomputed (the caller does,
    //! after it is done mutating). Returns the number of bucket rows
    //! removed.
    size_t removeTransactionsByHashPrefix(const std::string &prefix);

    //! Exact-tuple bookkeeping of one row (internal: the mutating paths
    //! call it while holding the mutex; read-only access is safe)
    //! [exportPrecision]: the precision of the app's own export (no
    //! seconds, 10 significant digits) - a manager restored from one
    //! compares appended rows at that precision, so a file already inside
    //! the restore is recognized.
    static AppendKey appendKeyOf(const BaseTransaction &tx, bool exportPrecision = false);

    //! [text] without a trailing ISIN (" IE00B4L5Y983"): the mapped key's text.
    static std::string withoutTrailingIsin(const std::string &text);

    bool hasAppendKey(bool isCard, const BaseTransaction &tx) const;

    void registerAppendKeys(bool isCard, const std::vector<BaseTransaction> &txs);

    //! Bitpanda cash set aside for an order that ended unfilled: the row out
    //! and its return stop counting, in [fresh] and, [withBooked], among the booked rows.
    void pairSetAsideCash(std::vector<BaseTransaction> &fresh, bool withBooked);

    //! BlockPit next to an exchange export: the exchange rows BlockPit
    //! already holds (see the definition). Returns the rows dropped.
    size_t dropBlockPitOverlaps(std::vector<BaseTransaction> &fresh, bool freshIsBlockPit);

    //! A payment that Curve charged to the Crypto.com card is in both exports:
    //! the card's row goes, Curve's has the shop and the category. Returns the rows dropped.
    size_t dropCurveOverlaps(std::vector<BaseTransaction> &fresh);

    //! Booked Bitpanda gifts that all rows together show to be a split of the
    //! shares held: another file held those. [known] = what the rows booked
    //! before this import showed, [file] = the rows of its export.
    void settleGivenShares(const std::map<std::string, Bitpanda::GivenShares> &known, const std::vector<BaseTransaction> &file);

    //! The fee of a Trade Republic private-market order, booked with its cash,
    //! joins the cost of the shares it paid for when another file held them.
    void settleOrderFees();

    //! Changes a booked row of [transactions] and its copy in the wallet.
    void rebook(BaseTransaction &row, const std::function<void(TransactionStruct &)> &change);

    //! Card payments of the export booked before their shop was read take it
    //! from [rows], so that the same payment read again is known.
    void nameTrCardRows(const std::vector<TrStatement::Row> &rows);

    //! The same for rows an import booked by itself (mapped, Trade
    //! Republic): those from the id [firstNewId] on that BlockPit holds.
    //! Returns the trades and transfers dropped (a trade's cash row goes along).
    size_t dropBookedBlockPitOverlaps(int firstNewId);

    //! Rows skipped as exact-tuple duplicates by appendTransactions since
    //! the last manager create/clearAll (0 for a single-file import)
    size_t getDuplicateSkips() const { return appendedDuplicateSkips_; }

    //! Rows of the last Trade Republic statement left out because an
    //! imported transaction export covers their days.
    size_t getCoveredRows() const { return coveredRows_; }

    //! Number of CSV lines that could not be parsed (set after parsing)
    void setFailedLines(size_t n) { failedLines = n; }

    //! Builds this (fresh) manager from the app's own CSV export: v2/v3
    //! rows go straight into their named wallets with the deltas they
    //! carry (no transaction semantics re-run, so nothing is booked
    //! twice). A v3 row also carries the row itself, so the lists get each
    //! row once with all its fields (the rows no wallet books included); a
    //! v2 row is inferred from its delta. A v1 file has no ledger and
    //! restores no rows (they count as failed lines). [sheetSection]
    //! receives the file's balance-sheet lines. Returns the number of restored rows;
    //! false-y header = nothing done (the manager stays not ready).
    size_t restoreOwnExport(const std::vector<std::string> &lines, std::string &sheetSection);

    //! Books a Trade Republic statement (TrStatement::parseStatement) or
    //! transaction export (TrStatement::parseCsv) into this manager, fresh
    //! or not: every row moves the EUR cash wallet, card payments also go to
    //! the card part, a crypto trade to its coin wallet, a security trade to
    //! a wallet keyed by its ISIN. A row already booked by an earlier file is
    //! skipped. The export supersedes the statement on the days it covers:
    //! statement rows inside its date range are removed (export after
    //! statement) or skipped (statement after export). Returns the rows
    //! booked.
    size_t importTradeRepublic(const std::vector<std::string> &lines);

    //! Books a flatex trade confirmation (FlatexNote::parse) into this
    //! manager, fresh or not: the trade into a wallet keyed by its ISIN, at
    //! the total paid (a buy) or received (a sale). No cash leg - there is
    //! no account statement to balance it - so a buy counts as money put in.
    //! A note whose order an earlier file booked is skipped. Returns the
    //! rows booked (0 or 1).
    size_t importFlatex(const std::vector<std::string> &lines);

    //! Books a CSV read through a mapping profile (MappedCsv::parse) into
    //! this manager, fresh or not: the cash leg into a wallet of its
    //! currency (when the profile books cash), an asset leg into its coin /
    //! ISIN wallet, a card payment also into the card part. A row already
    //! booked by an earlier file is skipped. Returns the rows booked.
    size_t importMapped(const std::vector<std::string> &lines, const MappedCsv::Profile &profile);

    size_t getFailedLines() const { return failedLines; }

    //! Takes over which unread state file no save may replace: that is known
    //! of the save folder, not of the model an import puts in [before]'s place.
    void keepStateOf(const TransactionManager &before) { stateToKeep_ = before.stateToKeep_; }

    //! Return a snapshot of the serializable state
    TransactionManagerState getTransactionManagerState();

    //! Replace the serializable state (clears, then restores)
    void setTransactionManagerState(const TransactionManagerState &state);

    //!
    //! The user-owned balance-sheet section of the state file (the core-
    //! serialized sheet text). The manager is the TRANSPORT here: the
    //! DataHolder owns the sheet and injects its text before every save; the
    //! load path reads it back. clearAll() deliberately does NOT touch it -
    //! the sheet is user-entered data, not import state (the restore
    //! sequence init -> clearAll -> set*Data must never wipe it).
    void setBalanceSheetText(const std::string &text);

    //! The sheet section text of the last load/save (the default-constructed
    //! manager has the empty section).
    std::string getBalanceSheetText() const;

    //!
    //! The directory the last save/load ran against: the target of the
    //! core's own sheet auto-saves (a sheet mutation re-saves the store
    //! there so the user entry survives the next cold start without the
    //! app doing anything). Empty until a save or load has run.
    std::string getSaveDir() const;

    //! false = no save writes anything (the user keeps no data on the
    //! device): the one gate of every store, the sheet auto-save included.
    static void setKeepOnDisk(bool on) { keepOnDisk_ = on; }
    static bool keepOnDisk() { return keepOnDisk_; }

    //! Process the transactions
    void processTransactions();

    //! Calculate the wallet balances
    void calculateWalletBalances();

    //! Return the Currencies (internal storage, do not keep the reference
    //! across calls that modify the manager)
    const std::vector<std::string> & getCurrencies();

    //! Return if the TransactionManager is ready
    bool isReady() const;

    //! Set the prices, must be in the same order as getCurrencies().
    void setPrices(const std::vector<double> &prices);

    //! The current EUR price of [symbol] through the SAME hierarchy the
    //! valuation uses (fresh -> stale of any age -> static baseline).
    //! Returns false when [symbol] is not one of the held currencies or
    //! nothing prices it (0 is "no price", never a price): the consumer
    //! (the alert check) must not invent one.
    bool currentPrice(const std::string &symbol, double &outPrice) const {
        for (const auto &c: currencies) {
            if (c == symbol) {
                outPrice = assetValue.getPrice(symbol);
                return outPrice > 0.0;
            }
        }
        return false;
    }

    //! Return the total money spent
    double getTotalMoneySpent() const;

    //!
    //! Same accounting as getTotalMoneySpent (signed native amounts of the
    //! inner wallets), bucketed by calendar month, oldest first:
    //! "YYYY-MM;123.45" per month.
    std::vector<std::string> getMoneySpentSeries() const;

    //!
    //! Daily accounting series of the inner wallets (every fiat cash
    //! wallet EXCLUDED - the total/card scope, the same as the money-spent/asset
    //! cards via WalletsBalance::fillFromWalletBalanceMap; the scope split
    //! with the buffer-inclusive per-wallet sibling is documented there),
    //! reconstructed by replaying the per-wallet ledgers chronologically.
    //! One line per active day per series, oldest first:
    //!   "spent;YYYY-MM-DD;v"   money spent during that day (flow)
    //!   "value;YYYY-MM-DD;v"   total asset value at end of day, EUR at the
    //!                          current prices (stock)
    //!   "pl;YYYY-MM-DD;v"      value minus cumulative money spent (stock)
    //!   "bonus;YYYY-MM-DD;v"   total bonus value at end of day, EUR (stock)
    //! The last point of value/pl/bonus equals the current card total by
    //! construction (telescoping: the ledger deltas sum to the wallet state).
    std::vector<std::string> getDailySeries() const;

    //!
    //! Per-wallet daily series of the inner wallets INCLUDING the internal
    //! EUR cash buffer (the per-wallet scope: buffer-inclusive, unlike the
    //! crypto-only total/card family above - the split is deliberate so a
    //! buffer-inclusive asset basis has a daily surface), in UNPRICED
    //! token amounts: one line per (wallet, active day) in which the
    //! wallet's totals changed, oldest first:
    //!   "CURRENCY;YYYY-MM-DD;runningBalance;runningBonus"
    //! The EUR line runs in fiat (its "price" is 1.0 by definition). The
    //! running values carry over across gaps, so "last line for a currency
    //! at or before date D" is the position as of D. A consumer values
    //! each point with the prices valid at that time (historical prices
    //! for the chart panels); getDailySeries above instead fixes the
    //! current prices.
    std::vector<std::string> getDailyWalletSeries() const;

    //!
    //! Coin movements the ledger booked WITHOUT a cost (deposits,
    //! withdrawals, transfers: balance moved, spent and bonus did not), per
    //! inner non-fiat wallet and day, netted, oldest first:
    //!   "CURRENCY;YYYY-MM-DD;unvaluedQty;eur"
    //! [eur] = the export's own EUR value of the rows that carry one, signed
    //! like the movement (in > 0, out < 0); [unvaluedQty] = the signed qty
    //! of the rows without one, which a consumer prices at that day's close
    //! (the core has no historical prices).
    std::vector<std::string> getUncostedLegs() const;

    //! The cost swaps and coin migrations carried into each wallet, one
    //! "SI;<wallet id>;<eur>" line per wallet with any.
    std::vector<std::string> getSwappedIn() const;

    //! Shares booked as a gift that may be a 2:1 split (no price near them
    //! told which): one "SU;<row id>;<asset>;<day>" line per row.
    std::vector<std::string> getUnclearSplits() const;

    //!
    //! Money spent (the same inner-wallet accounting as getDailySeries)
    //! bucketed into fixed [windowSeconds] slots from the epoch (UTC): one
    //! line per slot that has activity, oldest first:
    //!   "YYYY-MM-DD HH:MM;v"   v = money spent during that slot (flow)
    //! [fromEpoch] (epoch seconds, 0 = no limit) suppresses the emission
    //! of slots that start before it; earlier activity still accumulates
    //! the per-wallet running state (which the wallet sibling below emits).
    std::vector<std::string> getSubDailySpentSeries(
            int windowSeconds, long long fromEpoch = 0) const;

    //!
    //! Money spent of only the wallets of [currencies] (a part of the
    //! portfolio: crypto, securities): "YYYY-MM-DD;v" per day with a flow
    //! ([windowSeconds] = 0), else "YYYY-MM-DD HH:MM;v" per fixed slot -
    //! the same accounting as the two total series above.
    std::vector<std::string> getSpentSeriesOf(const std::set<std::string> &currencies,
                                              int windowSeconds = 0) const;

    //! What was paid into the wallets of [currencies] per day, sales and
    //! costs a swap hands on left out: "YYYY-MM-DD;eur".
    std::vector<std::string> getPaidIn(const std::set<std::string> &currencies) const;

    //!
    //! Per-wallet series in UNPRICED token amounts (the windowed sibling of
    //! getDailyWalletSeries - buffer-inclusive scope, EUR line included):
    //! one line per (wallet, changed slot), oldest first:
    //!   "CURRENCY;YYYY-MM-DD HH:MM;runningBalance;runningBonus"
    //! The slot is the transaction epoch floored to [windowSeconds]; the
    //! running values carry over across gaps (and across the [fromEpoch]
    //! cut, see the spent sibling), so "last line for a currency at or
    //! before T" is the position as of T. A consumer prices each point with
    //! the price valid at the slot.
    //!
    //! A LIMITED window ([fromEpoch] > 0) additionally opens with one line
    //! per currency whose running position is non-zero at the window start:
    //! the pre-cumulated state at the fromEpoch slot key, BEFORE that slot's
    //! own deltas. Without it, a position that predates the window would be
    //! unrecoverable (only CHANGED slots are emitted, and the rows carry
    //! running values, not deltas). A fully stale export (no activity at or
    //! after the cut) yields only those opening lines. [fromEpoch] must be
    //! grid-aligned (a multiple of [windowSeconds]) - the caller floors it;
    //! [fromEpoch] = 0 emits no opening line (unlimited series unchanged).
    std::vector<std::string> getSubDailyWalletSeries(
            int windowSeconds, long long fromEpoch = 0) const;

    //! Return the total money spent on card (bank account wallets left out)
    double getTotalMoneySpentCard() const;

    //! A card-ledger wallet holding a bank account's statement rows
    //! (RowSourceTag::kBank).
    bool isBankWallet(const std::string &cardWalletName) const;

    //! Return the transactions (internal storage, do not keep the reference
    //! across calls that modify the manager)
    const std::vector<BaseTransaction> & getTransactions();

    //! The rows as the tax reads them: [getTransactions] plus one "Fee" row
    //! per fee settled in a coin that is no side of its trade.
    std::vector<BaseTransaction> getTaxRows();

    //! Return the card transactions (internal storage, see getTransactions())
    const std::vector<BaseTransaction> & getCardTransactions();

    //! Return the total value of assets
    double getTotalValueOfAssets() const;

    //!
    //! The total value of ALL inner wallets, the internal "EUR" cash
    //! buffer INCLUDED (unlike [getTotalValueOfAssets], which excludes it
    //! like every card/donut aggregate): the net-worth "tracked assets"
    //! figure the balance-sheet snapshot injects - cash counts toward net
    //! worth, the buffer is the user's tracked cash.
    double getTotalValueOfAssetsIncludingBuffer() const;

    //! The EUR value of each inner wallet (currency -> value), priced as in
    //! [getTotalValueOfAssetsIncludingBuffer]: a negative buffer counts 0.
    std::map<std::string, double> getWalletValues() const;

    //! The currencies held (non-zero amount) without a price. A balance below
    //! zero (an incomplete export) has a negative value, yet a price.
    std::set<std::string> getUnpricedHeld() const;

    //! A mapped card wallet's new name (its profile was renamed): the wallet,
    //! its rows' kind text and the card types move. false = no such wallet,
    //! or [to] is taken by another card wallet (card wallets never share a name).
    bool renameCardWallet(const std::string &from, const std::string &to);

    //! Return the total value of assets on card
    double getTotalValueOfAssetsCard() const;

    //! Return the total bonus
    double getTotalBonus() const;

    //! Return the total bonus on card
    double getTotalBonusCard() const;

    //! Return the value of assets of the given wallet
    double getValueOfAssets(int walletId);

    //! Return all the wallets (internal storage, see getTransactions())
    const std::map<std::string, Wallet> & getWallets();

    //! Return the outside wallets (see getWallets())
    const std::map<std::string, Wallet> & getOutWallets();

    //! Return all the card wallets (internal storage, see getTransactions())
    const std::map<std::string, Wallet> & getCardWallets();

    //! Return the bonus of the given wallet
    double getTotalBonus(int walletId);

    //! Return the money spent of the given wallet
    double getMoneySpent(int walletId);

    //! Return the wallet (also card wallet), nullptr if not found.
    //! The pointer is owned by the manager and valid until the next call
    //! that modifies the wallets.
    Wallet *getWallet(int walletId);

    //! Save the data to the given directory (created if it does not exist
    //! yet). Returns true when all three files were written.
    bool saveData(const std::string &dirPath);

    //! Load the data from the given directory
    //! false = no usable rows; a sheet that still reads is kept either way.
    bool loadData(const std::string &dirPath);

    //! Check if the data is saved in the given directory
    bool checkSavedData(const std::string &dirPath);

    //! Set the wallet data
    void setWalletData(const std::vector<WalletData> &_wallets);

    //! Set the card wallet data
    void setCardWalletData(const std::vector<WalletData> &_cardWallets);

    //! Set the transaction data
    void setTransactionData(const std::vector<TransactionData> &txData);

    //! Set the card transaction data
    void setCardTransactionData(const std::vector<TransactionData> &txData);

    //! Checks the state of the TransactionManager
    void checkTransactionManagerState();

    //! Clear all the data
    void clearAll();

    //! Return the card wallet (see getWallet())
    Wallet *getCardWallet(int walletId);

    //! \brief Returns the active modes. (1 = Crypto, 2 = Card, 3 = Crypto + Card)
    int getActiveModes() const;

private:
    //! One run of importMapped (TransactionManagerMapped.cpp).
    struct MappedImport;

    //! The balance of wallet [walletId] (exchange or card), or nullptr with
    //! a warning tagged [caller].
    const WalletBalance *findBalance(int walletId, const char *caller) const;

    //! removeTransactionsByHashPrefix's work for any row predicate; the
    //! caller holds the mutex.
    size_t removeTransactionsWhere(const std::function<bool(const BaseTransaction &)> &matches,
                                   const std::string &what);

    //! The day span (YYYYMMDD keys) a Trade Republic export covers. An export
    //! ([csv]) spans its own rows and drops the statement rows it covers; a
    //! statement reads the span of the exports booked before it.
    std::pair<long, long> trExportDays(bool csv, const std::vector<TrStatement::Row> &rows);

    //! Drops every Trade Republic opening balance but the earliest; true when
    //! [ownOpeningId] (this import's) was dropped.
    bool dropRepeatedTrOpenings(int ownOpeningId);

    std::set<AppendKey> appendCryptoKeys_;
    std::set<AppendKey> appendCardKeys_;
    //! Curve row id -> the card row it stood for: a later part of the card's
    //! export may bring that row again, but no other one for the same payment.
    std::map<int, AppendKey> curvePaid_;
    size_t appendedDuplicateSkips_ = 0;
    size_t coveredRows_ = 0;

    bool hasTxData = false;
    bool hasCardTxData = false;
    mutable std::mutex mutex;
    std::vector<BaseTransaction> transactions;
    std::vector<BaseTransaction> cardTransactions;
    std::map<std::string, Wallet> wallets;
    //! Per cash currency: what Kraken trade-history sales put into the
    //! (shared) cash wallet and Kraken buys have not drawn yet. Another
    //! source's cash in the same wallet never pays a Kraken buy.
    std::map<std::string, long double> krakenCash;
    std::map<std::string, Wallet> outWallets;
    std::map<std::string, Wallet> cardWallets;
    WalletsBalance walletsBalance;
    WalletsBalance cardWalletsBalance;
    std::map<std::string, WalletBalance> walletBalanceMap;
    std::map<std::string, WalletBalance> cardWalletBalanceMap;

    AssetValue assetValue;

    std::vector<std::string> currencies;
    std::vector<std::string> cardTxTypes;
    bool isReadyFlag = false;
    Mode currentMode = Default;
    size_t failedLines = 0;
    bool restoredBase_ = false;   // built by restoreOwnExport
    bool upgradedLegacy_ = false;   // last load used v2/v3/v4 files: next save upgrades them

    // The balance-sheet section transport (see the public accessors:
    // the DataHolder owns the sheet, this field carries it to the state
    // file). clearAll() must not touch it (user data, not import state).
    std::string balanceSheetText_;
    std::string saveDir_;
    std::string stateToKeep_;   // a save dir whose state file could be neither read nor set aside: nothing may replace it
    static bool setStateAside(const std::string &dirPath);
    static std::atomic<bool> keepOnDisk_;

    //! Get the currencies from the transactions
    void getCurrenciesFromTxs();

    //! Create the wallets
    void createWallets();

    //! Add the transactions to the wallets
    void addTransactionsToWallets();

    //! A save stores the wallets' rows and totals but not their ledgers:
    //! rebuild each one from the apply path every stored row went through
    //! (the wallet side, the row's kind and its copies in other wallets
    //! decide). A wallet whose rebuilt deltas do not sum to its saved
    //! totals is left without a ledger and logged.
    void rebuildLedgers();

    //! Sets the cost every coin swap and token migration moved again, from
    //! what the outgoing coin held and cost on that day: the order the files
    //! came in must not decide it. Rows, balances and totals stay.
    void redrawSwapCosts();

    //! The rows [begin, end) by date, oldest first (file order on a tie).
    std::vector<size_t> oldestFirst(size_t begin, size_t end) const;

    //! Fills in what each copy stands for where the source does not say it: a save up to v8 ([stored]),
    //! an own export and the cloud rows. The live import sets it where it makes the copy.
    static void guessCopyRoles(std::vector<WalletStruct> &stored);
    void guessCopyRoles();

    //! Add a vibian purchase to the wallets (Crypto)
    void vibianPurchase(BaseTransaction &transaction);

    //! Book a crypto-to-crypto swap row: [currencyType] in, [toCurrencyType] out
    void bookSwap(BaseTransaction &transaction);

    //! A Kraken buy draws the account's cash first (see the definition).
    void drawExchangeCash(const BaseTransaction &tx);

    //! Re-reads krakenCash from the cash wallets' stored rows (before an append).
    void rebuildKrakenCash();

    //! True when a Kraken trade in [begin, end) is older than one before it.
    bool krakenRowsOlderThan(size_t begin, size_t end) const;

    //! Makes every Kraken buy's draw on the cash wallets again, by date.
    void redrawKrakenCash();

    //! Brings the rows of an older save or the own export up to date
    //! (upgradeLegacyRow) - the lists and every wallet's stored rows. Runs
    //! before the append keys are taken: they hold the row's time.
    void upgradeLegacyRows();

    //! Remove the empty wallets
    void removeEmptyWallets();

    //! Remove the unused transactions
    void removeUnusedTransactions();

    //! Add Crypto transactions to the wallets (the [begin, begin+count) range
    //! of the crypto bucket = the rows assigned in this pass; full range for
    //! an init, the newly appended rows for the multi-file append)
    void addCDCTransactionsToWallets(size_t begin, size_t count);

    //! Add BlockPit transactions to the wallets (range contract as above)
    void addBlockPitTransactionsToWallets(size_t begin, size_t count);

    //! Create the card wallets
    void createCardWallets();

    //! Create the crypto wallets
    void createCDCWallets();

    //! Add the card transactions to the wallets (range contract as above)
    void addCardTransactionsToWallets(size_t begin, size_t count);

    //! Card: Check cardTxTypes for tt and remove it and add txType to cardTxTypes
    std::string checkCardTxTypes(const std::string &tt, const std::string &txType);

    //! Card: Checks if the transaction is a refund and replace string
    std::string checkForRefund(std::string &tt);

    //! Card: Get non strict wallet
    Wallet *getNonStrictWallet(std::string &tt);

    //! Get or create a wallet in the given map (operator[] on the maps
    //! would default-construct wallets with a fresh, non-monotonic id)
    Wallet &getOrCreateWallet(std::map<std::string, Wallet> &target, const std::string &key);

    //! Check if the file exists
    static bool checkIfFileExists(const std::string &file);

};

#endif //NF_TX_CORE_TRANSACTIONMANAGER_H
