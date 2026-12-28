// Shared harness and fixtures of the core unit tests (Tests/tests.cpp runs them).
#ifndef NF_TX_CORE_TEST_UTIL_H
#define NF_TX_CORE_TEST_UTIL_H

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
#include <limits>
#include <atomic>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../RowSource.h"
#include "../BalanceSheet.h"
#include "../BinaryUtil.h"
#include "../FileLog.h"
#include "../library.h"
#include "../ParseBudget.h"
#include "../Price/AssetValue.h"
#include "../Price/PriceCache.h"
#include "../Price/StaticPrices.h"
#include "../Structs.h"
#include "../Transaction/BaseTransaction.h"
#include "../TransactionManager.h"
#include "../TransactionParser.h"
#include "../Util/CharUtil.h"
#include "../Util/Util.h"
#include "../Util/Date.h"
#include "../Util/Text.h"
#include "../Util/Utf16.h"
#include "../DataHolder.h"
#include "../Spending.h"
#include "../Fire.h"
#include "../Tax.h"
#include "../TradeRepublic.h"
#include "../ExportCsv.h"
#include "../Wallet/Wallet.h"

// ---------------------------------------------------------------- harness --
extern int g_checks;
extern int g_failures;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            ++g_failures;                                                           \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                           \
    } while (0)

//! NaN is near nothing.
inline bool isNear(double a, double b, double eps) { return a + eps >= b && a - eps <= b; }

#define CHECK_NEAR(a, b, eps)                                                       \
    do {                                                                            \
        ++g_checks;                                                                 \
        double _a = (a), _b = (b);                                                  \
        if (!isNear(_a, _b, (eps))) {                                               \
            ++g_failures;                                                           \
            std::printf("FAIL %s:%d: %s (%f) !~ %s (%f)\n", __FILE__, __LINE__,     \
                        #a, _a, #b, _b);                                            \
        }                                                                           \
    } while (0)

#define SECTION(name) std::printf("[ %s ]\n", name)

template <typename F>
void checkThrows(F &&f) {
    bool threw = false;
    try {
        f();
    } catch (...) {
        threw = true;
    }
    CHECK(threw);
}


inline const char *const CDC_HEADER =
        "Timestamp (UTC),Transaction Description,Currency,Amount,To Currency,To Amount,"
        "Native Currency,Native Amount,Native Amount (in USD),Transaction Kind,Transaction Hash";

inline const char *const BOM = "\xEF\xBB\xBF";

// Column layout: ts, desc, cur, amount, toCur, toAmount, natCur, natAmount,
// natUSD, kind, hash (trailing hash left empty)
inline std::string cdcLine(const char *ts, const char *cur, const char *amount,
                           const char *nativeAmount, const char *kind,
                           const char *desc = "test") {
    return std::string(ts) + "," + desc + "," + cur + "," + amount + ",,,USD," +
           nativeAmount + "," + nativeAmount + "," + kind + ",";
}

inline BaseTransaction parseCdc(const std::string &line) {
    BaseTransaction tx;
    tx.parseCDC(line);
    return tx;
}

inline std::unique_ptr<TransactionManager> buildTmFromCdcLines(
        const std::vector<std::string> &lines) {
    auto tm = std::make_unique<TransactionManager>();
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::CDC);
    tm->setTransactions(parser.getTransactions(), Mode::CDC);
    tm->processTransactions();
    return tm;
}

// BlockPit test helpers
inline std::string blockPitHeader() {
    return "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;"
           "Incoming Asset;Incoming Amount;Fee Asset (optional);Fee Amount (optional);"
           "Comment (optional);Trx. ID (optional);Source Type;Source Name";
}

// BlockPit line: "DD.MM.YYYY HH:MM:SS;Integration Name;Label;OutAsset;OutAmount;"
//               "InAsset;InAmount;FeeAsset;FeeAmount;Comment;TrxId;SourceType;SourceName"
inline std::string bpLine(const char *ts, const char *integration,
                          const char *label, const char *outAsset,
                          const char *outAmount, const char *inAsset,
                          const char *inAmount, const char *feeAsset = "",
                          const char *feeAmount = "", const char *comment = "",
                          const char *trxId = "", const char *sourceType = "API",
                          const char *sourceName = "Bitpanda") {
    return std::string(ts) + ";" + integration + ";" + label + ";" + outAsset + ";" +
           outAmount + ";" + inAsset + ";" + inAmount + ";" + feeAsset + ";" +
           feeAmount + ";" + comment + ";" + trxId + ";" + sourceType + ";" + sourceName;
}

inline BaseTransaction parseBlockPit(const std::string &line) {
    BaseTransaction tx;
    tx.parseBlockPit(line);
    return tx;
}

inline std::unique_ptr<TransactionManager> buildTmFromBlockPitLines(
        const std::vector<std::string> &lines) {
    auto tm = std::make_unique<TransactionManager>();
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::BlockPit);
    tm->setTransactions(parser.getTransactions(), Mode::BlockPit);
    tm->processTransactions();
    return tm;
}

// Committed synthetic fixtures in Tests/fixtures/ (path via
// NF_TX_CORE_TEST_DATA_DIR, set by CMake): derived from the shape of real
// exports (headers, labels, fee layout, BlockPit CRLF endings) with
// synthetic values - the real data files stay out of git.
inline std::vector<std::string> loadFixture(const char *name) {
    std::vector<std::string> lines;
    std::ifstream f(std::filesystem::path(NF_TX_CORE_TEST_DATA_DIR) / name, std::ios::binary);
    CHECK(f.good());
    std::string line;
    while (std::getline(f, line)) lines.push_back(line);
    return lines;
}

//! The Trade Republic export fixture (February to April 2025) four months
//! later, when the broker withholds the KESt.
inline std::vector<std::string> afterTrSwitch(std::vector<std::string> lines) {
    for (auto &l: lines)
        for (const auto &[from, to]: {std::pair{"2025-04", "2025-08"}, {"2025-03", "2025-07"}, {"2025-02", "2025-06"}})
            for (size_t at = l.find(from); at != std::string::npos; at = l.find(from, at + 7)) l.replace(at, 7, to);
    return lines;
}

// XML round-trip helpers for the C set*Data surface (the exact format the
// app's Firebase restore ships: WalletData/TransactionData serialized to
// XML strings, deserialized by library.cpp).
inline std::string walletDataXml(int id, const std::string &cur, double balance) {
    WalletData w;
    w.walletId = id;
    w.currencyType = cur;
    w.balance = balance;
    w.nativeBalance = balance;
    return w.serializeToXml();
}

inline std::string txDataXml(int id, const std::string &cur, long double amount) {
    TransactionData t;
    t.transactionId = id;
    t.currencyType = cur;
    t.amount = amount;
    t.nativeAmount = amount;
    return t.serializeToXml();
}

// ----------------------------------------------------------------- tests ---

// Synthetic files (CDC crypto): A and B with disjoint tuples, C with one
// unparsable line. Distinct dates/descriptions keep every tuple unique
// within and across A/B; C's good row does not collide with either.
inline const std::vector<std::string> APPEND_FILE_A = {
        CDC_HEADER,
        cdcLine("2023-05-01 10:00:00", "BTC", "1", "100", "crypto_purchase", "buy1"),
        cdcLine("2023-05-02 10:00:00", "ETH", "2", "200", "crypto_purchase", "buy2"),
};
inline const std::vector<std::string> APPEND_FILE_B = {
        CDC_HEADER,
        cdcLine("2023-05-03 11:00:00", "BTC", "3", "300", "crypto_purchase", "buy3"),
        cdcLine("2023-05-04 11:00:00", "ETH", "4", "400", "crypto_purchase", "buy4"),
};
inline const std::vector<std::string> APPEND_FILE_C = {
        CDC_HEADER,
        cdcLine("2023-05-05 09:00:00", "LUNA", "7", "70", "crypto_purchase", "buy6"),
        "only,four,columns,here",   // counts as this file's own failed line
};

// A save + load round trip rebuilds every wallet ledger the live manager holds.
inline void checkLedgersSurviveLoad(TransactionManager &tm, const char *name) {
    const std::string dir = (std::filesystem::temp_directory_path() /
                             "nf_tx_core_ledger_rebuild" / name).string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm.saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(loaded.getTaxRows().size() == tm.getTaxRows().size());

    auto compare = [](const std::map<std::string, Wallet> &live,
                      const std::map<std::string, Wallet> &restored) {
        CHECK(live.size() == restored.size());
        for (const auto &[key, wallet]: live) {
            auto it = restored.find(key);
            CHECK(it != restored.end());
            if (it == restored.end()) continue;
            const auto want = wallet.getLedger();
            const auto got = it->second.getLedger();
            CHECK(want.size() == wallet.getTransactions().size());
            CHECK(got.size() == want.size());
            if (got.size() != want.size()) continue;
            size_t differing = 0;   // one check per wallet, not per row
            for (size_t i = 0; i < want.size(); ++i) {
                // The save holds 8-byte doubles: a huge amount is exact to its digits only.
                const long double size = std::max(1.0L, std::fabs(want[i].balance));
                if (std::fabs(got[i].balance - want[i].balance) > 1e-12L * size ||
                    std::fabs(got[i].spent - want[i].spent) > 1e-9L ||
                    std::fabs(got[i].bonus - want[i].bonus) > 1e-12L * size) {
                    ++differing;
                }
            }
            CHECK(differing == 0);
        }
    };
    compare(tm.getWallets(), loaded.getWallets());
    compare(tm.getOutWallets(), loaded.getOutWallets());
    compare(tm.getCardWallets(), loaded.getCardWallets());
    CHECK(!loaded.getDailyWalletSeries().empty() || tm.getDailyWalletSeries().empty());
    CHECK(loaded.getDailyWalletSeries() == tm.getDailyWalletSeries());
    CHECK(loaded.getUncostedLegs() == tm.getUncostedLegs());
    // Every distinct row of the bucket survives, also rows sharing an id.
    auto rowsOf = [](const std::vector<BaseTransaction> &bucket) {
        std::multiset<std::string> keys;
        for (const auto &tx: bucket)
            keys.insert(std::to_string(tx.getTransactionId()) + "|" + tx.getCurrencyType() + "|" +
                        SheetSerde::formatDecimalSigned(static_cast<double>(tx.getAmount())) + "|" +
                        tx.getTransactionTypeString());
        return keys;
    };
    CHECK(rowsOf(loaded.getTransactions()) == rowsOf(tm.getTransactions()));
    // The tax overview reads the bucket: a reload must not change it.
    CHECK(Tax::compute(loaded.getTransactions(), "") == Tax::compute(tm.getTransactions(), ""));
    std::filesystem::remove_all(dir);
}

#endif // NF_TX_CORE_TEST_UTIL_H
