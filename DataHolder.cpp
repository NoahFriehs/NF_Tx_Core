#include "DataHolder.h"

#include <string>

#include <algorithm>

#include "ExportCsv.h"
#include "Util/Util.h"
#include "FileLog.h"

// The save/load funnels carry the sheet section with the store: the sheet
// state injected from the holder (the single source of truth) right before
// the write, read back into the holder after the read.
bool DataHolder::saveData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) throw std::runtime_error("TransactionManager not initialized");
    transactionManager->setBalanceSheetText(sheet_.serialize(SheetSerde::todayWallClock()));
    return transactionManager->saveData(dirPath);
}

void DataHolder::loadData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) throw std::runtime_error("TransactionManager not initialized");
    transactionManager->loadData(dirPath);
    const std::string text = transactionManager->getBalanceSheetText();
    // A pre-v5 store carries the empty section (the in-memory upgrade); a
    // v5 store carries the written sheet. A corrupted section degrades
    // line- by line- (rejected lines are skipped and counted, the good
    // lines load).
    const size_t rejected = sheet_.parse(text);
    if (rejected > 0) {
        FileLog::e("DataHolder",
                   "Balance-sheet section load: " + std::to_string(rejected) +
                           " line(s) rejected (skipped)");
    }
    syncManualLocked();
}

BaseTransaction DataHolder::manualRow(const ManualTx &t) {
    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    std::string stamp = t.time;
    std::replace(stamp.begin(), stamp.end(), 'T', ' ');
    s.transactionDate = TimestampConverter::stringToTm(stamp);
    s.transactionHash = std::string(kManualHashPrefix) + t.id;
    s.notes = t.note;
    const auto amount = static_cast<long double>(t.amount);
    const auto eur = static_cast<long double>(t.eur);
    if (t.type == ManualType::Spend) {
        // The card-row shape: EUR out, the merchant routes the wallet.
        s.description = t.symbol;
        s.transactionTypeString = t.symbol;
        s.transactionType = STRING;
        s.currencyType = "EUR";
        s.amount = -eur;
        s.nativeAmount = -eur;
    } else {
        s.currencyType = t.symbol;
        s.description = "Manual: " + (t.note.empty() ? std::string(manualTypeToken(t.type)) : t.note);
        switch (t.type) {
            case ManualType::Buy:
                s.transactionType = crypto_purchase;
                s.amount = amount;
                s.nativeAmount = eur;
                break;
            case ManualType::Sell:
                // A negative purchase: the holding shrinks and the net EUR
                // invested falls by the proceeds; the proceeds leave the
                // tracked wallets (no EUR buffer booking).
                s.transactionType = crypto_purchase;
                s.amount = -amount;
                s.nativeAmount = -eur;
                break;
            case ManualType::Reward:
                s.transactionType = crypto_earn_interest_paid;
                s.amount = amount;
                s.nativeAmount = eur;
                break;
            case ManualType::TransferIn:
                s.transactionType = crypto_deposit;
                s.amount = amount;
                s.nativeAmount = eur;
                break;
            case ManualType::TransferOut:
                s.transactionType = crypto_withdrawal;
                s.amount = -amount;
                s.nativeAmount = eur;
                break;
            case ManualType::Spend:
                break;
        }
        // The export's kind column, as the CDC parser would have read it.
        switch (s.transactionType) {
            case crypto_earn_interest_paid: s.transactionTypeString = "crypto_earn_interest_paid"; break;
            case crypto_deposit: s.transactionTypeString = "crypto_deposit"; break;
            case crypto_withdrawal: s.transactionTypeString = "crypto_withdrawal"; break;
            default: s.transactionTypeString = "crypto_purchase"; break;
        }
    }
    BaseTransaction tx;
    tx.setTransactionData(s);
    return tx;
}

void DataHolder::syncManual() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    syncManualLocked();
}

void DataHolder::syncManualLocked() {
    if (!transactionManager) return;
    TransactionManager &tm = *transactionManager;
    const bool wasReady = tm.isReady();
    const size_t removed = tm.removeTransactionsByHashPrefix(kManualHashPrefix);

    std::vector<BaseTransaction> crypto;
    std::vector<BaseTransaction> card;
    for (const auto &t: sheet_.getManualTxs()) {
        (t.type == ManualType::Spend ? card : crypto).push_back(manualRow(t));
    }
    // No dedup: two identical manual entries are two entries.
    auto add = [&](std::vector<BaseTransaction> &rows, Mode mode) {
        if (rows.empty()) return;
        if (tm.isReady()) {
            tm.appendTransactions(rows, mode, false);
        } else {
            tm.setTransactions(rows, mode);
            tm.processTransactions();
        }
    };
    add(crypto, Mode::CDC);
    add(card, Mode::Card);
    // Nothing manual before or after: the ledger is untouched (no
    // recompute either - the import paths leave that to the price push).
    if (removed == 0 && crypto.empty() && card.empty()) return;
    if (tm.isReady()) tm.calculateWalletBalances();
    if (!wasReady && tm.isReady()) initialized_ = true;
    if (!crypto.empty() || !card.empty()) {
        FileLog::i("DataHolder", "Manual rows synced: " + std::to_string(crypto.size()) +
                                 " crypto, " + std::to_string(card.size()) + " card");
    }
}

void DataHolder::sheetAutoSave() const {
    const std::string dir = transactionManager->getSaveDir();
    if (dir.empty()) {
        // No store location known yet (nothing was ever loaded or saved
        // on this core incarnation): the entry lives in memory and the
        // app's next regular save (it runs after every import/restore)
        // persists it.
        FileLog::w("DataHolder",
                   "Sheet mutation without a save dir: kept in memory, the next save persists it");
        return;
    }
    transactionManager->setBalanceSheetText(sheet_.serialize(SheetSerde::todayWallClock()));
    if (!transactionManager->saveData(dir)) {
        // Degrade only the persistence: the entry is in memory, the next
        // app save retries (same stance as the import-save path).
        FileLog::e("DataHolder", "Sheet auto-save failed (the entry is in memory)");
    }
}

bool DataHolder::sheetSet(const std::string &line) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) {
        FileLog::e("DataHolder", "sheetSet before init: no live core");
        return false;
    }
    if (!sheet_.setLine(line)) {
        FileLog::e("DataHolder", "sheetSet: the core validator rejected the line");
        return false;
    }
    if (line.rfind("T;", 0) == 0) syncManualLocked();
    sheetAutoSave();
    return true;
}

bool DataHolder::sheetDelete(const std::string &kindId) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) {
        FileLog::e("DataHolder", "sheetDelete before init: no live core");
        return false;
    }
    if (!sheet_.deleteEntry(kindId)) {
        FileLog::e("DataHolder", "sheetDelete: unknown sheet entry " + kindId);
        return false;
    }
    if (kindId[0] == 'T') syncManualLocked();
    sheetAutoSave();
    return true;
}

std::vector<std::string> DataHolder::sheetList(const std::string &kind) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) return {};
    return sheet_.listLines(kind, SheetSerde::todayWallClock());
}

std::vector<std::string> DataHolder::sheetSnapshot() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) return {};
    return sheet_.snapshot(
            transactionManager->getTotalValueOfAssetsIncludingBuffer(),
            SheetSerde::todayWallClock());
}

size_t DataHolder::sheetSetStockPrices(const std::vector<std::string> &lines) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    std::map<std::string, double> prices;
    for (const auto &line: lines) {
        const std::vector<std::string> f = SheetSerde::splitLine(line);
        double price = 0.0;
        if (f.size() != 2 || f[0].empty() ||
            !SheetSerde::parseDecimal(f[1], price) || price <= 0.0) {
            FileLog::w("DataHolder", "sheetSetStockPrices skipped a malformed line: " + line);
            continue;
        }
        prices[f[0]] = price;
    }
    sheet_.setStockPrices(prices);
    return prices.size();
}

std::string DataHolder::exportCsv() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) return {};
    // One instant for the whole file: the liability balances and the
    // trailing stamp share the same wall clock, so the archive is
    // self-consistent.
    return CsvExport::buildCsvFile(*transactionManager, sheet_,
                                   SheetSerde::todayWallClock());
}

std::vector<std::string> DataHolder::alertCheck() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) return {};
    bool stateChanged = false;
    const std::vector<std::string> firedLines = sheet_.alertCheck(
            transactionManager->getTotalValueOfAssetsIncludingBuffer(),
            // The current-price lookup the automaton consumes: same
            // hierarchy as the valuation, held-scope only (a symbol the
            // core no longer holds has no price; the check must not
            // invent one).
            [&](const std::string &symbol, double &price) {
                return transactionManager->currentPrice(symbol, price);
            },
            SheetSerde::todayWallClock(), stateChanged);
    if (stateChanged) {
        // A crossing (fire or disarm) is sheet state: persist it at
        // the worker cadence (the atomic write already exists).
        sheetAutoSave();
    }
    return firedLines;
}
