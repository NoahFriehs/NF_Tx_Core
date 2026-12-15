#include "library.h"
#include "FileLog.h"
#include "DataHolder.h"
#include "MappedCsv.h"
#include "Price/StaticPrices.h"
#include "ReturnMetrics.h"
#include "TransactionParser.h"
#include "TransactionManager.h"
#include "TimeSpan.h"
#include <memory>

namespace {
// The core log's level for this process: every init re-applies it, so a
// switch made once (the app's debug setting, the tester's --log-level) holds.
int coreLogLevel = FileLog::LOG_DEBUG;
} // namespace

bool init(const std::string &logFilePath, const std::string &loadDirPath) {

    FileLog::init(logFilePath, true, coreLogLevel);

    FileLog::i("library", "Initializing...");

    if (DataHolder::GetInstance().isInitialized()) {
        FileLog::i("library", "Already initialized");
        return true;
    }

    auto transactionManager = std::make_unique<TransactionManager>();

    DataHolder::GetInstance().SetTransactionManager(std::move(transactionManager));
    if (!loadDirPath.empty() && DataHolder::GetInstance().checkSavedData(loadDirPath)) {
        FileLog::i("library", "Saved data found, loading...");
        DataHolder::GetInstance().loadData(loadDirPath);
        FileLog::i("library", "Done");
        return true;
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
// Releases the parse budget however the call ends (an early return or a
// throw), so a later call never runs against this call's deadline. The
// release keeps the cut flags readable.
struct ParseBudgetRelease {
    ~ParseBudgetRelease() { TransactionManager::setParseBudgetMs(0); }
};
} // namespace

bool initWithData(const std::vector<std::string> &data, int mode,
                  const std::string &logFilePath, long long parseBudgetMs) {

    TransactionManager::setParseBudgetMs(parseBudgetMs);
    const ParseBudgetRelease budgetRelease;

    FileLog::init(logFilePath, true, coreLogLevel);

    FileLog::i("library", "Initializing with data, with mode " + std::to_string(mode) + "...");

    FileLog::i("library", "Data size: " + std::to_string(data.size()));

    // init DataHolder
    DataHolder &dataHolder = DataHolder::GetInstance();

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
        dataHolder.SetTransactionManager(std::move(restoredManager));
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
        dataHolder.SetTransactionManager(std::move(mappedManager));
        dataHolder.syncManual();
        return dataHolder.isInitialized();
    }

    if (mode == Mode::Flatex) {
        auto noteManager = std::make_unique<TransactionManager>();
        if (noteManager->importFlatex(data) == 0) {
            FileLog::e("library", "initWithData: no readable flatex trade confirmation");
            return false;
        }
        dataHolder.SetTransactionManager(std::move(noteManager));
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
        dataHolder.SetTransactionManager(std::move(statementManager));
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

    dataHolder.SetTransactionManager(std::move(transactionManager));
    dataHolder.syncManual();

    // return true if successful
    return dataHolder.isInitialized();
}

bool appendWithData(const std::vector<std::string> &data, int mode,
                    const std::string &logFilePath, long long parseBudgetMs) {

    // The Kotlin side guarantees the init-then-append sequence on the
    // single core thread. GetTransactionManager() would throw without an
    // initialized TM - a throw across this C boundary would terminate the
    // process, so check first and fail clean instead.
    DataHolder &dataHolder = DataHolder::GetInstance();
    if (!dataHolder.isInitialized()) {
        FileLog::e("library", "appendWithData before init: nothing to append to");
        return false;
    }
    TransactionManager *transactionManager = dataHolder.GetTransactionManager();

    FileLog::init(logFilePath, true, coreLogLevel);

    // Every route below runs under the caller's budget (the mapped and the
    // statement imports included).
    TransactionManager::setParseBudgetMs(parseBudgetMs);
    const ParseBudgetRelease budgetRelease;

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
        return booked > 0 || transactionManager->getFailedLines() == 0;
    }
    if (mode == Mode::TradeRepublic) {
        const size_t skipsBefore = transactionManager->getDuplicateSkips();
        const size_t booked = transactionManager->importTradeRepublic(data);
        // A statement whose rows were all booked by an earlier one is fine,
        // even with an unreadable line.
        return booked > 0 || transactionManager->getDuplicateSkips() > skipsBefore ||
               transactionManager->getFailedLines() == 0;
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
    return DataHolder::GetInstance().GetTransactionManager()->getCurrencies();
}

void setPrice(const std::vector<double> &prices) {
    FileLog::i("library", "Setting prices and calculating wallet balances...");
    DataHolder::GetInstance().GetTransactionManager()->setPrices(prices);
    DataHolder::GetInstance().GetTransactionManager()->calculateWalletBalances();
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
    StaticPrices table;
    auto it = table.prices.find(symbol);
    return it != table.prices.end() ? it->second : 0.0;
}

double getTotalMoneySpent() {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalMoneySpent();
}

std::vector<std::string> getDailySeries() {
    return DataHolder::GetInstance().GetTransactionManager()->getDailySeries();
}

std::vector<std::string> getDailyWalletSeries() {
    return DataHolder::GetInstance().GetTransactionManager()->getDailyWalletSeries();
}

std::vector<std::string> getUncostedLegs() {
    return DataHolder::GetInstance().GetTransactionManager()->getUncostedLegs();
}

std::vector<std::string> getSubDailySpentSeries(int windowSeconds, long long fromEpoch) {
    return DataHolder::GetInstance().GetTransactionManager()
        ->getSubDailySpentSeries(windowSeconds, fromEpoch);
}

std::vector<std::string> getSubDailyWalletSeries(int windowSeconds, long long fromEpoch) {
    return DataHolder::GetInstance().GetTransactionManager()
        ->getSubDailyWalletSeries(windowSeconds, fromEpoch);
}

double getTotalValueOfAssets() {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalValueOfAssets();
}

double getTotalBonus() {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalBonus();
}

double getValueOfAssets(int walletId) {
    return DataHolder::GetInstance().GetTransactionManager()->getValueOfAssets(walletId);
}

double getBonus(int walletId) {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalBonus(walletId);
}

double getMoneySpent(int walletId) {
    return DataHolder::GetInstance().GetTransactionManager()->getMoneySpent(walletId);
}

std::vector<std::string> getWalletsAsStrings() {
    // Regular + outside wallets: transactions may legally reference an
    // outside wallet's id, and the app resolves every row's wallet id
    // against this list, so the complete set must be exported.
    auto *tm = DataHolder::GetInstance().GetTransactionManager();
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
    const auto &transactions = DataHolder::GetInstance().GetTransactionManager()->getTransactions();
    std::vector<std::string> vec;
    vec.reserve(transactions.size());
    for (const auto &tx: transactions) {
        vec.emplace_back(tx.getTransactionData().serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " transactions");
    return vec;
}

std::vector<std::string> getCardWalletsAsStrings() {
    const auto &wallets = DataHolder::GetInstance().GetTransactionManager()->getCardWallets();
    std::vector<std::string> vec;
    vec.reserve(wallets.size());
    for (const auto &wallet: wallets) {
        vec.emplace_back(wallet.second.getWalletData()->serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " card wallets");
    return vec;
}

std::vector<std::string> getCardTransactionsAsStrings() {
    const auto &transactions = DataHolder::GetInstance().GetTransactionManager()->getCardTransactions();
    std::vector<std::string> vec;
    vec.reserve(transactions.size());
    for (const auto &tx: transactions) {
        vec.emplace_back(tx.getTransactionData().serializeToXml());
    }
    FileLog::i("library", "Returning " + std::to_string(vec.size()) + " card transactions");
    return vec;
}

double getTotalMoneySpentCard() {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalMoneySpentCard();
}

double getTotalValueOfAssetsCard() {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalValueOfAssetsCard();
}

double getTotalBonusCard() {
    return DataHolder::GetInstance().GetTransactionManager()->getTotalBonusCard();
}

std::string getWalletAsString(int walletId) {
    auto wallet = DataHolder::GetInstance().GetTransactionManager()->getWallet(walletId);
    if (wallet == nullptr) {
        wallet = DataHolder::GetInstance().GetTransactionManager()->getCardWallet(walletId);
    }
    if (wallet == nullptr) return "";
    return wallet->getWalletData()->serializeToXml();
}

bool save(const std::string &filePath) {
    return DataHolder::GetInstance().saveData(filePath);
}

void loadData(const std::string &dirPath) {
    DataHolder::GetInstance().loadData(dirPath);
}

void calculateBalances() {
    DataHolder::GetInstance().GetTransactionManager()->calculateWalletBalances();
    // The restore sequence (set*Data) ends here: re-mirror the manual rows
    // when it replaced them (every post runs this - no renumbering).
    DataHolder::GetInstance().syncManualIfStale();
    DataHolder::GetInstance().recordSheetValue();
}

void setWalletData(const std::vector<std::string> &data) {
    std::vector<WalletData> vec;
    for (auto &wallet: data) {
        WalletData walletData;
        WalletData::deserializeFromXml(wallet, walletData);
        vec.emplace_back(walletData);
    }
    DataHolder::GetInstance().GetTransactionManager()->setWalletData(vec);
}

void setCardWalletData(const std::vector<std::string> &data) {
    std::vector<WalletData> vec;
    for (auto &wallet: data) {
        WalletData walletData;
        WalletData::deserializeFromXml(wallet, walletData);
        vec.emplace_back(walletData);
    }
    DataHolder::GetInstance().GetTransactionManager()->setCardWalletData(vec);
}

void setTransactionData(const std::vector<std::string> &data) {
    std::vector<TransactionData> vec;
    for (auto &tx: data) {
        TransactionData txData;
        txData.deserializeFromXml(tx);
        vec.emplace_back(txData);
    }
    DataHolder::GetInstance().GetTransactionManager()->setTransactionData(vec);
}

void setCardTransactionData(const std::vector<std::string> &data) {
    std::vector<TransactionData> vec;
    for (auto &tx: data) {
        TransactionData txData;
        txData.deserializeFromXml(tx);
        vec.emplace_back(txData);
    }
    DataHolder::GetInstance().GetTransactionManager()->setCardTransactionData(vec);
}

void clearAll() {
    DataHolder::GetInstance().GetTransactionManager()->clearAll();
}

int getActiveModes() {
    return DataHolder::GetInstance().GetTransactionManager()->getActiveModes();
}

// The user-owned balance sheet (see BalanceSheet.h for the line contract;
// the sheet itself lives in the DataHolder, the manager is the save
// transport). The sheet is USER data, not import state: the operations
// need a manager instance (created by the app's startup init) but NOT an
// import, so the holder-level methods - which guard themselves and never
// throw across this C boundary - are called directly, without the
// isInitialized() check appendWithData's kind uses.
bool sheetSet(const std::string &line) {
    return DataHolder::GetInstance().sheetSet(line);
}

bool sheetDelete(const std::string &kindId) {
    return DataHolder::GetInstance().sheetDelete(kindId);
}

void sheetClear() {
    DataHolder::GetInstance().sheetClear();
}

std::vector<std::string> sheetList(const std::string &kind) {
    return DataHolder::GetInstance().sheetList(kind);
}

std::vector<std::string> sheetSnapshot() {
    return DataHolder::GetInstance().sheetSnapshot();
}

std::string exportCsv() {
    return DataHolder::GetInstance().exportCsv();
}

std::vector<std::string> alertCheck() {
    return DataHolder::GetInstance().alertCheck();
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

// The cut result is per-thread state on TransactionManager itself - no live
// manager is needed, so these are safe to call before any init (they report
// the not-cut defaults then).
std::vector<std::string> coreQuery(const std::string &query) {
    // "LOGLEVEL" reads, "LOGLEVEL;<2-6>" sets the core log's level (2 =
    // VERBOSE adds the per-merchant recurring verdicts - merchant names and
    // amounts, so only debug builds and the tester offer it).
    if (query == "LOGLEVEL" || query.rfind("LOGLEVEL;", 0) == 0) {
        if (query.size() > 9) {
            const std::string arg = query.substr(9);
            if (arg.size() == 1 && arg[0] >= '0' + FileLog::LOG_VERBOSE && arg[0] <= '0' + FileLog::LOG_ERROR) {
                coreLogLevel = arg[0] - '0';
                FileLog::setMaxLogLevel(coreLogLevel);
            }
        }
        return {std::to_string(coreLogLevel)};
    }
    return DataHolder::GetInstance().query(query);
}

int lastParseBudgetCut(void) {
    return TransactionManager::wasLastParseCutByBudget() ? 1 : 0;
}

int lastParseUnprocessedRows(void) {
    return TransactionManager::lastParseUnprocessedRows();
}
