// TransactionManager: save / load, the state blob and the restore-from-data setters.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <unordered_set>
#include <chrono>
#include <thread>
#include <filesystem>
#include <system_error>
#include <unordered_map>
#include "TransactionManager.h"
#include "FileLog.h"
#include "BinaryUtil.h"
#include "RowSource.h"
#include <cstdio>
#include <map>

std::atomic<bool> TransactionManager::keepOnDisk_{true};

namespace {

std::atomic<int64_t> lastSaveNumber{0};

//! The time in ms, but never one given before: two saves can fall into one moment, or the clock be set back.
int64_t nextSaveNumber() {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    int64_t last = lastSaveNumber.load();
    int64_t next;
    do next = std::max(last + 1, now); while (!lastSaveNumber.compare_exchange_weak(last, next));
    return next;
}

void sawSaveNumber(int64_t number) {
    // A damaged one must not push the next past the end of the type.
    if (number <= 0 || number > (int64_t{1} << 53)) return;
    int64_t last = lastSaveNumber.load();
    while (last < number && !lastSaveNumber.compare_exchange_weak(last, number)) {}
}

} // namespace

bool TransactionManager::saveData(const std::string &dirPath) {
    if (!keepOnDisk_) return true;
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Saving data to dir: " + dirPath);
    saveDir_ = dirPath;   // the sheet auto-save target of later mutations

    std::vector<WalletStruct> walletStructVector;
    for (auto &[name, wallet]: wallets) {
        walletStructVector.push_back(*wallet.getWalletStruct());
    }
    for (auto &[name, wallet]: outWallets) {
        walletStructVector.push_back(*wallet.getWalletStruct());
    }
    std::vector<WalletStruct> cardWalletStructVector;
    for (auto &[name, wallet]: cardWallets) {
        cardWalletStructVector.push_back(*wallet.getWalletStruct());
    }

    auto state = getTransactionManagerState();
    state.restoredBase = restoredBase_;
    state.saveNumber = nextSaveNumber();
    // Also the rows whose wallet copies all differ from them (a swap's copies
    // carry the moved cost as their EUR value): the load cannot rebuild those.
    auto collectUnbooked = [](const std::vector<BaseTransaction> &bucket,
                              std::initializer_list<const std::map<std::string, Wallet> *> stores,
                              std::vector<TransactionStruct> &out) {
        std::unordered_map<int, const BaseTransaction *> rowById;
        for (const auto &tx: bucket) rowById.emplace(tx.getTransactionId(), &tx);
        std::unordered_set<int> booked;
        for (const auto *store: stores)
            for (const auto &[key, wallet]: *store)
                for (const auto &tx: wallet.getTransactions()) {
                    const auto row = rowById.find(tx.getTransactionId());
                    if (row != rowById.end() && tx.hasSameAmounts(*row->second)) booked.insert(tx.getTransactionId());
                }
        for (const auto &tx: bucket) {
            if (booked.count(tx.getTransactionId()) == 0) {
                BaseTransaction row = tx;
                out.push_back(row.getTransactionStruct());
            }
        }
    };
    collectUnbooked(transactions, {&wallets, &outWallets}, state.unbookedTransactions);
    collectUnbooked(cardTransactions, {&cardWallets}, state.unbookedCardTransactions);

    const auto storable = [](const auto &rows) {
        return std::all_of(rows.begin(), rows.end(), [](const auto &row) { return BinaryUtil::storableDate(row.getTransactionDate()); });
    };
    if (!storable(transactions) || !storable(cardTransactions)) {
        FileLog::e("TransactionManager", "Saving data failed: a row has a date no calendar has, the save could not be read again");
        return false;
    }

    // The save layout writes <dirPath> + "wallets" | "cardWallets" | "state",
    // so the directory (with a trailing slash) must exist. Creating it here
    // (instead of relying on the caller) keeps every platform - including
    // Android, where the directory is never created otherwise - working.
    std::error_code ec;
    std::filesystem::create_directories(FileUtil::pathOf(dirPath), ec);
    if (ec) {
        FileLog::e("TransactionManager", "Could not create save dir " + dirPath + ": " + ec.message());
        return false;
    }

    if (!stateToKeep_.empty() && stateToKeep_ == dirPath) {
        // Gone since (a wipe) = nothing left to keep.
        if (checkIfFileExists(dirPath + "state") && !setStateAside(dirPath)) {
            FileLog::e("TransactionManager", "Saving data failed: the state file there was never read");
            return false;
        }
        stateToKeep_.clear();
    }

    // The three files are one save: all are staged before the first rename.
    const std::string walletsPath = dirPath + "wallets";
    const std::string cardWalletsPath = dirPath + "cardWallets";
    const std::string statePath = dirPath + "state";
    const bool staged = BinaryUtil::writeWalletStore(walletsPath, walletStructVector, true, state.saveNumber) &&
                        BinaryUtil::writeWalletStore(cardWalletsPath, cardWalletStructVector, true, state.saveNumber) &&
                        BinaryUtil::writeStateFile(statePath, state, true);
    if (!staged) BinaryUtil::discardStaged({walletsPath, cardWalletsPath, statePath});
    const bool ok = staged && BinaryUtil::commitStaged({walletsPath, cardWalletsPath, statePath});
    if (!ok) {
        FileLog::e("TransactionManager", "Saving data failed");
        return false;
    }
    if (upgradedLegacy_) {
        FileLog::i("TransactionManager",
                   "Legacy save files upgraded to format v" +
                           std::to_string(BinaryUtil::kVersionCurrent));
        upgradedLegacy_ = false;
    }
    FileLog::i("TransactionManager", "Finished saving data");
    return true;
}

namespace {

// Another program (a scanner, a backup) can hold a file for a moment.
void waitUntilReadable(const std::string &path) {
    std::error_code ec;
    for (int i = 0; i < 10; ++i) {
        if (std::ifstream(FileUtil::pathOf(path)).good() || !std::filesystem::exists(FileUtil::pathOf(path), ec)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

} // namespace

bool TransactionManager::setStateAside(const std::string &dirPath) {
    // The next save writes over it: keep what a later build may read.
    const auto from = FileUtil::pathOf(dirPath + "state"), to = FileUtil::pathOf(dirPath + "state.damaged");
    std::error_code ec;
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
    // A file that cannot be read can still be renamed.
    if (ec) std::filesystem::rename(from, to, ec);
    FileLog::e("TransactionManager", ec ? "The unreadable state file could not be set aside: " + ec.message()
                                        : std::string("The unreadable state file is kept as state.damaged"));
    return !ec;
}

bool TransactionManager::loadData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Loading data from dir: " + dirPath);
    saveDir_ = dirPath;   // a loaded store becomes the auto-save target
    clearAll();           // resets import state; the sheet transport survives it
    upgradedLegacy_ = false;
    stateToKeep_.clear();
    waitUntilReadable(dirPath + "state");

    std::vector<WalletStruct> walletStructVector;
    std::vector<WalletStruct> cardWalletStructVector;
    TransactionManagerState state;

    // v3/v4 files are read as-is (the record layout follows each file's
    // own version byte); legacy v2 files (same long double ABI) are
    // converted, and any pre-v4 store is re-saved in v4 on the next store.
    int64_t walletNumber = 0, cardNumber = 0;
    const int stateVersion = BinaryUtil::readStateFile(dirPath + "state", state);
    const int walletVersion = BinaryUtil::readWalletStore(dirPath + "wallets", walletStructVector, &walletNumber);
    const int cardVersion = BinaryUtil::readWalletStore(dirPath + "cardWallets", cardWalletStructVector, &cardNumber);

    // A healthy store has ALL THREE files read clean (saveData writes the
    // set atomically) and of ONE save: a rename that failed in between
    // leaves files of two. Any other combination - a file missing, or a
    // MID-RECORD failure (the reader returns 0 + an error log) - is an
    // inconsistent store: treat it as absent instead of loading a
    // half-state. The app's guarded re-import is the recovery (the
    // fast-start re-parse).
    const bool oneSave = state.saveNumber == walletNumber && state.saveNumber == cardNumber;
    for (const int64_t number: {state.saveNumber, walletNumber, cardNumber}) sawSaveNumber(number);
    if (stateVersion == 0 || walletVersion == 0 || cardVersion == 0 || !oneSave) {
        if (stateVersion > 0 || walletVersion > 0 || cardVersion > 0) {
            FileLog::e("TransactionManager",
                       "Save store inconsistent (versions state/wallets/cardWallets: " +
                       std::to_string(stateVersion) + "/" + std::to_string(walletVersion) +
                       "/" + std::to_string(cardVersion) + (oneSave ? "" : ", files of different saves") + "); treating the store as absent");
        }
        // The rows come back from the files; the sheet has no other source,
        // so it survives whenever its own file reads.
        TransactionManagerState kept;
        if (stateVersion > 0) {
            kept.balanceSheetText = state.balanceSheetText;
            kept.txIdCounter = state.txIdCounter;
            kept.walletIdCounter = state.walletIdCounter;
        } else if (checkIfFileExists(dirPath + "state")) {
            stateToKeep_ = setStateAside(dirPath) ? "" : dirPath;
        }
        setTransactionManagerState(kept);
        FileLog::i("TransactionManager", "No usable save store; continuing without its rows");
        return false;
    }

    upgradedLegacy_ = stateVersion < BinaryUtil::kVersionCurrent ||
                      walletVersion < BinaryUtil::kVersionCurrent ||
                      cardVersion < BinaryUtil::kVersionCurrent;

    setTransactionManagerState(state);
    restoredBase_ = state.restoredBase;
    if (walletVersion < BinaryUtil::kVersionV9) guessCopyRoles(walletStructVector);

    if (hasTxData) {
        // One row can sit in two wallets (a transfer in the inner and the
        // outside wallet, an exchange in both currencies): the bucket keeps
        // it once: the copy most like the row as parsed. A copy in its own
        // currency's wallet beats one booked into another wallet (a trade's
        // fiat side), a copy with its to-side beats the stored legs that
        // zero it (a swap's debit, a fee settled in a third token); among
        // equals the later copy wins - the outside wallets are stored after
        // the inner ones, and their copy is the row as parsed (the inner
        // copy of a transfer has its EUR value zeroed).
        std::unordered_map<int, size_t> indexById;
        std::unordered_map<int, int> scoreById;
        for (auto &walletStruct: walletStructVector) {
            Wallet wallet;
            wallet.setWalletData(walletStruct);
            if (!wallet.getIsOutWallet())
                wallets.insert(std::pair<std::string, Wallet>(walletStruct.currencyType, wallet));
            else
                outWallets.insert(
                        std::pair<std::string, Wallet>(walletStruct.currencyType, wallet));

            for (auto &tx: wallet.getTransactions()) {
                // A third-token fee copy is in its token's wallet with the
                // token as currency, yet never the row as parsed.
                const bool ownWallet = tx.getCurrencyType() == walletStruct.currencyType &&
                                       tx.getCopyRole() != CopyRole::Fee;
                const int score = (ownWallet ? 2 : 0) + (tx.getToAmount() > 0.0L ? 1 : 0);
                auto [it, fresh] = indexById.emplace(tx.getTransactionId(), transactions.size());
                int &held = scoreById[tx.getTransactionId()];
                if (fresh) {
                    transactions.push_back(tx);
                    held = score;
                } else if (score >= held) {
                    transactions[it->second] = tx;
                    held = score;
                }
            }
        }
    }

    if (hasCardTxData)
        for (auto &walletStruct: cardWalletStructVector) {
            Wallet wallet;
            wallet.setWalletData(walletStruct);
            // Older builds could rename two card wallets to one name: keep
            // both (a plain insert dropped the second with its totals).
            std::string key = walletStruct.currencyType;
            if (cardWallets.count(key) > 0) key += " #" + std::to_string(walletStruct.walletId);
            cardWallets.insert(std::pair<std::string, Wallet>(key, wallet));
            auto txs = wallet.getTransactions();
            cardTransactions.insert(cardTransactions.end(), txs.begin(), txs.end());
        }

    // Rows no wallet books (lockups, Earn program events, card types
    // without a wallet) exist only in the bucket; the state file keeps
    // them so the lists and the export do not lose them on a load. A row a
    // wallet copy already stands for (a swap) replaces that copy.
    auto restoreUnbooked = [](std::vector<BaseTransaction> &bucket,
                              const std::vector<TransactionStruct> &rows) {
        if (rows.empty()) return;
        std::unordered_map<int, size_t> indexById;
        for (size_t i = 0; i < bucket.size(); ++i) indexById.emplace(bucket[i].getTransactionId(), i);
        for (const auto &row: rows) {
            BaseTransaction tx;
            tx.fromTransactionStruct(row);
            const auto at = indexById.find(tx.getTransactionId());
            if (at != indexById.end()) bucket[at->second] = tx;
            else bucket.push_back(tx);
        }
    };
    // Saves that did not keep the swap rows: BlockPit names no EUR value for
    // a swap or a migration, so what stands there is the moved cost.
    for (auto &tx: transactions) {
        const auto type = tx.getTransactionType();
        if (tx.getSource() == RowSourceTag::kBlockPit &&
            (type == crypto_wallet_swap_credited || type == crypto_wallet_swap_debited ||
             (type == STRING && tx.getToAmount() > 0.0L))) {
            tx.setNativeAmount(0.0L);
        }
    }
    if (hasTxData) restoreUnbooked(transactions, state.unbookedTransactions);
    if (hasCardTxData) restoreUnbooked(cardTransactions, state.unbookedCardTransactions);

    upgradeLegacyRows();

    // Multi-file append contract: the restored rows ARE the seen keys, so an
    // append after a restore dedups against the restored content (this also
    // covers the v2 -> v3 upgrade path, which goes through the same load).
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);

    rebuildLedgers();
    // Saves of older builds hold the costs of the import order.
    redrawSwapCosts();

    FileLog::i("TransactionManager", "Finished loading data");
    return true;
}

TransactionManagerState TransactionManager::getTransactionManagerState() {
    TransactionManagerState state;
    state.hasCardTxData = hasCardTxData;
    state.hasTxData = hasTxData;
    state.isReadyFlag = isReadyFlag;
    state.txIdCounter = BaseTransaction::getTxIdCounter();
    state.walletIdCounter = Wallet::getWalletIdCounter();
    state.currencies = currencies;
    state.cardTxTypes = cardTxTypes;
    state.balanceSheetText = balanceSheetText_;
    return state;
}

void TransactionManager::setBalanceSheetText(const std::string &text) {
    std::lock_guard<std::mutex> lock(mutex);
    balanceSheetText_ = text;
}

std::string TransactionManager::getBalanceSheetText() const {
    std::lock_guard<std::mutex> lock(mutex);
    return balanceSheetText_;
}

std::string TransactionManager::getSaveDir() const {
    std::lock_guard<std::mutex> lock(mutex);
    return saveDir_;
}

void TransactionManager::setTransactionManagerState(const TransactionManagerState &state) {
    BaseTransaction::setTxIdCounter(state.txIdCounter);
    Wallet::setWalletIdCounter(state.walletIdCounter);
    hasCardTxData = state.hasCardTxData;
    hasTxData = state.hasTxData;
    isReadyFlag = state.isReadyFlag;
    currencies = state.currencies;
    cardTxTypes = state.cardTxTypes;
    balanceSheetText_ = state.balanceSheetText;
}

bool TransactionManager::checkSavedData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutex);
    // Must use the same dirPath prefix that saveData/loadData write to.
    // The state file alone is worth a load: it holds the user's own entries.
    return checkIfFileExists(dirPath + "state");
}

bool TransactionManager::checkIfFileExists(const std::string &file) {
    // "Cannot be opened now" is not "is not there": the user's entries are in it.
    std::error_code ec;
    return std::filesystem::exists(FileUtil::pathOf(file), ec) || ec;
}

void TransactionManager::clearAll() {
    FileLog::i("TransactionManager", "Clearing all data");
    // Deliberately NOT touched here: balanceSheetText_ (the user-owned
    // sheet - the restore sequence runs through this reset and must not
    // wipe it) and saveDir_ (the auto-save target of the live store).
    hasTxData = false;
    krakenCash.clear();
    hasCardTxData = false;

    transactions.clear();
    cardTransactions.clear();
    appendCryptoKeys_.clear();
    appendCardKeys_.clear();
    curvePaid_.clear();
    appendedDuplicateSkips_ = 0;
    restoredBase_ = false;
    wallets.clear();
    outWallets.clear();
    cardWallets.clear();
    currencies.clear();
    cardTxTypes.clear();
    isReadyFlag = false;
    walletBalanceMap.clear();
    cardWalletBalanceMap.clear();
    walletsBalance.reset();
    cardWalletsBalance.reset();

    FileLog::i("TransactionManager", "Cleared all data");
}

namespace {
// Restored ids come from another session: the forward-only counters move
// past them, so a wallet or row created afterwards (a manual entry) never
// reuses one of them.
void reserveIds(const Wallet &wallet) {
    Wallet::setWalletIdCounter(wallet.getWalletId() + 1);
    for (const auto &tx: wallet.getTransactions()) BaseTransaction::setTxIdCounter(tx.getTransactionId() + 1);
}
} // namespace

void TransactionManager::setWalletData(const std::vector<WalletData> &_wallets) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting wallet data");
    for (auto &walletData: _wallets) {
        Wallet wallet;
        wallet.setWalletData(walletData.getWalletStruct());
        reserveIds(wallet);
        if (!wallet.getIsOutWallet()) {
            wallets.insert(std::pair<std::string, Wallet>(walletData.currencyType, wallet));
            // Listed now, not at the next calculateWalletBalances: setPrices
            // pairs its prices with this list.
            if (std::find(currencies.begin(), currencies.end(), walletData.currencyType) == currencies.end())
                currencies.push_back(walletData.currencyType);
        } else {
            outWallets.insert(std::pair<std::string, Wallet>(walletData.currencyType, wallet));
        }

        auto txs = wallet.getTransactions();
        transactions.insert(transactions.end(), txs.begin(), txs.end());
    }
    upgradeLegacyRows();
    rebuildLedgers();
    redrawSwapCosts();
}

void TransactionManager::setCardWalletData(const std::vector<WalletData> &_cardWallets) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting card wallet data");
    for (auto &walletData: _cardWallets) {
        Wallet wallet;
        wallet.setWalletData(walletData.getWalletStruct());
        reserveIds(wallet);
        std::string key = walletData.currencyType;   // two card wallets may share a name (see loadData)
        if (cardWallets.count(key) > 0) key += " #" + std::to_string(walletData.walletId);
        cardWallets.insert(std::pair<std::string, Wallet>(key, wallet));
        auto txs = wallet.getTransactions();
        cardTransactions.insert(cardTransactions.end(), txs.begin(), txs.end());
    }
    upgradeLegacyRows();
    rebuildLedgers();
}

void TransactionManager::setTransactionData(const std::vector<TransactionData> &txData) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting transaction data");
    for (auto &tx: txData) {
        BaseTransaction transaction;
        transaction.setTransactionData(tx.getTransactionStruct());
        BaseTransaction::setTxIdCounter(transaction.getTransactionId() + 1);
        transactions.push_back(transaction);
    }
    upgradeLegacyRows();
}

void TransactionManager::setCardTransactionData(const std::vector<TransactionData> &txData) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting card transaction data");
    for (auto &tx: txData) {
        BaseTransaction transaction;
        transaction.setTransactionData(tx.getTransactionStruct());
        BaseTransaction::setTxIdCounter(transaction.getTransactionId() + 1);
        cardTransactions.push_back(transaction);
    }
    upgradeLegacyRows();
}

// Unlocked helper: DataHolder serializes all TransactionManager access,
// and the TM mutex is already held by several TM methods, so locking
// again here would deadlock.
void TransactionManager::checkTransactionManagerState() {
    if (!wallets.empty() || !outWallets.empty() || !transactions.empty()) {
        hasTxData = true;
    }
    if (!cardWallets.empty() || !cardTransactions.empty()) {
        hasCardTxData = true;
    }
}
