#include "DataHolder.h"
#include "BinaryUtil.h"

#include <chrono>
#include <string>

#include <algorithm>
#include <iterator>
#include <cmath>
#include <map>
#include <set>

#include "Bank.h"
#include "ExportCsv.h"
#include "Fire.h"
#include "FlowAnalysis.h"
#include "Tax.h"
#include "Depot.h"
#include "E1kv.h"
#include "Income.h"
#include "LookThrough.h"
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

std::vector<std::string> DataHolder::query(const std::string &q) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    const std::string head = q.substr(0, q.find(';'));
    const std::string arg = q.find(';') == std::string::npos ? "" : q.substr(q.find(';') + 1);
    if (head == "SHEETOF") {
        // "SHEETOF;<state file>": every line of the entries in that save, "SHEETOF" = of the live one.
        // Both written for today, so a line that differs was changed (a loan's balance follows the day).
        const std::tm asOf = SheetSerde::todayWallClock();
        BalanceSheet other;
        if (!arg.empty()) {
            TransactionManagerState state;
            if (BinaryUtil::readStateFile(arg, state) == 0) return {"UNREADABLE"};
            other.parse(state.balanceSheetText);
        }
        // Behind them the merchant keys: which entries are about one merchant is this core's rule alone.
        const BalanceSheet &asked = arg.empty() ? sheet_ : other;
        const std::string text = asked.serialize(asOf, true);
        std::vector<std::string> lines = text.empty() ? std::vector<std::string>() : TextUtil::splitRaw(text, '\n');
        for (auto &line: asked.merchantKeyLines()) lines.push_back(std::move(line));
        return lines;
    }
    if (head == "FXSET") {
        // Handed before a parse, so it works without a live core.
        std::vector<std::string> lines;
        for (auto &line: TextUtil::splitRaw(arg, '|'))
            if (!line.empty()) lines.push_back(std::move(line));
        return {std::to_string(TransactionParser::setFxRates(lines))};
    }
    if (!transactionManager) return {};
    if (head == "FXNEEDS") {
        // An unconverted row keeps its bare native currency code at the
        // head of the notes (a converted one reads "EUR (USD ...)"). A cash
        // row in that currency itself needs no rate.
        std::map<std::string, size_t> rows;
        for (const auto &tx: transactionManager->getTransactions()) {
            const std::string code = rowNotesCurrency(tx.getTransactionHash(), tx.getNotes());
            if (!code.empty() && code != "EUR" && tx.getCurrencyType() != code) ++rows[code];
        }
        // A bank or card row needs its rate too: the amount is no wallet of its own.
        for (const auto &tx: transactionManager->getCardTransactions()) {
            if (tx.getSource() != RowSourceTag::kBank && tx.getSource() != RowSourceTag::kCard &&
                tx.getSource() != RowSourceTag::kMapped) continue;
            const std::string code = leadingNotesCurrency(tx.getNotes());
            if (!code.empty() && code != "EUR") ++rows[code];
        }
        std::vector<std::string> out;
        for (const auto &[currency, n]: rows) out.push_back(currency + ";" + std::to_string(n));
        return out;
    }
    if (head == "OPEN") {
        // The wallets still holding something: a position sold to 0 keeps
        // its wallet (and ledger) but needs no price any more. A sale of the
        // whole position can leave a float residue, hence the tolerance.
        std::vector<std::string> out;
        for (const auto &[currency, wallet]: transactionManager->getWallets())
            if (std::fabs(static_cast<double>(wallet.getBalance())) > 1e-9) out.push_back(currency);
        return out;
    }
    if (head == "CATEGORIES") {
        std::vector<std::string> out;
        for (SpendCategory c: allSpendCategories()) out.emplace_back(spendCategoryToken(c));
        return out;
    }
    if (head == "SPENTBY" || head == "SPENTBYSUB") {
        // "SPENTBY;<cur|cur>" daily, "SPENTBYSUB;<windowSeconds>;<cur|cur>" per slot.
        int window = 0;
        std::string list = arg;
        if (head == "SPENTBYSUB") {
            const size_t cut = arg.find(';');
            if (cut == std::string::npos) return {};
            try {
                window = std::stoi(arg.substr(0, cut));
            } catch (...) {
                return {};
            }
            if (window <= 0) return {};
            list = arg.substr(cut + 1);
        }
        std::set<std::string> currencies;
        for (const auto &c: TextUtil::splitRaw(list, '|'))
            if (!c.empty()) currencies.insert(c);
        return transactionManager->getSpentSeriesOf(currencies, window);
    }
    const auto receivedMarks = [this] {
        std::vector<Tax::Received> received;
        for (const auto &r: sheet_.getReceivedMarks())
            received.push_back({r.coin, r.minute, r.amount, r.gift, r.basisEur, r.acqDay});
        return received;
    };
    const auto assetKinds = [this] {
        Tax::AssetKinds kinds;
        for (const auto &k: sheet_.getTaxAssetKinds()) Tax::assetKindOf(k.kind, kinds[k.isin]);
        return kinds;
    };
    if (head == "TAXNEEDS")
        return Tax::needs(transactionManager->getTaxRows(), SheetSerde::todayWallClock().tm_year + 1900,
                          receivedMarks(), assetKinds());
    if (head == "PAIDIN") {
        // "PAIDIN;<cur|cur>": the payments of SPENTBY without the sales.
        std::set<std::string> currencies;
        for (const auto &c: TextUtil::splitRaw(arg, '|'))
            if (!c.empty()) currencies.insert(c);
        return transactionManager->getPaidIn(currencies);
    }
    if (head == "PAYOUTS") {
        // "PAYOUTS": what each security paid, gross: "<day>;<ISIN>;<eur>".
        std::vector<std::string> out;
        for (const auto &r: Tax::income(transactionManager->getTaxRows(), "").rows) {
            if (r.tax || r.isin.empty() || r.gross == 0.0) continue;
            out.push_back(DateUtil::isoDay(DateUtil::epochDay(r.date)) + ";" + r.isin + ";" + SheetSerde::formatDecimalSigned(r.gross));
        }
        return out;
    }
    if (head == "INCOME") {
        // "INCOME;<prices>": the TAXNEEDS lines with their values, '|'-joined.
        const std::tm today = SheetSerde::todayWallClock();
        return Income::compute(Tax::income(transactionManager->getTaxRows(), arg),
                               DateUtil::epochDay(today));
    }
    if (head == "LOOKTHROUGH") {
        // "LOOKTHROUGH;<dimension>;<FC lines, '|'-joined>": the priced
        // wallets spread over the compositions, the manual splits first.
        const size_t cut = arg.find(';');
        const std::string dimension = arg.substr(0, cut);
        const std::string fetched = cut == std::string::npos ? std::string() : arg.substr(cut + 1);
        LookThrough::Compositions manual;
        for (const auto &s: sheet_.getFundSplits())
            for (const auto &[key, pct]: s.weights) manual[s.isin][s.dimension][key] += pct;
        return LookThrough::compute(dimension, transactionManager->getWalletValues(),
                                    LookThrough::parseFetched(fetched), manual, transactionManager->getUnpricedHeld());
    }
    if (head == "TAX" || head == "E1KV") {
        Tax::DeemedEntries deemed;
        for (const auto &d: sheet_.getDeemed()) deemed[{d.year, d.isin}] = Tax::Deemed(d.eur, d.day);
        std::map<int, double> foreignWht;
        for (const auto &t: sheet_.getForeignTax()) foreignWht[t.year] += t.eur;
        std::set<int> options, neuFirst;
        for (const auto &o: sheet_.getTaxOptions()) (o.kind == "NEUFIRST" ? neuFirst : options).insert(o.year);
        const auto lines = Tax::compute(transactionManager->getTaxRows(), arg, deemed, options, receivedMarks(),
                                        SheetSerde::todayWallClock().tm_year + 1900, neuFirst, assetKinds(), foreignWht);
        if (head == "TAX") return lines;
        return E1kv::compute(lines, foreignWht);
    }
    if (head == "BANK") {
        const auto &card = transactionManager->getCardTransactions();
        auto lines = Bank::lines(Bank::accounts(card, bankAnchorsLocked(), Flow::spentByAccount(flowInputLocked("")),
                                                countedDepotCashLocked()));
        // The card rows that are no bank rows: whether a card scope exists.
        const auto cardRows = std::count_if(card.begin(), card.end(), [](const BaseTransaction &tx) {
            return tx.getSource() != RowSourceTag::kBank;
        });
        lines.push_back("CARDROWS;" + std::to_string(cardRows));
        return lines;
    }
    // "DEPOTS": what each place holds, per coin.
    if (head == "DEPOTS") return Depot::lines(transactionManager->getWallets(), sheet_.depotNameMap());
    // "DEPOTROWS;<coin>;<depot>": the rows of a coin at one place, with their balance and money.
    if (head == "DEPOTROWS") {
        const auto f = SheetSerde::splitLine(arg);
        if (f.size() != 2) return {};
        return Depot::rowsAt(transactionManager->getWallets(), f[0], f[1], sheet_.depotNameMap());
    }
    // "DEPOTNAMES": every depot with the name it shows under.
    if (head == "DEPOTNAMES") return Depot::nameLines(transactionManager->getWallets(), sheet_.depotNameMap());
    // "FLOWBUYS;<YYYY-MM>;<YYYY-MM>;<depot>": what the period bought at a depot.
    if (head == "FLOWBUYS") {
        const auto f = SheetSerde::splitLine(arg);
        int y1 = 0, m1 = 0, y2 = 0, m2 = 0;
        if (f.size() != 3 || !Spending::parseMonth(f[0], y1, m1) || !Spending::parseMonth(f[1], y2, m2)) return {};
        return Depot::buys(transactionManager->getTransactions(), f[2], y1 * 12 + m1 - 1, y2 * 12 + m2 - 1,
                           sheet_.depotNameMap());
    }
    // "DEPOTCASH;<YYYY-MM>;<depot>": the entered balance of a depot and what is there at the month's end ("-" = before
    // its day), "DC;<id>;<account>;<day>;<eur>;<eur then|->;<counted in the net worth 0|1>"; one line per entry of a joined depot.
    if (head == "DEPOTCASH") {
        const auto f = SheetSerde::splitLine(arg);
        int y = 0, m = 0;
        if (f.size() != 2 || !Spending::parseMonth(f[0], y, m)) return {};
        std::vector<std::string> out;
        for (const auto &entry: sheet_.getBankBalances()) {
            const std::string key = Bank::depotOf(entry.account);
            if (key.empty() || Depot::named(key, sheet_.depotNameMap()) != f[1]) continue;
            bool booked = false;
            const auto cash = depotCashLocked(entry, booked);
            const auto then = Bank::cashAt(cash, f[0] + "-31");
            out.push_back("DC;" + entry.id + ";" + SheetSerde::escapeField(entry.account) + ";" + entry.day + ";" +
                    SheetSerde::formatCents(entry.eur) + ";" + (then ? SheetSerde::formatCents(*then) : "-") + ";" +
                    (!booked && !cash.moves.empty() ? "1" : "0"));
        }
        return out;
    }
    if (head == "SPLITCHECK") return transactionManager->getUnclearSplits();
    if (head == "SWAPIN") return transactionManager->getSwappedIn();
    if (head == "BANKSERIES")
        return Bank::series(transactionManager->getCardTransactions(), bankAnchorsLocked(), countedDepotCashLocked());
    // "FLOWS[;<iban|iban>]": the cash flows (the IBANs join the own accounts);
    // "FLOWCAND;<bankKey>": the rows that bank row may link to.
    if (head == "FLOWS") return Flow::lines(flowInputLocked(arg));
    // "OVERRIDES;<merchant>": the category entries of the merchant's group, "OVR;<id>".
    if (head == "OVERRIDES") {
        const auto merchant = SheetSerde::splitLine(arg);
        std::vector<std::string> out;
        if (merchant.empty() || merchant.front().empty()) return out;
        for (const auto &id: sheet_.overrideIdsOf(merchant.front())) out.push_back("OVR;" + id);
        return out;
    }
    if (head == "FLOWCAND") {
        const auto key = SheetSerde::splitLine(arg);
        return key.empty() ? std::vector<std::string>{} : Flow::candidates(flowInputLocked(""), key.front());
    }
    const auto aliases = sheet_.aliasMap();
    const auto rows = spendRowsLocked();
    const auto overrides = sheet_.overrideMap();
    if (head == "FIRE") {
        const std::tm today = SheetSerde::todayWallClock();
        return Fire::compute(sheet_.fireSettings(),
                             sheet_.investableNetWorth(trackedAssetsLocked(), today),
                             rows, arg, today, Flow::measured(flowInputLocked("")));
    }
    if (head == "MERGES") {
        // The group's shown name: the display text of any of its rows (a
        // merged group's rows all carry its newest text).
        std::map<std::string, std::string> names;
        for (const auto &r: rows) names.emplace(r.key, Spending::displayMerchant(r.merchant));
        std::vector<std::string> out;
        for (const auto &a: sheet_.getMerchantAliases()) {
            const std::string key = Spending::merchantKey(a.from);
            const auto group = aliases.find(key);
            const auto name = names.find(group == aliases.end() ? key : group->second);
            const std::string shown = name == names.end() ? a.to : name->second;
            // The side that joined: the group can bear the merged text's own name.
            const std::string &joined = Spending::displayMerchant(a.from) == shown ? a.to : a.from;
            out.push_back("MRG;" + a.id + ";" + SheetSerde::escapeField(joined) + ";" + SheetSerde::escapeField(shown));
        }
        return out;
    }
    if (head == "MONTHS") {
        std::set<std::string> months;
        for (const auto &r: rows) months.insert(DateUtil::isoMonth(r.year, r.month));
        return {months.rbegin(), months.rend()};
    }
    if (head == "SPENDDAYS") return Spending::daily(rows);
    if (head == "RECURRING") {
        const std::tm today = SheetSerde::todayWallClock();
        return Spending::recurring(rows, overrides,
                                   DateUtil::epochDay(today));
    }
    if (head == "HISTORY") {
        SpendCategory category = SpendCategory::Other;
        const bool all = arg == "ALL";
        if (!all && !spendCategoryFromToken(arg, category)) return {};
        auto out = Spending::history(rows, overrides, all, category);
        // The category's monthly budget, for the chart's limit line.
        for (const auto &b: sheet_.getBudgets()) {
            if (!all && b.category == category) out.push_back("LIM;" + SheetSerde::formatDecimal(b.limitEur));
        }
        return out;
    }
    int y = 0, m = 0;
    if (head == "MERCHANTS" && arg == "ALL") return Spending::merchants(rows, overrides, 0, 0);
    if (head == "SPEND" && arg == "ALL") return Spending::byCategory(rows, overrides, 0, 0);
    if (head == "MERCHANTROWS") {
        const auto merchant = SheetSerde::splitLine(arg);
        return merchant.empty() ? std::vector<std::string>{} : Spending::merchantRows(rows, merchant.front());
    }
    if (!Spending::parseMonth(arg, y, m)) return {};
    if (head == "SPEND") return Spending::byCategory(rows, overrides, y, m);
    if (head == "MERCHANTS") return Spending::merchants(rows, overrides, y, m);
    std::vector<SpendRow> bankRows;
    std::copy_if(rows.begin(), rows.end(), std::back_inserter(bankRows), [](const SpendRow &r) { return r.bank; });
    auto budgetLines = [&](std::vector<std::string> &out) {
        for (const auto &b: sheet_.getBudgets()) {
            const double spent = Spending::spentIn(rows, overrides, b.category, y, m);
            const double bank = Spending::spentIn(bankRows, overrides, b.category, y, m);
            out.push_back("BUD;" + b.id + ";" + spendCategoryToken(b.category) + ";" +
                          SheetSerde::formatDecimal(b.limitEur) + ";" + SheetSerde::formatCents(spent) + ";" +
                          SheetSerde::formatCents(spent / b.limitEur * 100.0) + ";" + SheetSerde::formatCents(bank));
        }
    };
    if (head == "BUDGETS") {
        std::vector<std::string> out;
        budgetLines(out);
        return out;
    }
    if (head == "WRAPUP") return wrapUpLocked(rows, overrides, y, m, budgetLines);
    return {};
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
            } else {
                invested += ledger[i].spent;
            }
        }
    }
    out.push_back("WCR;" + SheetSerde::formatCents(static_cast<double>(invested)) + ";" + SheetSerde::formatCents(rewardsEur) + ";" +
                  std::to_string(rewards));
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
