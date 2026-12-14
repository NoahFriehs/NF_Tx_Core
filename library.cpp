#include "library.h"
#include "FileLog.h"
#include "DataHolder.h"
#include "MappedCsv.h"
#include "Price/StaticPrices.h"
#include "ReturnMetrics.h"
#include "TransactionParser.h"
#include "TransactionManager.h"
#include "TimeSpan.h"
#include "Util/Utf16.h"
#include <memory>

#ifdef __ANDROID__
#include <jni.h>
#endif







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

#ifdef __ANDROID__

namespace {

// A jstring read as standard UTF-8 (via UTF-16: the JNI "UTF" calls use
// Modified UTF-8, which splits a 4-byte character into two surrogates).
struct ScopedUtfChars {
    bool present;
    std::string text;

    ScopedUtfChars(JNIEnv *env, jstring string) : present(false) {
        if (env == nullptr || string == nullptr) return;
        const jsize length = env->GetStringLength(string);
        const jchar *chars = env->GetStringChars(string, nullptr);
        if (chars == nullptr) return;
        text = utf16ToUtf8(reinterpret_cast<const char16_t *>(chars), static_cast<size_t>(length));
        env->ReleaseStringChars(string, chars);
        present = true;
    }

    explicit operator bool() const { return present; }

    std::string value() const { return text; }
};

// A java.lang.String from standard UTF-8 (the counterpart of ScopedUtfChars).
jstring newJString(JNIEnv *env, const std::string &utf8) {
    const std::u16string utf16 = utf8ToUtf16(utf8);
    return env->NewString(reinterpret_cast<const jchar *>(utf16.data()), static_cast<jsize>(utf16.size()));
}

// Build a java.lang.String[] from std::string values, releasing every
// temporary local reference (including the per-element jstrings) as we go.
jobjectArray stringsToJArray(JNIEnv *env, const std::vector<std::string> &values) {
    jclass stringClass = env->FindClass("java/lang/String");
    if (stringClass == nullptr) return nullptr;
    auto result = env->NewObjectArray(static_cast<jsize>(values.size()), stringClass, nullptr);
    env->DeleteLocalRef(stringClass);
    if (result == nullptr) return nullptr;
    for (size_t i = 0; i < values.size(); i++) {
        jstring value = newJString(env, values[i]);
        if (value == nullptr) break;
        env->SetObjectArrayElement(result, static_cast<jsize>(i), value);
        env->DeleteLocalRef(value);
    }
    return result;
}

// Read a java.lang.String[] into std::vector<std::string>.
// The chars are read and released (in the inner scope) while the element's
// local reference is still valid - deleting it first makes the release
// touch a popped reference and the runtime aborts.
bool jArrayToStrings(JNIEnv *env, jobjectArray array, std::vector<std::string> &out) {
    if (array == nullptr) return false;
    jsize len = env->GetArrayLength(array);
    out.reserve(static_cast<size_t>(len));
    for (jsize i = 0; i < len; i++) {
        auto element = env->GetObjectArrayElement(array, i);
        if (element == nullptr) continue;
        {
            ScopedUtfChars utf(env, (jstring) element);
            if (utf) out.emplace_back(utf.value());
        }
        env->DeleteLocalRef(element);
    }
    return true;
}

// Read a boxed Double[] (java.lang.Double elements) into std::vector<double>.
bool jArrayToDoubles(JNIEnv *env, jobjectArray array, std::vector<double> &out) {
    if (array == nullptr) return false;
    jsize len = env->GetArrayLength(array);
    out.reserve(static_cast<size_t>(len));
    for (jsize i = 0; i < len; i++) {
        auto element = env->GetObjectArrayElement(array, i);
        if (element == nullptr) continue;
        jclass clazz = env->GetObjectClass(element);
        jmethodID doubleValue =
                clazz != nullptr ? env->GetMethodID(clazz, "doubleValue", "()D") : nullptr;
        if (doubleValue != nullptr) {
            out.push_back(env->CallDoubleMethod(element, doubleValue));
            if (env->ExceptionCheck()) env->ExceptionClear();
        }
        if (clazz != nullptr) env->DeleteLocalRef(clazz);
        env->DeleteLocalRef(element);
    }
    return true;
}

} // namespace


extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_init(JNIEnv *env, jobject,
                                                            jstring path,
                                                            jstring loadDirPath) {
    try {
        ScopedUtfChars pathChars(env, path);
        ScopedUtfChars loadDirChars(env, loadDirPath);
        if (!pathChars || !loadDirChars) return JNI_FALSE;
        return init(pathChars.value(), loadDirChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI init failed: " + std::string(e.what()));
        return JNI_FALSE;
    } catch (...) {
        FileLog::e("library", "JNI init failed: unknown error");
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_detectMode(JNIEnv *env, jobject,
                                                                  jobjectArray lines) {
    try {
        std::vector<std::string> head;
        if (!jArrayToStrings(env, lines, head)) return -1;
        return detectMode(head);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI detectMode failed: " + std::string(e.what()));
        return -1;
    } catch (...) {
        FileLog::e("library", "JNI detectMode failed: unknown error");
        return -1;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_initWithData(JNIEnv *env, jobject,
                                                                    jobjectArray data,
                                                                    jint, jint mode,
                                                                    jstring path,
                                                                    jlong parseBudgetMs) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return JNI_FALSE;
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return JNI_FALSE;
        return initWithData(lines, mode, pathChars.value(), parseBudgetMs) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI initWithData failed: " + std::string(e.what()));
        return JNI_FALSE;
    } catch (...) {
        FileLog::e("library", "JNI initWithData failed: unknown error");
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_appendWithData(JNIEnv *env, jobject,
                                                                      jobjectArray data,
                                                                      jint, jint mode,
                                                                      jstring path,
                                                                      jlong parseBudgetMs) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return JNI_FALSE;
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return JNI_FALSE;
        return appendWithData(lines, mode, pathChars.value(), parseBudgetMs)
                ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI appendWithData failed: " + std::string(e.what()));
        return JNI_FALSE;
    } catch (...) {
        FileLog::e("library", "JNI appendWithData failed: unknown error");
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getCurrencies(JNIEnv *env, jobject) {
    try {
        return stringsToJArray(env, getCurrencies());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getCurrencies failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setPrice(JNIEnv *env, jobject,
                                                                jobjectArray prices) {
    try {
        std::vector<double> values;
        if (!jArrayToDoubles(env, prices, values)) return;
        setPrice(values);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setPrice failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalMoneySpent(JNIEnv *, jobject) {
    try {
        return getTotalMoneySpent();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalMoneySpent failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getDailySeries(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, getDailySeries());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getDailySeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getDailyWalletSeries(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, getDailyWalletSeries());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getDailyWalletSeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getUncostedLegs(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, getUncostedLegs());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getUncostedLegs failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getSubDailySpentSeries(
        JNIEnv *env, jclass, jint windowSeconds, jlong fromEpoch) {
    try {
        return stringsToJArray(env, getSubDailySpentSeries(windowSeconds, fromEpoch));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getSubDailySpentSeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getSubDailyWalletSeries(
        JNIEnv *env, jclass, jint windowSeconds, jlong fromEpoch) {
    try {
        return stringsToJArray(env, getSubDailyWalletSeries(windowSeconds, fromEpoch));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getSubDailyWalletSeries failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalMoneySpentCard(JNIEnv *,
                                                                              jobject) {
    try {
        return getTotalMoneySpentCard();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalMoneySpentCard failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getValueOfAssets(JNIEnv *, jobject) {
    try {
        return getTotalValueOfAssets();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getValueOfAssets failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalBonus(JNIEnv *, jobject) {
    try {
        return getTotalBonus();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalBonus failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jlong JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getDuplicateSkips(JNIEnv *, jobject) {
    try {
        return static_cast<jlong>(
                DataHolder::GetInstance().GetTransactionManager()->getDuplicateSkips());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getDuplicateSkips failed: " + std::string(e.what()));
        return 0;
    } catch (...) {
        FileLog::e("library", "JNI getDuplicateSkips failed: unknown error");
        return 0;
    }
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getFailedLines(JNIEnv *, jobject) {
    try {
        return static_cast<jint>(
                DataHolder::GetInstance().GetTransactionManager()->getFailedLines());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getFailedLines failed: " + std::string(e.what()));
        return -1;
    } catch (...) {
        FileLog::e("library", "JNI getFailedLines failed: unknown error");
        return -1;
    }
}

// The last-parse cut state: static per-thread state, cannot throw (the JNI
// functions delegate to the plain-C accessors above, one implementation).
extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_wasLastParseBudgetCut(JNIEnv *, jobject) {
    return lastParseBudgetCut() ? JNI_TRUE : JNI_FALSE;
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getLastParseUnprocessedRows(
        JNIEnv *, jobject) {
    return lastParseUnprocessedRows();
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTransactionsAsString(JNIEnv *env,
                                                                               jobject) {
    try {
        return stringsToJArray(env, getTransactionsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTransactionsAsString failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getCardTransactionsAsStrings(JNIEnv *env,
                                                                                    jobject) {
    try {
        return stringsToJArray(env, getCardTransactionsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getCardTransactionsAsStrings failed: " +
                               std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getWalletsAsString(JNIEnv *env,
                                                                          jobject) {
    try {
        return stringsToJArray(env, getWalletsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getWalletsAsString failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getCardWalletsAsStrings(JNIEnv *env,
                                                                               jobject) {
    try {
        return stringsToJArray(env, getCardWalletsAsStrings());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getCardWalletsAsStrings failed: " +
                               std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getValueOfAssetsByWID(JNIEnv *, jobject,
                                                                             jint wallet_id) {
    try {
        return getValueOfAssets(wallet_id);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getValueOfAssetsByWID failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getTotalBonusByWID(JNIEnv *, jobject,
                                                                          jint wallet_id) {
    try {
        return getBonus(wallet_id);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getTotalBonusByWID failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getMoneySpentByWID(JNIEnv *, jobject,
                                                                          jint wallet_id) {
    try {
        return getMoneySpent(wallet_id);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getMoneySpentByWID failed: " + std::string(e.what()));
        return 0.0;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_save(JNIEnv *env, jobject, jstring path) {
    try {
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return JNI_FALSE;
        return save(pathChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI save failed: " + std::string(e.what()));
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_load(JNIEnv *env, jobject, jstring path) {
    try {
        ScopedUtfChars pathChars(env, path);
        if (!pathChars) return;
        loadData(pathChars.value());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI load failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jint JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_getModes(JNIEnv *, jobject) {
    try {
        return getActiveModes();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI getModes failed: " + std::string(e.what()));
        return 0;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setTransactionData(JNIEnv *env, jobject,
                                                                          jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setTransactionData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setTransactionData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setWalletData(JNIEnv *env, jobject,
                                                                     jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setWalletData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setWalletData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setCardTransactionData(JNIEnv *env,
                                                                              jobject,
                                                                              jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setCardTransactionData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setCardTransactionData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_setCardWalletData(JNIEnv *env,
                                                                         jobject,
                                                                         jobjectArray data) {
    try {
        std::vector<std::string> lines;
        if (!jArrayToStrings(env, data, lines)) return;
        setCardWalletData(lines);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI setCardWalletData failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_calculateWalletBalances(JNIEnv *,
                                                                               jobject) {
    try {
        calculateBalances();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI calculateWalletBalances failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_clearAll(JNIEnv *, jobject) {
    try {
        clearAll();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI clearAll failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jdouble JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_getStaticPrice(
        JNIEnv *env, jclass, jstring symbol) {
    // Called off the cpp-core thread (stateless table read), so it must
    // not log: the log file is not synchronized.
    try {
        if (symbol == nullptr) return 0.0;
        ScopedUtfChars symbolChars(env, symbol);
        return getStaticPrice(symbolChars.value().c_str());
    } catch (...) {
        return 0.0;
    }
}

// Companion-level like the other stateless accessors: the sheet lives in
// the process-lifetime DataHolder, no service instance needed.
extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetSet(
        JNIEnv *env, jclass, jstring line) {
    try {
        ScopedUtfChars lineChars(env, line);
        if (!lineChars) return JNI_FALSE;
        return sheetSet(lineChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetSet failed: " + std::string(e.what()));
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT jboolean JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetDelete(
        JNIEnv *env, jclass, jstring kindId) {
    try {
        ScopedUtfChars kindIdChars(env, kindId);
        if (!kindIdChars) return JNI_FALSE;
        return sheetDelete(kindIdChars.value()) ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetDelete failed: " + std::string(e.what()));
        return JNI_FALSE;
    }
}

extern "C"
JNIEXPORT void JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetClear(JNIEnv *, jclass) {
    try {
        sheetClear();
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetClear failed: " + std::string(e.what()));
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetList(
        JNIEnv *env, jclass, jstring kind) {
    try {
        ScopedUtfChars kindChars(env, kind);
        if (!kindChars) return nullptr;
        return stringsToJArray(env, sheetList(kindChars.value()));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetList failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_sheetSnapshot(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, sheetSnapshot());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI sheetSnapshot failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jstring JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_exportCsv(
        JNIEnv *env, jclass) {
    try {
        // The WHOLE file as one string (the app is byte-transport only:
        // zero format knowledge, no line join of its own). nullptr = the
        // core's not-ready convention (no live core) or a build failure.
        const std::string file = exportCsv();
        if (file.empty()) return nullptr;
        return newJString(env, file);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI exportCsv failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_alertCheck(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, alertCheck());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI alertCheck failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_coreQuery(
        JNIEnv *env, jclass, jstring query) {
    try {
        ScopedUtfChars queryChars(env, query);
        if (!queryChars) return nullptr;
        return stringsToJArray(env, coreQuery(queryChars.value()));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI coreQuery failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jstring JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_computeReturns(
        JNIEnv *env, jclass, jstring series) {
    try {
        ScopedUtfChars seriesChars(env, series);
        if (!seriesChars) return nullptr;
        const std::string result = computeReturns(seriesChars.value());
        return newJString(env, result);
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI computeReturns failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_previewMapped(
        JNIEnv *env, jclass, jobjectArray lines, jstring profile) {
    try {
        std::vector<std::string> head;
        if (!jArrayToStrings(env, lines, head)) return nullptr;
        ScopedUtfChars profileChars(env, profile);
        if (!profileChars) return nullptr;
        return stringsToJArray(env, previewMapped(head, profileChars.value()));
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI previewMapped failed: " + std::string(e.what()));
        return nullptr;
    }
}

extern "C"
JNIEXPORT jobjectArray JNICALL
Java_at_msd_friehs_1bicha_cdcsvparser_core_CoreService_00024Companion_mappedBuiltins(
        JNIEnv *env, jclass) {
    try {
        return stringsToJArray(env, mappedBuiltins());
    } catch (const std::exception &e) {
        FileLog::e("library", "JNI mappedBuiltins failed: " + std::string(e.what()));
        return nullptr;
    }
}

#endif // __ANDROID__
