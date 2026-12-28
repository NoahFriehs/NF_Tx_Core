#include "Util/Text.h"
#include "library.h"
#include "FileLog.h"
#include "FlatexNote.h"
#include "DataHolder.h"
#include "Depot.h"
#include "MappedCsv.h"
#include "ParseBudget.h"
#include "Price/StaticPrices.h"
#include "ReturnMetrics.h"
#include "RowSource.h"
#include "TradeRepublic.h"
#include "TransactionParser.h"
#include "TransactionManager.h"
#include "TimeSpan.h"
#include <cstdlib>
#include <memory>

namespace {
// The core log's level for this process: every init re-applies it, so a
// switch made once (the app's debug setting, the tester's --log-level) holds.
int coreLogLevel = FileLog::kDebug;
} // namespace

bool init(const std::string &logFilePath, const std::string &loadDirPath) {

    FileLog::init(logFilePath, true, coreLogLevel);

    FileLog::i("library", "Initializing...");

    if (DataHolder::getInstance().isInitialized()) {
        FileLog::i("library", "Already initialized");
        return true;
    }

    auto transactionManager = std::make_unique<TransactionManager>();

    DataHolder::getInstance().setTransactionManager(std::move(transactionManager));
    if (!loadDirPath.empty() && DataHolder::getInstance().checkSavedData(loadDirPath)) {
        FileLog::i("library", "Saved data found, loading...");
        const bool usable = DataHolder::getInstance().loadData(loadDirPath);
        FileLog::i("library", usable ? "Done" : "The saved rows are not readable");
        return usable;
    }
    FileLog::i("library", "No saved data found");
    return false;
}

// A mapped import carries its profile as the first line; without one the
// built-in profiles are tried by the file's header.
static bool mappedInput(const std::vector<std::string> &data, MappedCsv::Profile &profile,
                        std::vector<std::string> &lines) {
    if (!data.empty() && data[0].rfind("MP;", 0) == 0) {
        if (!MappedCsv::fromLine(data[0], profile)) {
            FileLog::e("library", "Mapped import: the profile line is malformed");
            return false;
        }
        lines.assign(data.begin() + 1, data.end());
        return true;
    }
    const MappedCsv::Profile *builtin = MappedCsv::matchBuiltin(data);
    if (builtin == nullptr) {
        FileLog::e("library", "Mapped import: no profile given and no built-in profile matches");
        return false;
    }
    profile = *builtin;
    lines = data;
    return true;
}

namespace {

//! The user's own accounts the imported file names, for the cash flows.
void noteAccountsOf(int mode, const std::vector<std::string> &data) {
    if (mode == Mode::TradeRepublic) {
        if (!TrStatement::looksLikeCsv(data))
            DataHolder::getInstance().noteAccounts(RowSourceTag::kTradeRepublic, TrStatement::accountsOf(data));
    } else if (mode == Mode::Flatex) {
        if (const std::string account = FlatexNote::accountOf(data); !account.empty())
            DataHolder::getInstance().noteAccounts(RowSourceTag::kFlatex, {account});
    }
}

} // namespace

bool initWithData(const std::vector<std::string> &data, int mode,
                  const std::string &logFilePath, long long parseBudgetMs) {

    ParseBudget::setMs(parseBudgetMs);
    const ParseBudget::Release budgetRelease;

    FileLog::init(logFilePath, true, coreLogLevel);

    FileLog::i("library", "Initializing with data, with mode " + std::to_string(mode) + "...");

    FileLog::i("library", "Data size: " + std::to_string(data.size()));

    // init DataHolder
    DataHolder &dataHolder = DataHolder::getInstance();

    if (mode == Mode::OwnExport) {
        // A full state, not transactions to book: the rows go straight
        // into their wallets with the deltas they carry.
        auto restoredManager = std::make_unique<TransactionManager>();
        std::string sheetSection;
        const size_t restored = restoredManager->restoreOwnExport(data, sheetSection);
        if (!restoredManager->isReady()) {
            FileLog::e("library", "initWithData: not an export of this app");
            return false;
        }
        // A file with no rows and no sheet lines would replace the model
        // (and the next save) with nothing: keep the current one.
        if (restored == 0 && sheetSection.empty()) {
            FileLog::e("library", "initWithData: the export restores nothing, keeping the current model");
            return false;
        }
        dataHolder.setTransactionManager(std::move(restoredManager));
        dataHolder.restoreSheetSection(sheetSection);
        dataHolder.syncManual();
        return dataHolder.isInitialized();
    }

    if (mode == Mode::Custom) {
        MappedCsv::Profile profile;
        std::vector<std::string> lines;
        if (!mappedInput(data, profile, lines)) return false;
        auto mappedManager = std::make_unique<TransactionManager>();
        if (mappedManager->importMapped(lines, profile) == 0) {
            FileLog::e("library", "initWithData: no readable rows for the mapping profile " + profile.id);
            return false;
        }
        dataHolder.setTransactionManager(std::move(mappedManager));
        dataHolder.syncManual();
        return dataHolder.isInitialized();
    }

    if (mode == Mode::Flatex) {
        auto noteManager = std::make_unique<TransactionManager>();
        if (noteManager->importFlatex(data) == 0) {
            FileLog::e("library", "initWithData: no readable flatex trade confirmation");
            return false;
        }
        dataHolder.setTransactionManager(std::move(noteManager));
        noteAccountsOf(mode, data);
        dataHolder.syncManual();
        return dataHolder.isInitialized();
    }

    if (mode == Mode::TradeRepublic) {
        auto statementManager = std::make_unique<TransactionManager>();
        const size_t booked = statementManager->importTradeRepublic(data);
        if (booked == 0) {
            FileLog::e("library", "initWithData: no readable Trade Republic statement rows");
            return false;
        }
        dataHolder.setTransactionManager(std::move(statementManager));
        noteAccountsOf(mode, data);
        dataHolder.syncManual();
        return dataHolder.isInitialized();
    }

    TimeSpan timeSpan;
    timeSpan.start();

    if (data.empty()) {
        FileLog::e("library", "initWithData: the file is empty");
        return false;
    }
    // parseFromCsv data
    TransactionParser parser(data);
    try {
        parser.parseFromCsv(static_cast<Mode>(mode));
    } catch (std::exception &e) {
        FileLog::e("library", e.what());
        return false;
    }

    long double end = timeSpan.end();
    FileLog::i("library", "Parsing took " + std::to_string(end) + " milliseconds");
    // The budget is the parser's: the rows it did read are booked in full, and
    // the cut it reports stays readable.
    ParseBudget::setMs(0);

    if (parser.getTransactions().empty()) {
        // Zero parsable rows: a clean failure, the live model is untouched.
        FileLog::e("library",
                   "initWithData: no parsable rows (failed lines: " +
                   std::to_string(parser.getFailedLines()) + ")");
        return false;
    }

    auto transactionManager = std::make_unique<TransactionManager>();

    transactionManager->setFailedLines(parser.getFailedLines());
    transactionManager->setTransactions(parser.getTransactions(), static_cast<Mode>(mode));

    timeSpan.start();

    transactionManager->processTransactions();

    end = timeSpan.end();
    FileLog::i("library", "Processing took " + std::to_string(end) + " milliseconds");

    dataHolder.setTransactionManager(std::move(transactionManager));
    dataHolder.syncManual();

    // return true if successful
    return dataHolder.isInitialized();
}

bool appendWithData(const std::vector<std::string> &data, int mode,
                    const std::string &logFilePath, long long parseBudgetMs) {

    // The Kotlin side guarantees the init-then-append sequence on the
    // single core thread. getTransactionManager() would throw without an
    // initialized TM - a throw across this C boundary would terminate the
    // process, so check first and fail clean instead.
    DataHolder &dataHolder = DataHolder::getInstance();
    if (!dataHolder.isInitialized()) {
        FileLog::e("library", "appendWithData before init: nothing to append to");
        return false;
    }
    TransactionManager *transactionManager = dataHolder.getTransactionManager();

    FileLog::init(logFilePath, true, coreLogLevel);

    // Every route below runs under the caller's budget (the mapped and the
    // statement imports included).
    ParseBudget::setMs(parseBudgetMs);
    const ParseBudget::Release budgetRelease;

    if (mode == Mode::OwnExport) {
        // A restore replaces the whole state; it is never added on top.
        FileLog::e("library", "appendWithData: the app's own export can only start a model");
        return false;
    }
    if (mode == Mode::Custom) {
        MappedCsv::Profile profile;
        std::vector<std::string> lines;
        if (!mappedInput(data, profile, lines)) return false;
        const size_t skipsBefore = transactionManager->getDuplicateSkips();
        const size_t booked = transactionManager->importMapped(lines, profile);
        // A file whose rows were all booked by an earlier one is fine, even
        // with an unreadable line (a bank's summary row): the failed lines
        // are reported on the success path.
        return booked > 0 || transactionManager->getDuplicateSkips() > skipsBefore;
    }
    if (mode == Mode::Flatex) {
        const size_t booked = transactionManager->importFlatex(data);
        // A note an earlier file already booked is fine.
        const bool ok = booked > 0 || transactionManager->getFailedLines() == 0;
        if (ok) noteAccountsOf(mode, data);
        return ok;
    }
    if (mode == Mode::TradeRepublic) {
        const size_t skipsBefore = transactionManager->getDuplicateSkips();
        const size_t booked = transactionManager->importTradeRepublic(data);
        // A statement whose rows an earlier file booked, or whose days the
        // export covers, is fine, even with an unreadable line.
        const bool ok = booked > 0 || transactionManager->getDuplicateSkips() > skipsBefore ||
                        transactionManager->getCoveredRows() > 0 || transactionManager->getFailedLines() == 0;
        if (ok) noteAccountsOf(mode, data);
        return ok;
    }

    FileLog::i("library", "Appending data, with mode " + std::to_string(mode) + "...");
    FileLog::i("library", "Data size: " + std::to_string(data.size()));

    TimeSpan timeSpan;
    timeSpan.start();

    if (data.empty()) {
        FileLog::e("library", "appendWithData: the file is empty");
        return false;
    }
    // Same parser and budget contract as initWithData.
    TransactionParser parser(data);
    try {
        parser.parseFromCsv(static_cast<Mode>(mode));
    } catch (std::exception &e) {
        FileLog::e("library", e.what());
        return false;
    }

    long double end = timeSpan.end();
    FileLog::i("library", "Parsing took " + std::to_string(end) + " milliseconds");
    // The budget is the parser's: the rows it did read are booked in full, and
    // the cut it reports stays readable.
    ParseBudget::setMs(0);

    // This file's OWN failed-line count (the Kotlin side accumulates the
    // per-file counts along the sequence).
    transactionManager->setFailedLines(parser.getFailedLines());

    if (parser.getTransactions().empty()) {
        // Zero parsable rows: the same contract as initWithData's empty set
        // - a clean failure, the live model is untouched.
        FileLog::e("library",
                   "appendWithData: no parsable rows (failed lines: " +
                   std::to_string(parser.getFailedLines()) + ")");
        return false;
    }

    timeSpan.start();

    transactionManager->appendTransactions(parser.getTransactions(), static_cast<Mode>(mode));
    dataHolder.syncManual();

    end = timeSpan.end();
    FileLog::i("library", "Appending took " + std::to_string(end) + " milliseconds");

    FileLog::i("library",
               "Append finished: " + std::to_string(parser.getTransactions().size()) +
               " row(s) of this file, duplicates skipped so far: " +
               std::to_string(transactionManager->getDuplicateSkips()));
    return true;
}

std::vector<std::string> getCurrencies() {
    return DataHolder::getInstance().getTransactionManager()->getCurrencies();
}

void setPrice(const std::vector<double> &prices) {
    FileLog::i("library", "Setting prices and calculating wallet balances...");
    DataHolder::getInstance().getTransactionManager()->setPrices(prices);
    DataHolder::getInstance().getTransactionManager()->calculateWalletBalances();
    FileLog::i("library", "Done");
}

double getStaticPrice(const char *symbol) {
    // The canonical offline table (single source - the Kotlin price
    // chains are the only consumer and memoize the result). Stateless
    // read: no DataHolder / TransactionManager access, so it is safe
    // from any thread and needs no parse to have happened.
    if (symbol == nullptr) {
        return 0.0;
    }
    return StaticPrices::priceOf(symbol);
}

double getTotalMoneySpent() {
    return DataHolder::getInstance().getTransactionManager()->getTotalMoneySpent();
}

std::vector<std::string> getDailySeries() {
    return DataHolder::getInstance().getTransactionManager()->getDailySeries();
}

std::vector<std::string> getDailyWalletSeries() {
    return DataHolder::getInstance().getTransactionManager()->getDailyWalletSeries();
}

std::vector<std::string> getUncostedLegs() {
    return DataHolder::getInstance().getTransactionManager()->getUncostedLegs();
}

std::vector<std::string> getSubDailySpentSeries(int windowSeconds, long long fromEpoch) {
    return DataHolder::getInstance().getTransactionManager()
        ->getSubDailySpentSeries(windowSeconds, fromEpoch);
}

std::vector<std::string> getSubDailyWalletSeries(int windowSeconds, long long fromEpoch) {
    return DataHolder::getInstance().getTransactionManager()
        ->getSubDailyWalletSeries(windowSeconds, fromEpoch);
}

double getTotalValueOfAssets() {
    return DataHolder::getInstance().getTransactionManager()->getTotalValueOfAssets();
}

double getTotalBonus() {
    return DataHolder::getInstance().getTransactionManager()->getTotalBonus();
}

double getValueOfAssets(int walletId) {
    return DataHolder::getInstance().getTransactionManager()->getValueOfAssets(walletId);
}

double getBonus(int walletId) {
    return DataHolder::getInstance().getTransactionManager()->getTotalBonus(walletId);
}

double getMoneySpent(int walletId) {
    return DataHolder::getInstance().getTransactionManager()->getMoneySpent(walletId);
}

std::vector<std::string> getWalletsAsStrings() {
    // Regular + outside wallets: transactions may legally reference an
    // outside wallet's id, and the app resolves every row's wallet id
    // against this list, so the complete set must be exported.
    auto *tm = DataHolder::getInstance().getTransactionManager();
    const auto &wallets = tm->getWallets();
    const auto &outWallets = tm->getOutWallets();
    std::vector<std::string> vec;
    vec.reserve(wallets.size() + outWallets.size());
    for (const auto &wallet: wallets) {
        vec.emplace_back(wallet.second.getWalletData()->serializeToXml());
    }
    for (const auto &wallet: outWallets) {
        vec.emplace_back(wallet.second.getWalletData()->serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " wallets");
    return vec;
}

std::vector<std::string> getTransactionsAsStrings() {
    const auto &transactions = DataHolder::getInstance().getTransactionManager()->getTransactions();
    const auto names = DataHolder::getInstance().depotNames();
    std::vector<std::string> vec;
    vec.reserve(transactions.size());
    for (const auto &tx: transactions) {
        TransactionData data = tx.getTransactionData();
        data.depot = Depot::named(Depot::keyOf(data), names);
        vec.emplace_back(data.serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " transactions");
    return vec;
}

std::vector<std::string> getCardWalletsAsStrings() {
    const auto &wallets = DataHolder::getInstance().getTransactionManager()->getCardWallets();
    std::vector<std::string> vec;
    vec.reserve(wallets.size());
    for (const auto &wallet: wallets) {
        vec.emplace_back(wallet.second.getWalletData()->serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " card wallets");
    return vec;
}

std::vector<std::string> getCardTransactionsAsStrings() {
    const auto &transactions = DataHolder::getInstance().getTransactionManager()->getCardTransactions();
    std::vector<std::string> vec;
    vec.reserve(transactions.size());
    for (const auto &tx: transactions) {
        vec.emplace_back(tx.getTransactionData().serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " card transactions");
    return vec;
}

double getTotalMoneySpentCard() {
    return DataHolder::getInstance().getTransactionManager()->getTotalMoneySpentCard();
}

double getTotalValueOfAssetsCard() {
    return DataHolder::getInstance().getTransactionManager()->getTotalValueOfAssetsCard();
}

double getTotalBonusCard() {
    return DataHolder::getInstance().getTransactionManager()->getTotalBonusCard();
}

std::string getWalletAsString(int walletId) {
    auto wallet = DataHolder::getInstance().getTransactionManager()->getWallet(walletId);
    if (wallet == nullptr) {
        wallet = DataHolder::getInstance().getTransactionManager()->getCardWallet(walletId);
    }
    if (wallet == nullptr) return "";
    return wallet->getWalletData()->serializeToXml();
}

bool save(const std::string &filePath) {
    return DataHolder::getInstance().saveData(filePath);
}

void loadData(const std::string &dirPath) {
    DataHolder::getInstance().loadData(dirPath);
}

void calculateBalances() {
    DataHolder::getInstance().getTransactionManager()->calculateWalletBalances();
    // The restore sequence (set*Data) ends here: re-mirror the manual rows
    // when it replaced them (every post runs this - no renumbering).
    DataHolder::getInstance().syncManualIfStale();
    DataHolder::getInstance().recordSheetValue();
}

void setWalletData(const std::vector<std::string> &data) {
    std::vector<WalletData> vec;
    for (auto &wallet: data) {
        WalletData walletData;
        WalletData::deserializeFromXml(wallet, walletData);
        vec.emplace_back(walletData);
    }
    DataHolder::getInstance().getTransactionManager()->setWalletData(vec);
}

void setCardWalletData(const std::vector<std::string> &data) {
    std::vector<WalletData> vec;
    for (auto &wallet: data) {
        WalletData walletData;
        WalletData::deserializeFromXml(wallet, walletData);
        vec.emplace_back(walletData);
    }
    DataHolder::getInstance().getTransactionManager()->setCardWalletData(vec);
}

void setTransactionData(const std::vector<std::string> &data) {
    std::vector<TransactionData> vec;
    for (auto &tx: data) {
        TransactionData txData;
        txData.deserializeFromXml(tx);
        vec.emplace_back(txData);
    }
    DataHolder::getInstance().getTransactionManager()->setTransactionData(vec);
}

void setCardTransactionData(const std::vector<std::string> &data) {
    std::vector<TransactionData> vec;
    for (auto &tx: data) {
        TransactionData txData;
        txData.deserializeFromXml(tx);
        vec.emplace_back(txData);
    }
    DataHolder::getInstance().getTransactionManager()->setCardTransactionData(vec);
}

void clearAll() {
    DataHolder::getInstance().getTransactionManager()->clearAll();
}

int getActiveModes() {
    return DataHolder::getInstance().getTransactionManager()->getActiveModes();
}

// The user-owned balance sheet (see BalanceSheet.h for the line contract;
// the sheet itself lives in the DataHolder, the manager is the save
// transport). The sheet is USER data, not import state: the operations
// need a manager instance (created by the app's startup init) but NOT an
// import, so the holder-level methods - which guard themselves and never
// throw across this C boundary - are called directly, without the
// isInitialized() check appendWithData's kind uses.
bool sheetSet(const std::string &line) {
    return DataHolder::getInstance().sheetSet(line);
}

bool sheetDelete(const std::string &kindId) {
    return DataHolder::getInstance().sheetDelete(kindId);
}

void sheetClear() {
    DataHolder::getInstance().sheetClear();
}

std::vector<std::string> sheetList(const std::string &kind) {
    return DataHolder::getInstance().sheetList(kind);
}

std::vector<std::string> sheetSnapshot() {
    return DataHolder::getInstance().sheetSnapshot();
}

std::string exportCsv() {
    return DataHolder::getInstance().exportCsv();
}

std::vector<std::string> alertCheck() {
    return DataHolder::getInstance().alertCheck();
}

// Pure stateless math over the caller's lines - no live core needed, so
// this is safe to call before any init (like the budget cut accessors).
std::string computeReturns(const std::string &series) {
    return ReturnMetrics::compute(series);
}

int detectMode(const std::vector<std::string> &lines) {
    const int mode = TransactionParser::detectMode(lines);
    // The known families win over a built-in profile's header match.
    if (mode < 0 && MappedCsv::matchBuiltin(lines) != nullptr) return Mode::Custom;
    return mode;
}

std::vector<std::string> previewMapped(const std::vector<std::string> &lines, const std::string &profileLine) {
    MappedCsv::Profile profile;
    if (!MappedCsv::fromLine(profileLine, profile)) return {"BAD"};
    return MappedCsv::preview(lines, profile, 20);
}

std::vector<std::string> mappedBuiltins() {
    std::vector<std::string> out;
    for (const auto &profile: MappedCsv::builtins()) out.push_back(MappedCsv::toLine(profile));
    return out;
}

std::vector<std::string> coreQuery(const std::string &query) {
    // "LOGLEVEL" reads, "LOGLEVEL;<2-6>" sets the core log's level (2 =
    // VERBOSE adds the per-merchant recurring verdicts - merchant names and
    // amounts, so only debug builds and the tester offer it).
    if (query == "LOGLEVEL" || query.rfind("LOGLEVEL;", 0) == 0) {
        if (query.size() > 9) {
            const std::string arg = query.substr(9);
            if (arg.size() == 1 && arg[0] >= '0' + FileLog::kVerbose && arg[0] <= '0' + FileLog::kError) {
                coreLogLevel = arg[0] - '0';
                FileLog::setMaxLogLevel(coreLogLevel);
            }
        }
        return {std::to_string(coreLogLevel)};
    }
    // "KEEP;0" = write neither saves nor the log from now on, "KEEP;1" = again.
    if (query == "KEEP;0" || query == "KEEP;1") {
        const bool on = query.back() == '1';
        TransactionManager::setKeepOnDisk(on);
        FileLog::setToFile(on);
        return {on ? "1" : "0"};
    }
    // "CONSOLE;0" = no log line to standard output, "CONSOLE;1" = again.
    if (query == "CONSOLE;0" || query == "CONSOLE;1") {
        FileLog::setToConsole(query.back() == '1');
        return {std::string(1, query.back())};
    }
    if (query.rfind("SHEETNOT;", 0) == 0) {
        // "SHEETNOT;<epoch ms>;<kind>;<key>": the entry is not wanted here; what [key] stands for only the asker knows.
        const std::vector<std::string> f = TextUtil::splitRaw(query, ';');
        if (f.size() != 4) return {"0"};
        return {DataHolder::getInstance().sheetUnwanted(f[2], f[3], std::strtoll(f[1].c_str(), nullptr, 10)) ? "1" : "0"};
    }
    if (query.rfind("SHEETPUT;", 0) == 0) {
        // "SHEETPUT;<epoch ms>;<line>": sheetSet with the time another device changed the entry at, 0 = not known.
        const size_t at = query.find(';', 9);
        if (at == std::string::npos) return {"0"};
        const long long ms = std::strtoll(query.substr(9, at - 9).c_str(), nullptr, 10);
        return {DataHolder::getInstance().sheetPut(query.substr(at + 1), ms) ? "1" : "0"};
    }
    return DataHolder::getInstance().query(query);
}

// Plain-C callers get no exception: no live core reads as "nothing known".
int getFailedLines(void) {
    try {
        return static_cast<int>(DataHolder::getInstance().getTransactionManager()->getFailedLines());
    } catch (...) {
        return -1;
    }
}

long long getDuplicateSkips(void) {
    try {
        return static_cast<long long>(
                DataHolder::getInstance().getTransactionManager()->getDuplicateSkips());
    } catch (...) {
        return 0;
    }
}

// The cut result is per-thread state of ParseBudget - no live manager is
// needed, so these are safe to call before any init (they report the not-cut
// defaults then).
int lastParseBudgetCut(void) {
    return ParseBudget::wasCut() ? 1 : 0;
}

int lastParseUnprocessedRows(void) {
    return ParseBudget::unprocessedRows();
}
