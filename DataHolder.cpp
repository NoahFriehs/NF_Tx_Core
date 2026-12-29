#include "DataHolder.h"
#include "BinaryUtil.h"

#include <chrono>
#include <string>

#include <algorithm>
#include <iterator>
#include <map>
#include <set>

#include "Bank.h"
#include "ExportCsv.h"
#include "FlowAnalysis.h"
#include "Depot.h"
#include "MappedCsv.h"
#include "TransactionParser.h"
#include "RowSource.h"
#include "Util/Util.h"
#include "Util/Date.h"
#include "FileLog.h"
#include "Util/Text.h"

// The save/load funnels carry the sheet section with the store: the sheet
// state injected from the holder (the single source of truth) right before
// the write, read back into the holder after the read.
bool DataHolder::saveData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) throw std::runtime_error("TransactionManager not initialized");
    transactionManager->setBalanceSheetText(sheet_.serialize(SheetSerde::todayWallClock()));
    return transactionManager->saveData(dirPath);
}

bool DataHolder::loadData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) throw std::runtime_error("TransactionManager not initialized");
    const bool usable = transactionManager->loadData(dirPath);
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
    // The manual rows alone are no model: a damaged save stays unusable.
    initialized_ = usable && transactionManager->isReady();
    return usable;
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
    s.source = RowSourceTag::kManual;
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

void DataHolder::restoreSheetSection(const std::string &text) {
    std::lock_guard<std::mutex> lock(mutexData);
    if (text.empty() || !transactionManager) return;
    // What the files named is no entry of the user.
    BalanceSheet entries = sheet_;
    entries.clearFoundAccounts();
    if (!entries.serialize(SheetSerde::todayWallClock(), false).empty()) {
        FileLog::i("DataHolder", "Export sheet section skipped: the sheet already holds entries");
        return;
    }
    const size_t rejected = sheet_.parse(text);
    if (rejected > 0) {
        FileLog::e("DataHolder",
                   "Export sheet section: " + std::to_string(rejected) + " line(s) rejected (skipped)");
    }
    sheetAutoSave();
}

void DataHolder::recordSheetValue() {
    std::lock_guard<std::mutex> lock(mutexData);
    if (!transactionManager) return;
    if (!sheet_.recordSheetValue(SheetSerde::todayWallClock())) return;
    // Without a store location the record lives in memory until the app's next save.
    if (!transactionManager->getSaveDir().empty()) sheetAutoSave();
}

std::map<std::string, std::string> DataHolder::depotNames() {
    std::lock_guard<std::mutex> lock(mutexData);
    return sheet_.depotNameMap();
}

void DataHolder::noteAccounts(const std::string &depot, const std::vector<std::string> &accounts) {
    std::lock_guard<std::mutex> lock(mutexData);
    for (const auto &account: accounts) sheet_.addFoundAccount(account, depot);
}

void DataHolder::syncManual() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    syncManualLocked();
}

void DataHolder::syncManualIfStale() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) return;
    std::multiset<std::string> expected;
    for (const auto &t: sheet_.getManualTxs()) expected.insert(std::string(kManualHashPrefix) + t.id);
    std::multiset<std::string> present;
    const std::string prefix = kManualHashPrefix;
    for (const auto *bucket: {&transactionManager->getTransactions(), &transactionManager->getCardTransactions()}) {
        for (const auto &tx: *bucket) {
            const std::string &hash = tx.getTransactionHash();
            if (hash.compare(0, prefix.size(), prefix) == 0) present.insert(hash);
        }
    }
    if (present == expected) return;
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
        // Rows restored without an import are a model too, though not "ready".
        if (tm.isReady() || !tm.getTransactions().empty() || !tm.getCardTransactions().empty() ||
            !tm.getWallets().empty() || !tm.getCardWallets().empty()) {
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
    return sheetPut(line, std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

bool DataHolder::sheetPut(const std::string &line, int64_t changedMs) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) {
        FileLog::e("DataHolder", "sheetSet before init: no live core");
        return false;
    }
    // A mapping profile renamed (same id, new name): its card wallet follows.
    std::string renamedFrom;
    MappedCsv::Profile renamed;
    if (line.rfind("MP;", 0) == 0 && MappedCsv::fromLine(line, renamed)) {
        for (const auto &stored: sheet_.listLines("MP", SheetSerde::todayWallClock())) {
            MappedCsv::Profile old;
            if (MappedCsv::fromLine(stored, old) && old.id == renamed.id && old.name != renamed.name) renamedFrom = old.name;
        }
    }
    const std::tm asOf = SheetSerde::todayWallClock();
    const std::string before = sheet_.storedLine(line, asOf);
    if (!sheet_.setLine(line)) {
        FileLog::e("DataHolder", "sheetSet: the core validator rejected the line");
        return false;
    }
    if (!renamedFrom.empty() && transactionManager->renameCardWallet(renamedFrom, renamed.name))
        sheet_.renameBankAccount(renamedFrom, renamed.name);
    // Saved again as it was: no edit.
    if (before.empty() || sheet_.storedLine(line, asOf) != before) sheet_.setChangedAt(line, changedMs);
    if (line.rfind("T;", 0) == 0) syncManualLocked();
    sheetAutoSave();
    return true;
}

bool DataHolder::sheetUnwanted(const std::string &kind, const std::string &key, int64_t ms) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager || !sheet_.noteUnwanted(kind, key, ms)) return false;
    sheetAutoSave();
    return true;
}

bool DataHolder::sheetDelete(const std::string &kindId) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) {
        FileLog::e("DataHolder", "sheetDelete before init: no live core");
        return false;
    }
    const size_t manualBefore = sheet_.getManualTxs().size();
    if (!sheet_.deleteEntry(kindId)) {
        FileLog::e("DataHolder", "sheetDelete: unknown sheet entry " + kindId);
        return false;
    }
    // Only a manual entry (not a tax option "TO" or tax price "TP") has rows.
    if (sheet_.getManualTxs().size() != manualBefore) syncManualLocked();
    sheetAutoSave();
    return true;
}

void DataHolder::sheetClear() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    sheet_ = BalanceSheet();
    if (!transactionManager) return;
    transactionManager->setBalanceSheetText("");
    syncManualLocked();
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
            trackedAssetsLocked(),
            SheetSerde::todayWallClock());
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

std::vector<Bank::Anchor> DataHolder::bankAnchorsLocked() const {
    std::vector<Bank::Anchor> out;
    for (const auto &b: sheet_.getBankBalances()) out.push_back({b.account, b.day, b.eur});
    return out;
}

std::map<std::string, std::string> DataHolder::cashNamesLocked() const {
    auto names = sheet_.depotNameMap();
    std::map<std::string, std::vector<std::string>> joined;   // shown name -> depots with an entry
    for (const auto &entry: sheet_.getBankBalances())
        if (const auto key = Bank::depotOf(entry.account); !key.empty()) joined[Depot::named(key, names)].push_back(key);
    for (const auto &[shown, keys]: joined) {
        if (keys.size() < 2) continue;
        for (const auto &key: keys) names.erase(key);
        // What else goes by the name belongs to one of them.
        if (std::find(keys.begin(), keys.end(), shown) == keys.end()) names[shown] = keys.front();
    }
    return names;
}

Bank::DepotCash DataHolder::depotCashLocked(const BankBalance &entry, bool &booked) const {
    const auto names = cashNamesLocked();
    const std::string depot = Depot::named(Bank::depotOf(entry.account), names);
    Bank::DepotCash cash{entry.account, entry.day, entry.eur, Depot::cashByDay(transactionManager->getWallets(), depot, names)};
    booked = !cash.moves.empty();
    if (booked) return cash;
    auto input = flowInputLocked("");
    input.depotNames = names;
    for (const auto &[day, cents]: Flow::investedByDay(input, depot))
        cash.moves[day] += static_cast<long double>(cents) / 100.0L;
    for (const auto &[day, cents]: Depot::tradedByDay(transactionManager->getTransactions(), depot, names))
        cash.moves[day] += static_cast<long double>(cents) / 100.0L;
    return cash;
}

std::vector<Bank::DepotCash> DataHolder::countedDepotCashLocked() const {
    std::vector<Bank::DepotCash> out;
    for (const auto &entry: sheet_.getBankBalances()) {
        if (Bank::depotOf(entry.account).empty()) continue;
        bool booked = false;
        auto cash = depotCashLocked(entry, booked);
        // Without a row the depot is gone, as a bank account without its statement.
        if (!booked && !cash.moves.empty()) out.push_back(std::move(cash));
    }
    return out;
}

Flow::Input DataHolder::flowInputLocked(const std::string &ownIbans) const {
    Flow::Input in;
    in.card = &transactionManager->getCardTransactions();
    in.ledger = &transactionManager->getTransactions();
    for (const auto &m: sheet_.getFlowMarks()) {
        Flow::Taught t;
        t.id = m.id;
        t.bankKey = m.bankKey;
        t.otherKey = m.otherKey;
        t.rejected = m.kind == "NONE";
        if (!t.rejected) Flow::kindFromToken(m.kind, t.kind);
        in.taught.push_back(std::move(t));
    }
    for (const auto &a: sheet_.getOwnAccounts()) {
        const Flow::OwnUse use = a.use == "INVEST" ? Flow::OwnUse::Invest
                                 : a.use == "CARD" ? Flow::OwnUse::Card
                                 : a.use == "NONE" ? Flow::OwnUse::NotMine : Flow::OwnUse::Own;
        in.ownAccounts[a.iban] = {use, a.label};
    }
    in.foundAccounts = sheet_.getFoundAccounts();
    in.depotNames = sheet_.depotNameMap();
    in.categoryOverrides = sheet_.overrideMap();
    in.aliases = sheet_.aliasMap();
    for (const auto &iban: TextUtil::splitRaw(ownIbans, '|'))
        if (!iban.empty()) in.ownAccounts[iban] = {};
    return in;
}

std::vector<SpendRow> DataHolder::spendRowsLocked() const {
    auto rows = Spending::rowsFrom(transactionManager->getCardTransactions(), false);
    auto bank = Flow::spendRows(flowInputLocked(""));
    rows.insert(rows.end(), std::make_move_iterator(bank.begin()), std::make_move_iterator(bank.end()));
    Spending::applyAliases(rows, sheet_.aliasMap());
    return rows;
}

double DataHolder::trackedAssetsLocked() {
    return transactionManager->getTotalValueOfAssetsIncludingBuffer() +
           Bank::total(Bank::accounts(transactionManager->getCardTransactions(), bankAnchorsLocked(), {}, countedDepotCashLocked()));
}

std::vector<std::string> DataHolder::wrapUpLocked(
        const std::vector<SpendRow> &rows, const std::map<std::string, SpendCategory> &overrides,
        int year, int month, const std::function<void(std::vector<std::string> &)> &budgetLines) {
    std::vector<std::string> out;
    const int prevYear = month == 1 ? year - 1 : year;
    const int prevMonth = month == 1 ? 12 : month - 1;
    double spent = 0.0;
    double prevSpent = 0.0;
    int payments = 0;
    for (const auto &r: rows) {
        if (r.year == year && r.month == month) {
            spent += r.eur;
            if (r.eur > 0.0) ++payments;
        } else if (r.year == prevYear && r.month == prevMonth) {
            prevSpent += r.eur;
        }
    }
    out.push_back("WSP;" + SheetSerde::formatCents(spent) + ";" + std::to_string(payments) + ";" + SheetSerde::formatCents(prevSpent));
    for (auto &line: Spending::byCategory(rows, overrides, year, month)) out.push_back(std::move(line));
    budgetLines(out);

    // The crypto side of the month from the wallet ledgers: money put into
    // purchases, rewards (valued at today's price, like the rewards card)
    // and each coin's net balance change.
    long double invested = 0.0L;
    double rewardsEur = 0.0;
    int rewards = 0;
    std::map<std::string, long double> moved;
    std::vector<std::string> skipped;
    std::set<std::string> unpricedRewards;
    for (const auto &[name, wallet]: transactionManager->getWallets()) {
        if (BaseTransaction::isFiatCurrency(name)) continue;
        const auto ledger = wallet.getLedger();
        const auto txs = wallet.getTransactions();
        if (ledger.size() != txs.size()) {
            // No per-row deltas (a restored wallet whose rebuild failed): its
            // month cannot be split out, so the figures leave it out - say so.
            const bool touched = std::any_of(txs.begin(), txs.end(), [&](const auto &tx) {
                const std::tm &d = tx.getTransactionData().transactionDate;
                return d.tm_year + 1900 == year && d.tm_mon + 1 == month;
            });
            if (touched) skipped.push_back(name);
            continue;
        }
        double price = 0.0;
        const bool priced = transactionManager->currentPrice(name, price);
        for (size_t i = 0; i < txs.size(); i++) {
            const std::tm &date = txs[i].getTransactionData().transactionDate;
            if (date.tm_year + 1900 != year || date.tm_mon + 1 != month) continue;
            moved[name] += ledger[i].balance;
            const TransactionType type = txs[i].getTransactionType();
            const bool migration = type == crypto_wallet_swap_debited || type == crypto_wallet_swap_credited;
            // A migration only carries the old coin's rewards over.
            if (ledger[i].bonus != 0.0L && !migration) {
                // A reward books its native value as "spent" too; it is
                // not money put in.
                ++rewards;
                if (priced) rewardsEur += static_cast<double>(ledger[i].bonus) * price;
                else unpricedRewards.insert(name);
            } else {
                invested += ledger[i].spent;
            }
        }
    }
    out.push_back("WCR;" + SheetSerde::formatCents(static_cast<double>(invested)) + ";" + SheetSerde::formatCents(rewardsEur) + ";" +
                  std::to_string(rewards));
    for (const auto &name: unpricedRewards) out.push_back("WUNP;" + name);
    for (const auto &[currency, delta]: moved) {
        if (delta == 0.0L) continue;
        out.push_back("WMV;" + currency + ";" + SheetSerde::formatDecimalSigned(static_cast<double>(delta)));
    }
    if (!skipped.empty()) {
        FileLog::w("DataHolder", "Wrap-up: " + std::to_string(skipped.size()) +
                                 " wallet(s) without a ledger left out of the month's crypto figures");
    }
    for (const auto &name: skipped) out.push_back("WSKIP;" + name);
    return out;
}

std::vector<std::string> DataHolder::budgetCheckLocked(const std::tm &today, bool &changed) {
    const std::string month = DateUtil::isoMonth(today.tm_year + 1900, today.tm_mon + 1);
    if (sheet_.pruneBudgetLatches(month)) changed = true;
    if (sheet_.getBudgets().empty()) return {};
    const auto rows = spendRowsLocked();
    const auto overrides = sheet_.overrideMap();
    std::vector<std::string> fired;
    for (const auto &b: sheet_.getBudgets()) {
        const double spent = Spending::spentIn(rows, overrides, b.category,
                                               today.tm_year + 1900, today.tm_mon + 1);
        const double percent = spent / b.limitEur * 100.0;
        const int level = percent >= 100.0 ? 100 : percent >= 80.0 ? 80 : 0;
        if (level == 0 || level <= sheet_.budgetLatch(b.id, month)) continue;
        sheet_.setBudgetLatch(b.id, month, level);
        changed = true;
        fired.push_back("FIRED;BUDGET;" + b.id + ";" + spendCategoryToken(b.category) + ";" +
                        std::to_string(level) + ";" + SheetSerde::formatCents(spent) + ";" +
                        SheetSerde::formatDecimal(b.limitEur));
    }
    return fired;
}

//! A raise older than this many days stays silent: the first pass after an
//! import would otherwise post every raise of the past years at once.
static constexpr long long kRaiseRecentDays = 45;

std::vector<std::string> DataHolder::raiseCheckLocked(const std::tm &today, bool &changed) {
    const long long day = DateUtil::epochDay(today);
    auto esc = [](const std::string &s) { return s.empty() ? std::string("-") : SheetSerde::escapeField(s); };
    std::vector<std::string> fired;
    for (const auto &m: Flow::mandates(flowInputLocked(""))) {
        if (!m.raised || day - m.lastDay > kRaiseRecentDays) continue;
        const std::string lastDay = DateUtil::isoDay(m.lastDay);
        if (sheet_.raiseLatch(m.creditor, m.mandate) == lastDay) continue;
        sheet_.setRaiseLatch(m.creditor, m.mandate, lastDay);
        changed = true;
        fired.push_back("FIRED;RAISE;" + esc(m.creditor) + ";" + esc(m.mandate) + ";" + esc(m.partner) + ";" +
                        SheetSerde::formatCents(static_cast<double>(m.prevCents) / 100.0) + ";" +
                        SheetSerde::formatCents(static_cast<double>(m.lastCents) / 100.0) + ";" + lastDay);
    }
    return fired;
}

std::vector<std::string> DataHolder::alertCheck() {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    if (!transactionManager) return {};
    bool stateChanged = false;
    std::vector<std::string> firedLines = sheet_.alertCheck(
            trackedAssetsLocked(),
            // The current-price lookup the automaton consumes: same
            // hierarchy as the valuation, held-scope only (a symbol the
            // core no longer holds has no price; the check must not
            // invent one).
            [&](const std::string &symbol, double &price) {
                return transactionManager->currentPrice(symbol, price);
            },
            SheetSerde::todayWallClock(), stateChanged, transactionManager->getUnpricedHeld().empty());
    for (auto &line: budgetCheckLocked(SheetSerde::todayWallClock(), stateChanged)) {
        firedLines.push_back(std::move(line));
    }
    for (auto &line: raiseCheckLocked(SheetSerde::todayWallClock(), stateChanged)) {
        firedLines.push_back(std::move(line));
    }
    if (stateChanged) {
        // A crossing (fire or disarm) is sheet state: persist it at
        // the worker cadence (the atomic write already exists).
        sheetAutoSave();
    }
    return firedLines;
}
