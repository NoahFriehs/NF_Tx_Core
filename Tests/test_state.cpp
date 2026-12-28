// Core unit tests: ledgers on load, state v6, FX, own-export restore, tax, Trade Republic, FIRE, DataHolder.

#include "test_util.h"
#include <pthread.h>
#include "../E1kv.h"
#include "../BinaryCodec.h"
#include "../MappedCsv.h"


void testLedgerRebuildOnLoad() {
    SECTION("load: wallet ledgers are rebuilt from the saved rows (CDC)");
    {
        auto lines = loadFixture("cdc_crypto.csv");
        lines.push_back("2023-07-01 10:00:00,BTC -> EUR,BTC,-0.1,EUR,300,USD,320,320,crypto_viban_exchange,");
        lines.push_back(cdcLine("2023-07-02 10:00:00", "DOGE", "-5", "1", "dust_conversion_debited"));
        lines.push_back(cdcLine("2023-07-02 10:00:01", "CRO", "3", "1", "dust_conversion_credited"));
        lines.push_back(cdcLine("2023-07-03 10:00:00", "ETH", "0.5", "900", "crypto_deposit"));
        auto tm = buildTmFromCdcLines(lines);
        CHECK(tm->getWallets().count("EUR") == 1);
        checkLedgersSurviveLoad(*tm, "cdc");
    }

    SECTION("load: wallet ledgers are rebuilt from the saved rows (BlockPit)");
    {
        auto lines = loadFixture("blockpit_export.csv");
        lines.push_back(bpLine("01.11.2026 10:00:00", "Bitpanda", "Trade", "BTC", "0.002", "EUR", "120"));
        lines.push_back(bpLine("02.11.2026 10:00:00", "Kraken", "Trade", "EUR", "50", "ETH", "0.02",
                               "KFEE", "300"));
        lines.push_back(bpLine("03.11.2026 10:00:00", "Kraken", "Trade", "ETH", "0.01", "SOL", "0.3",
                               "SOL", "0.001"));
        auto tm = buildTmFromBlockPitLines(lines);
        checkLedgersSurviveLoad(*tm, "blockpit");
    }

    SECTION("load: wallet ledgers are rebuilt from the saved rows (10k CDC rows)");
    {
        auto tm = buildTmFromCdcLines(loadFixture("blockpit_10k.csv"));
        checkLedgersSurviveLoad(*tm, "cdc10k");
    }

    SECTION("load: wallet ledgers are rebuilt from the saved rows (card)");
    {
        auto lines = loadFixture("curve_card.csv");
        TransactionParser parser(lines);
        parser.parseFromCsv(Mode::CurveCard);
        TransactionManager tm;
        tm.setTransactions(parser.getTransactions(), Mode::CurveCard);
        tm.processTransactions();
        CHECK(!tm.getCardWallets().empty());
        checkLedgersSurviveLoad(tm, "card");
    }
}

static std::vector<std::string> fileLines(const std::string &file) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < file.size()) {
        const size_t end = file.find('\n', start);
        lines.push_back(file.substr(start, end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return lines;
}

// export -> restore -> export is the identity, and the restored wallets
// carry the exported totals and ledgers.
static void checkExportRestores(TransactionManager &tm) {
    BalanceSheet empty;
    std::tm now{};
    now.tm_year = 2026 - 1900;
    now.tm_mon = 11;
    now.tm_mday = 1;
    const std::string file = CsvExport::buildCsvFile(tm, empty, now);
    TransactionManager restored;
    std::string section;
    const size_t rows = restored.restoreOwnExport(fileLines(file), section);
    CHECK(rows > 0);
    CHECK(restored.isReady());
    CHECK(restored.getFailedLines() == 0);
    CHECK(section.empty());
    CHECK(CsvExport::buildCsvFile(restored, empty, now) == file);

    auto compare = [](const std::map<std::string, Wallet> &live,
                      const std::map<std::string, Wallet> &back) {
        CHECK(live.size() == back.size());
        size_t off = 0;
        for (const auto &[key, wallet]: live) {
            auto it = back.find(key);
            if (it == back.end()) {
                ++off;
                continue;
            }
            const auto &w = it->second;
            auto near = [](long double a, long double b) {
                return std::fabs(a - b) <= 1e-9L * std::max(1.0L, std::fabs(a));
            };
            if (!near(w.getBalance(), wallet.getBalance()) ||
                !near(w.getMoneySpent(), wallet.getMoneySpent()) ||
                !near(w.getBonusBalance(), wallet.getBonusBalance()) ||
                w.getLedger().size() != w.getTransactions().size() ||
                w.getTransactions().size() != wallet.getTransactions().size()) {
                ++off;
            }
        }
        CHECK(off == 0);
    };
    compare(tm.getWallets(), restored.getWallets());
    compare(tm.getOutWallets(), restored.getOutWallets());
    compare(tm.getCardWallets(), restored.getCardWallets());
    // The core sums in long double, the file holds doubles: the replayed
    // series agree to rounding.
    auto sameSeries = [](const std::vector<std::string> &a, const std::vector<std::string> &b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            const size_t ca = a[i].rfind(';'), cb = b[i].rfind(';');
            if (a[i].substr(0, ca) != b[i].substr(0, cb)) return false;
            const double x = std::stod(a[i].substr(ca + 1)), y = std::stod(b[i].substr(cb + 1));
            if (std::fabs(x - y) > 1e-9 * std::max(1.0, std::fabs(x))) return false;
        }
        return true;
    };
    CHECK(sameSeries(restored.getDailyWalletSeries(), tm.getDailyWalletSeries()));
    CHECK(sameSeries(restored.getDailySeries(), tm.getDailySeries()));
    // v3: the row lists come back whole - each row once (a swap debit, a
    // fee leg or a transfer's inner copy is not a second row), the rows no
    // wallet books included, every field but the id as it was.
    auto rowKeys = [](const std::vector<BaseTransaction> &rows) {
        std::multiset<std::string> keys;
        for (const auto &tx: rows) {
            if (tx.getTransactionHash().rfind(DataHolder::kManualHashPrefix, 0) == 0) continue;
            const TransactionData d = tx.getTransactionData();
            char date[24];
            std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &d.transactionDate);
            keys.insert(std::string(date) + "|" + tx.getTransactionTypeString() + "|" +
                        std::to_string(d.transactionTypeOrdinal) + "|" + d.description + "|" +
                        d.currencyType + "|" + d.toCurrencyType + "|" +
                        std::to_string(static_cast<double>(d.amount)) + "|" +
                        std::to_string(static_cast<double>(d.toAmount)) + "|" +
                        std::to_string(static_cast<double>(d.nativeAmount)) + "|" +
                        std::to_string(static_cast<double>(d.amountBonus)) + "|" + d.notes + "|" +
                        d.transactionHash + "|" + (d.excludedFromTotals ? "x" : "") +
                        (d.isOutsideTransaction ? "o" : ""));
        }
        return keys;
    };
    CHECK(rowKeys(restored.getTransactions()) == rowKeys(tm.getTransactions()));
    CHECK(rowKeys(restored.getCardTransactions()) == rowKeys(tm.getCardTransactions()));
}

// State v6: the bucket rows no wallet books and the restored-base flag
// survive a save -> load.
void testStateV6() {
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_state_v6").string() + "/";
    auto fresh = [&dir](const std::string &name) {
        const std::string sub = dir + name + "/";
        std::filesystem::remove_all(sub);
        std::filesystem::create_directories(sub);
        return sub;
    };
    auto rowKeys = [](const std::vector<BaseTransaction> &rows) {
        std::multiset<std::string> keys;
        for (const auto &tx: rows) {
            BaseTransaction copy = tx;
            const auto row = copy.getTransactionStruct();
            keys.insert(row.transactionTypeString + "|" + row.description + "|" + row.currencyType +
                        "|" + row.notes + "|" + std::to_string(row.transactionId) + "|" +
                        std::to_string(static_cast<double>(row.amount)));
        }
        return keys;
    };

    SECTION("state v6: unbooked CDC rows (lockups, Earn events) survive a load");
    {
        auto tm = buildTmFromCdcLines(loadFixture("cdc_crypto.csv"));
        std::set<int> booked;
        for (const auto *store: {&tm->getWallets(), &tm->getOutWallets()})
            for (const auto &[key, wallet]: *store)
                for (const auto &tx: wallet.getTransactions()) booked.insert(tx.getTransactionId());
        size_t unbooked = 0;
        for (const auto &tx: tm->getTransactions())
            if (booked.count(tx.getTransactionId()) == 0) ++unbooked;
        CHECK(unbooked > 0);   // the fixture carries rows no wallet books

        const std::string sub = fresh("cdc");
        CHECK(tm->saveData(sub));
        TransactionManager loaded;
        loaded.loadData(sub);
        CHECK(loaded.getTransactions().size() == tm->getTransactions().size());
        CHECK(rowKeys(loaded.getTransactions()) == rowKeys(tm->getTransactions()));

        // a second round trip neither drops nor duplicates them
        const std::string again = fresh("cdc2");
        CHECK(loaded.saveData(again));
        TransactionManager twice;
        twice.loadData(again);
        CHECK(rowKeys(twice.getTransactions()) == rowKeys(tm->getTransactions()));
    }

    SECTION("state v6: card bucket survives a load");
    {
        TransactionParser parser(loadFixture("curve_card.csv"));
        parser.parseFromCsv(Mode::CurveCard);
        TransactionManager tm;
        tm.setTransactions(parser.getTransactions(), Mode::CurveCard);
        tm.processTransactions();
        const std::string sub = fresh("card");
        CHECK(tm.saveData(sub));
        TransactionManager loaded;
        loaded.loadData(sub);
        CHECK(rowKeys(loaded.getCardTransactions()) == rowKeys(tm.getCardTransactions()));
    }

    SECTION("export: a multi-line description with ';' and '%' comes back as it was");
    {
        const std::vector<std::string> lines = {
                "Timestamp (UTC),Transaction Description,Currency,Amount,To Currency,To Amount,Native Currency,"
                "Native Amount,Native Amount (in USD),Transaction Kind,Transaction Hash",
                "2024-03-01 10:00:00,\"Buy BTC; 100% first",
                "second line\",BTC,0.01,,,EUR,500,540,crypto_purchase,",
        };
        auto tm = buildTmFromCdcLines(lines);
        const std::string text = "Buy BTC; 100% first\nsecond line";
        bool live = false;
        for (const auto &tx: tm->getTransactions()) live = live || tx.getTransactionData().description == text;
        CHECK(live);
        BalanceSheet empty;
        std::tm now{};
        TransactionManager restored;
        std::string section;
        CHECK(restored.restoreOwnExport(fileLines(CsvExport::buildCsvFile(*tm, empty, now)), section) > 0);
        bool back = false;
        for (const auto &tx: restored.getTransactions()) back = back || tx.getTransactionData().description == text;
        CHECK(back);
    }

    SECTION("state v6: the restored-base flag survives a load (no double rows on append)");
    {
        const auto lines = loadFixture("cdc_crypto.csv");
        auto tm = buildTmFromCdcLines(lines);
        BalanceSheet empty;
        std::tm now{};
        TransactionManager restored;
        std::string section;
        restored.restoreOwnExport(fileLines(CsvExport::buildCsvFile(*tm, empty, now)), section);
        const std::string sub = fresh("restored");
        CHECK(restored.saveData(sub));

        TransactionManager loaded;
        loaded.loadData(sub);
        const auto before = loaded.getWallets().at("BTC").getBalance();
        TransactionParser again(lines);
        again.parseFromCsv(Mode::CDC);
        auto rows = again.getTransactions();
        auto rowsLive = rows;
        // the loaded store dedups exactly like the live restore (the
        // export carries no unbooked rows, so those append in both)
        restored.appendTransactions(rowsLive, Mode::CDC);
        loaded.appendTransactions(rows, Mode::CDC);
        CHECK(loaded.getWallets().at("BTC").getBalance() == before);
        CHECK(loaded.getTransactions().size() == restored.getTransactions().size());
        CHECK(loaded.getDuplicateSkips() == restored.getDuplicateSkips());
        CHECK(loaded.getDuplicateSkips() > 0);
    }

    SECTION("state v6: a v5 state file reads with no unbooked rows and the flag off");
    {
        const std::string sub = fresh("v5");
        {
            std::ofstream f(sub + "state", std::ios::binary | std::ios::trunc);
            f.write(BinaryUtil::kMagic, 4);
            const uint8_t version = BinaryUtil::kVersionV5;
            f.write(reinterpret_cast<const char *>(&version), 1);
            auto push_u8 = [&f](uint8_t v) { f.write(reinterpret_cast<const char *>(&v), 1); };
            auto push_i32 = [&f](int32_t v) { f.write(reinterpret_cast<const char *>(&v), 4); };
            auto push_str = [&f, &push_i32](const std::string &s) {
                push_i32(static_cast<int32_t>(s.size()));
                f.write(s.data(), static_cast<std::streamsize>(s.size()));
            };
            push_u8(1);
            push_i32(9);
            push_i32(9);
            push_i32(1);
            push_str("BTC");
            push_i32(0);
            push_str("sheet");
        }
        TransactionManagerState st;
        CHECK(BinaryUtil::readStateFile(sub + "state", st) == BinaryUtil::kVersionV5);
        CHECK(st.balanceSheetText == "sheet");
        CHECK(!st.restoredBase);
        CHECK(st.unbookedTransactions.empty());
        CHECK(st.unbookedCardTransactions.empty());
    }

    SECTION("state v6: a truncated v6 tail is the corrupt verdict");
    {
        auto tm = buildTmFromCdcLines(loadFixture("cdc_crypto.csv"));
        const std::string sub = fresh("short");
        CHECK(tm->saveData(sub));
        const auto size = std::filesystem::file_size(sub + "state");
        std::filesystem::resize_file(sub + "state", size - 3);
        TransactionManagerState st;
        CHECK(BinaryUtil::readStateFile(sub + "state", st) == 0);
    }
    std::filesystem::remove_all(dir);
}

// CDC exports whose native currency is not EUR book in EUR at the day's
// rate once the app has handed the rates; without them the rows stay in
// their native currency and FXNEEDS names it.
void testNativeFx() {
    DataHolder::getInstance().resetForTests();
    SECTION("fx: rate lookup reaches a week back, then a week ahead");
    {
        CHECK(TransactionParser::setFxRates({"USD;2024-03-01;0.92", "USD;2024-03-04;0.90",
                                             "USD;2024-03-05;bad", "USD;2024-13-01;1", "USD;2024-03-06;-1"}) == 2);
        auto on = [](int y, int m, int d) {
            std::tm t{};
            t.tm_year = y - 1900;
            t.tm_mon = m - 1;
            t.tm_mday = d;
            return TransactionParser::fxRateOn("USD", t);
        };
        CHECK(on(2024, 3, 1) == 0.92);
        CHECK(on(2024, 3, 2) == 0.92);    // weekend: Friday's close
        CHECK(on(2024, 3, 4) == 0.90);
        CHECK(on(2024, 3, 11) == 0.90);   // a week on
        CHECK(on(2024, 3, 12) == 0.0);    // out of reach
        CHECK(on(2024, 2, 25) == 0.92);   // before the table: the first rate within a week
        CHECK(on(2024, 2, 20) == 0.0);
        std::tm any{};
        any.tm_year = 124;
        any.tm_mday = 1;
        CHECK(TransactionParser::fxRateOn("GBP", any) == 0.0);
        // A field past the rate rejects the line (no "0.9;x" read as 0.9).
        CHECK(TransactionParser::setFxRates({"USD;2024-03-01;0.9;x", "USD;2024-03-01;0.9;"}) == 0);
        CHECK(TransactionParser::setFxRates({}) == 0);
        CHECK(on(2024, 3, 1) == 0.0);
    }

    SECTION("fx: a USD-native export books EUR at the day's rate, the native amount in the notes");
    {
        TransactionParser::setFxRates({"USD;2024-03-01;0.5", "USD;2024-03-04;0.8"});
        const std::vector<std::string> lines{
                CDC_HEADER,
                cdcLine("2024-03-01 10:00:00", "BTC", "0.01", "600", "crypto_purchase"),
                cdcLine("2024-03-02 10:00:00", "ETH", "1", "300", "crypto_purchase"),
                cdcLine("2024-03-04 10:00:00", "BTC", "-0.005", "400", "crypto_viban_exchange"),
        };
        TransactionParser parser(lines);
        parser.parseFromCsv(Mode::CDC);
        const auto &rows = parser.getTransactions();
        CHECK(rows.size() == 3);
        CHECK(rows[0].getNativeAmount() == 300.0L);
        CHECK(rows[0].getNotes() == "EUR (USD 600)");
        CHECK(rows[1].getNativeAmount() == 150.0L);   // Saturday: Friday's rate
        CHECK_NEAR(static_cast<double>(rows[2].getNativeAmount()), 320.0, 1e-9);
        CHECK(rows[2].getNotes() == "EUR (USD 400)");
        auto tm = buildTmFromCdcLines({lines.begin() + 1, lines.end()});
        TransactionParser::setFxRates({});
        CHECK_NEAR(static_cast<double>(tm->getWallets().at("ETH").getMoneySpent()), 150.0, 1e-9);
        CHECK_NEAR(static_cast<double>(tm->getWallets().at("BTC").getMoneySpent()), 300.0 - 320.0, 1e-9);
    }

    SECTION("fx: without a rate the rows stay native and FXNEEDS names the currency");
    {
        auto &dh = DataHolder::getInstance();
        CHECK(dh.query("FXSET;").at(0) == "0");
        CHECK(initWithData({CDC_HEADER, cdcLine("2024-03-01 10:00:00", "BTC", "0.01", "600", "crypto_purchase"),
                            cdcLine("2024-03-02 10:00:00", "ETH", "1", "300", "crypto_purchase")},
                           Mode::CDC, "tests.log", 0));
        CHECK(dh.query("FXNEEDS") == std::vector<std::string>{"USD;2"});
        CHECK(dh.getTransactionManager()->getTransactions()[0].getNativeAmount() == 600.0L);
        // the tax overview converts the native rows itself
        bool fxNeeded = false;
        for (const auto &need: dh.query("TAXNEEDS")) fxNeeded |= need.rfind("FX;USD;", 0) == 0;
        CHECK(fxNeeded);

        // the rates arrive: the re-parse converts, nothing is left to fetch
        CHECK(dh.query("FXSET;USD;2024-03-01;0.5|USD;2024-03-02;0.5").at(0) == "2");
        CHECK(initWithData({CDC_HEADER, cdcLine("2024-03-01 10:00:00", "BTC", "0.01", "600", "crypto_purchase"),
                            cdcLine("2024-03-02 10:00:00", "ETH", "1", "300", "crypto_purchase")},
                           Mode::CDC, "tests.log", 0));
        CHECK(dh.query("FXNEEDS").empty());
        CHECK(dh.getTransactionManager()->getTransactions()[0].getNativeAmount() == 300.0L);
        // converted rows are EUR to the tax overview (no second conversion)
        for (const auto &need: dh.query("TAXNEEDS")) CHECK(need.rfind("FX;", 0) != 0);
        dh.query("FXSET;");
    }
}

void testOpenPositions() {
    DataHolder::getInstance().resetForTests();
    SECTION("query OPEN: a position moved out to 0 keeps its wallet but is not open");
    {
        auto &dh = DataHolder::getInstance();
        dh.query("FXSET;");
        CHECK(initWithData({CDC_HEADER, cdcLine("2024-03-01 10:00:00", "BTC", "0.01", "600", "crypto_purchase"),
                            cdcLine("2024-03-02 10:00:00", "ETH", "0.3", "300", "crypto_purchase"),
                            cdcLine("2024-03-03 10:00:00", "ETH", "-0.1", "100", "crypto_withdrawal"),
                            cdcLine("2024-03-04 10:00:00", "ETH", "-0.2", "200", "crypto_withdrawal")},
                           Mode::CDC, "tests.log", 0));
        CHECK(dh.getTransactionManager()->getWallets().count("ETH") == 1);
        CHECK(dh.query("OPEN") == std::vector<std::string>{"BTC"});
    }
}

void testCdcSellBalances() {
    SECTION("reset for tests: FX rates, an armed budget and a cut do not outlive it");
    {
        std::tm day{};
        day.tm_year = 2024 - 1900;
        day.tm_mon = 2;
        day.tm_mday = 4;
        CHECK(TransactionParser::setFxRates({"USD;2024-03-04;0.9"}) == 1);
        ParseBudget::setMs(-1);
        ParseBudget::markCut(7);
        CHECK(ParseBudget::exceeded());
        DataHolder::getInstance().resetForTests();
        CHECK(TransactionParser::fxRateOn("USD", day) == 0.0);
        CHECK(!ParseBudget::exceeded());
        CHECK(!ParseBudget::wasCut());
        CHECK(ParseBudget::unprocessedRows() == 0);
    }
    SECTION("cdc: a sale lowers the coin, the proceeds reach the cash wallet; a dust debit lowers the coin");
    {
        auto tm = buildTmFromCdcLines({
                "2024-03-02 10:00:00,Buy ETH,ETH,0.3,,,EUR,300,320,crypto_purchase,",
                "2024-03-03 10:00:00,ETH -> EUR,ETH,-0.1,EUR,100,EUR,100,107,crypto_viban_exchange,",
                "2024-03-04 10:00:00,ETH -> EUR,ETH,-0.2,EUR,250,EUR,250,267,crypto_viban_exchange,",
                "2024-03-05 10:00:00,Buy DOGE,DOGE,10,,,EUR,1,1,crypto_purchase,",
                "2024-03-06 10:00:00,Convert,DOGE,-4,,,EUR,0.4,0.4,dust_conversion_debited,",
        });
        const auto &w = tm->getWallets();
        CHECK_NEAR(static_cast<double>(w.at("ETH").getBalance()), 0.0, 1e-12);
        CHECK_NEAR(static_cast<double>(w.at("ETH").getMoneySpent()), 300.0 - 100.0 - 250.0, 1e-9);
        CHECK_NEAR(static_cast<double>(w.at("EUR").getBalance()), 350.0, 1e-9);
        CHECK_NEAR(static_cast<double>(w.at("DOGE").getBalance()), 6.0, 1e-12);
        CHECK_NEAR(static_cast<double>(w.at("DOGE").getMoneySpent()), 0.6, 1e-9);
        checkLedgersSurviveLoad(*tm, "cdcsell");
    }
}

void testOwnExportRestore() {
    DataHolder::getInstance().resetForTests();
    SECTION("own export: a ';' in a card currency does not shift the columns");
    {
        std::vector<std::string> data{
                CDC_HEADER,
                "2024-04-01 12:00:00,Supermarket,\"MasterCard; Debit\",10.00,EUR,-10.00,EUR,-10.00,-11.00,0,"};
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::Card);
        TransactionManager tm;
        tm.setTransactions(parser.getTransactions(), Mode::Card);
        tm.processTransactions();
        BalanceSheet empty;
        const std::string file = CsvExport::buildCsvFile(tm, empty, SheetSerde::todayWallClock());
        TransactionManager restored;
        std::string section;
        CHECK(restored.restoreOwnExport(fileLines(file), section) == 1);
        CHECK(restored.getFailedLines() == 0);
        CHECK(restored.getCardTransactions().size() == 1 &&
              restored.getCardTransactions()[0].getTransactionData().description == "Supermarket");
    }

    SECTION("own export: rows parse back with escaped text and empty fields");
    {
        CsvExport::Row row;
        CHECK(CsvExport::parseRow(
                "2026-03-04;16:20;Grocery Store Pay;; loyalty;card;Grocery Store Pay;; loyalty;10.5;VISA;VISA;"
                "Grocery Store Pay;; loyalty;10.5;0;-10.5",
                row));
        CHECK(row.wallet == "Grocery Store Pay; loyalty");
        CHECK(row.walletKind == "card");
        CHECK(row.txKind == "Grocery Store Pay; loyalty");
        CHECK(row.currency == "VISA");
        CHECK(row.description == "Grocery Store Pay; loyalty");
        CHECK(row.date.tm_hour == 16 && row.date.tm_min == 20);
        CHECK_NEAR(row.spent, -10.5, 1e-12);

        CHECK(CsvExport::parseRow("2026-03-05;;ETH;crypto;crypto_earn_interest_paid;1;ETH;ETH;;1;1;3000", row));
        CHECK(row.wallet == "ETH");
        CHECK(row.description.empty());
        CHECK(row.date.tm_hour == 0 && row.date.tm_min == 0);
        CHECK_NEAR(row.bonusDelta, 1.0, 1e-12);

        CHECK(CsvExport::parseRow("2026-03-03;14:15;EUR;crypto;crypto_purchase;500;EUR;;a;;;500;0;500", row));
        CHECK(row.description == "a;");

        CHECK(!CsvExport::parseRow("2026-03-03;14:15;EUR;crypto;crypto_purchase;500;EUR;;x", row));
        CHECK(!CsvExport::parseRow("2026-13-03;14:15;EUR;crypto;crypto_purchase;500;EUR;;x;1;0;1", row));
        CHECK(!CsvExport::parseRow("2026-03-03;14:15;EUR;nowhere;crypto_purchase;500;EUR;;x;1;0;1", row));
    }

    SECTION("own export: a v3 row carries seconds and its percent-encoded tail");
    {
        CsvExport::Row row;
        CHECK(CsvExport::parseRow("2026-03-04;16:20:07;Shop;; one;card;Shop;; one;10.5;EUR;;Shop;; one;"
                                  "10.5;0;-10.5;7;25;USD;12.25;-10.5;0;1;Card%3B1;Food%3B Drink 100%25;1",
                                  row, true));
        CHECK(row.hasTail);
        CHECK(row.date.tm_sec == 7);
        CHECK(row.wallet == "Shop; one");
        CHECK(row.description == "Shop; one");
        CHECK(row.group == 7);
        CHECK(row.typeOrdinal == 25);
        CHECK(row.toCurrency == "USD");
        CHECK(row.toAmount == 12.25L);
        CHECK(row.nativeAmount == -10.5L);
        CHECK(row.flags == 1);
        CHECK(row.hash == "Card;1");
        CHECK(row.notes == "Food; Drink 100%");
        CHECK(row.primary);
        // a raw ';' in the tail shifts the count: rejected, never misread
        CHECK(!CsvExport::parseRow("2026-03-04;16:20;EUR;crypto;x;1;EUR;;d;1;0;1;1;0;;0;0;0;0;;a;b;1", row, true));
        CHECK(!CsvExport::parseRow("2026-03-04;16:20:61;EUR;crypto;x;1;EUR;;d;1;0;1;1;0;;0;0;0;0;;;1", row, true));
        CHECK(!CsvExport::parseRow("2026-03-04;16:20;EUR;crypto;x;1;EUR;;d;1;0;1;1;0;;0;0;0;0;;;2", row, true));
    }

    SECTION("own export: a v3 group without a primary copy lists its first copy once");
    {
        TransactionManager tm;
        std::string section;
        const size_t rows = tm.restoreOwnExport(
                {CsvExport::kHeaderLine,
                 "2026-03-02;09:00:30;BTC;crypto;Trade;0.5;BTC;BTC;buy;0.5;0;500;1;0;EUR;500;500;0;0;;;0",
                 "2026-03-02;09:00:30;EUR;crypto;Trade;0.5;BTC;BTC;buy;-500;0;0;1;0;EUR;500;0;0;0;;;0",
                 "2026-03-03;10:00;CRO;unbooked;lockup_lock;10;CRO;CRO;lock;0;0;0;2;8;;0;0;0;0;;EUR;1",
                 CsvExport::kBalanceSheetMarker},
                section);
        CHECK(rows == 3);
        CHECK(tm.getFailedLines() == 0);
        CHECK(tm.getTransactions().size() == 2);
        CHECK(tm.getWallets().size() == 2);   // the lockup books no wallet
        CHECK(tm.getWallets().at("EUR").getBalance() == -500.0L);
        size_t trades = 0, lockups = 0;
        for (const auto &tx: tm.getTransactions()) {
            if (tx.getTransactionType() == crypto_purchase && tx.getToAmount() == 500.0L &&
                tx.getCurrencyType() == "BTC")
                ++trades;
            if (tx.getTransactionType() == lockup_lock) ++lockups;
        }
        CHECK(trades == 1);
        CHECK(lockups == 1);
    }

    SECTION("own export: a restored row paid with a fee in another coin survives save and load");
    for (const char *fee: {"ZRX", "BNB"}) {   // the fee coin's wallet sorts after / before the row's
        auto tm = buildTmFromBlockPitLines({
                blockPitHeader(),
                bpLine("01.01.2024 10:00:00", "Kraken", "Gift Received", "", "", fee, "1000"),
                bpLine("02.01.2024 10:00:00", "Kraken", "Deposit", "", "", "ETH", "100", fee, "5"),
                bpLine("03.01.2024 10:00:00", "Kraken", "Staking", "", "", "ETH", "2", fee, "0.01"),
        });
        BalanceSheet empty;
        std::string section;
        TransactionManager restored;
        CHECK(restored.restoreOwnExport(
                      fileLines(CsvExport::buildCsvFile(*tm, empty, SheetSerde::todayWallClock())), section) > 0);
        const auto namesItsCoin = [](TransactionManager &m) {
            size_t right = 0;
            for (const auto &tx: m.getTransactions())
                if (tx.getCurrencyType() == "ETH" && (tx.getAmount() == 100.0L || tx.getAmount() == 2.0L)) ++right;
            return right;
        };
        CHECK(namesItsCoin(*tm) == 2);
        CHECK(namesItsCoin(restored) == 2);
        checkLedgersSurviveLoad(restored, (std::string("restoredfee") + fee).c_str());
        const std::string dir = std::filesystem::temp_directory_path().string() + "/nf_restored_fee_" + fee + "/";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        CHECK(restored.saveData(dir));
        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(loaded.getTransactions().size() == restored.getTransactions().size());
        CHECK(namesItsCoin(loaded) == 2);
        std::filesystem::remove_all(dir);
    }

    SECTION("own export: detected from its header (v1, v2 and v3)");
    {
        CHECK(TransactionParser::detectMode({CsvExport::kHeaderLine}) == Mode::OwnExport);
        CHECK(TransactionParser::detectMode({CsvExport::kHeaderLineV2}) == Mode::OwnExport);
        CHECK(TransactionParser::detectMode({CsvExport::kHeaderLineV1}) == Mode::OwnExport);
    }

    SECTION("own export: export -> restore -> export is the identity (CDC)");
    {
        auto lines = loadFixture("cdc_crypto.csv");
        lines.push_back("2023-07-01 10:00:00,BTC -> EUR,BTC,-0.1,EUR,300,USD,320,320,crypto_viban_exchange,");
        lines.push_back(cdcLine("2023-07-02 10:00:00", "DOGE", "-5", "1", "dust_conversion_debited"));
        lines.push_back(cdcLine("2023-07-03 10:00:00", "ETH", "0.5", "900", "crypto_deposit"));
        auto tm = buildTmFromCdcLines(lines);
        checkExportRestores(*tm);
    }

    SECTION("own export: a description spanning lines survives export -> restore -> export");
    {
        auto tm = buildTmFromCdcLines({
                CDC_HEADER,
                "2022-01-10 10:00:00,\"Buy\nsecond line\",BTC,0.1,,,EUR,3000,3000,crypto_purchase,",
                "2022-01-11 10:00:00,Buy,ETH,1,,,EUR,2000,2000,crypto_purchase,",
        });
        CHECK(tm->getTransactions().size() == 2);
        checkExportRestores(*tm);
    }

    SECTION("own export: a file already inside a restore appends nothing");
    {
        auto lines = loadFixture("cdc_crypto.csv");
        auto tm = buildTmFromCdcLines(lines);
        BalanceSheet empty;
        std::tm now{};
        TransactionManager restored;
        std::string section;
        restored.restoreOwnExport(fileLines(CsvExport::buildCsvFile(*tm, empty, now)), section);
        const auto before = restored.getWallets().at("BTC").getBalance();
        TransactionParser again(lines);
        again.parseFromCsv(Mode::CDC);
        auto rows = again.getTransactions();
        restored.appendTransactions(rows, Mode::CDC);
        CHECK(restored.getWallets().at("BTC").getBalance() == before);
        CHECK(restored.getDuplicateSkips() > 0);
    }

    SECTION("own export: export -> restore -> export is the identity (BlockPit)");
    {
        auto lines = loadFixture("blockpit_export.csv");
        lines.push_back(bpLine("01.11.2026 10:00:00", "Bitpanda", "Trade", "BTC", "0.002", "EUR", "120"));
        lines.push_back(bpLine("02.11.2026 10:00:00", "Kraken", "Trade", "EUR", "50", "ETH", "0.02",
                               "KFEE", "300"));
        auto tm = buildTmFromBlockPitLines(lines);
        checkExportRestores(*tm);
    }

    SECTION("own export: export -> restore -> export is the identity (Kraken buy paid from sale cash)");
    {
        auto lines = loadFixture("kraken_trades.csv");
        if (!lines.empty()) {
            TransactionParser parser({
                    lines[0],
                    R"("T1","O1","XXBTZEUR","2024-03-01 10:00:00","buy","limit",50000.0,100.0,0.5,0.002,0.0,"x","L1")",
                    R"("T2","O2","XXBTZEUR","2024-03-02 10:00:00","sell","limit",60000.0,60.0,0.5,0.001,0.0,"x","L2")",
                    R"("T3","O3","XETHZEUR","2024-03-03 10:00:00","buy","limit",3000.0,80.0,0.5,0.02,0.0,"x","L3")",
            });
            parser.parseFromCsv(Mode::Kraken);
            TransactionManager tm;
            tm.setTransactions(parser.getTransactions(), Mode::Kraken);
            tm.processTransactions();
            checkExportRestores(tm);
        }
    }

    SECTION("own export: export -> restore -> export is the identity (Curve card, 10k CDC)");
    {
        TransactionParser parser(loadFixture("curve_card.csv"));
        parser.parseFromCsv(Mode::CurveCard);
        TransactionManager card;
        card.setTransactions(parser.getTransactions(), Mode::CurveCard);
        card.processTransactions();
        checkExportRestores(card);
        auto big = buildTmFromCdcLines(loadFixture("blockpit_10k.csv"));
        checkExportRestores(*big);
    }

    SECTION("own export: a v1 file restores the sheet section only");
    {
        TransactionManager tm;
        std::string section;
        const size_t rows = tm.restoreOwnExport(
                {CsvExport::kHeaderLineV1,
                 "2026-03-02;09:00;BTC;crypto;crypto_purchase;0.5;BTC;BTC;buy",
                 CsvExport::kBalanceSheetMarker,
                 "A;fx-2;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-",
                 "# exported 2026-04-01T12:00:00 by cdcsvparser"},
                section);
        CHECK(rows == 0);
        CHECK(tm.getFailedLines() == 1);
        CHECK(tm.isReady());
        CHECK(tm.getWallets().empty());
        CHECK(section == "A;fx-2;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-");

        TransactionManager other;
        CHECK(other.restoreOwnExport({CDC_HEADER}, section) == 0);
        CHECK(!other.isReady());
    }

    SECTION("own export: a file that restores nothing keeps the current model");
    {
        auto &dh = DataHolder::getInstance();
        CHECK(initWithData(loadFixture("cdc_crypto.csv"), Mode::CDC, "tests.log", 0));
        const size_t walletsBefore = dh.getTransactionManager()->getWallets().size();
        CHECK(walletsBefore > 0);
        CHECK(!initWithData({CsvExport::kHeaderLine, CsvExport::kBalanceSheetMarker,
                             "# exported 2026-04-01T12:00:00 by cdcsvparser"},
                            Mode::OwnExport, "tests.log", 0));
        CHECK(dh.getTransactionManager()->getWallets().size() == walletsBefore);
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }

    SECTION("own export: the C surface restores, the sheet only into an empty sheet");
    {
        auto &dh = DataHolder::getInstance();
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        auto clearSheet = [&dh]() {
            for (const std::string kind: {"L", "A", "G", "AL", "T", "CM", "BG", "W", "DD"}) {
                for (std::string line: dh.sheetList(kind)) {
                    if (line.rfind(kind + ";", 0) == 0) line.erase(0, kind.size() + 1);
                    dh.sheetDelete(kind + line.substr(0, line.find(';')));
                }
            }
        };
        clearSheet();
        CHECK(dh.getSheet().serialize(SheetSerde::todayWallClock()).empty());
        const std::vector<std::string> file{
                CsvExport::kHeaderLineV2,
                "2026-03-02;09:00;BTC;crypto;crypto_purchase;0.5;BTC;BTC;buy;0.5;0;500",
                CsvExport::kBalanceSheetMarker,
                "A;fx-9;Car;VEHICLE;9000;2025-06-15T14:05:09;-",
                "# exported 2026-04-01T12:00:00 by cdcsvparser"};
        CHECK(initWithData(file, Mode::OwnExport, "tests.log", 0));
        CHECK(dh.isInitialized());
        CHECK(dh.sheetList("A").size() == 1);
        CHECK_NEAR(static_cast<double>(dh.getTransactionManager()->getWallets().at("BTC").getMoneySpent()),
                   500.0, 1e-12);

        // A re-parse (fast start) keeps what the user changed since.
        CHECK(dh.sheetDelete("Afx-9"));
        CHECK(dh.sheetSet("A;fx-8;Bike;VEHICLE;900;2025-06-15T14:05:09;-"));
        CHECK(initWithData(file, Mode::OwnExport, "tests.log", 0));
        const auto assets = dh.sheetList("A");
        CHECK(assets.size() == 1);
        CHECK(!assets.empty() && assets[0].rfind("A;fx-8;", 0) == 0);

        CHECK(!appendWithData(file, Mode::OwnExport, "tests.log", 0));
        clearSheet();
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }
}

static std::unique_ptr<TransactionManager> tmFromLines(const std::vector<std::string> &lines, Mode mode) {
    auto tm = std::make_unique<TransactionManager>();
    TransactionParser parser(lines);
    parser.parseFromCsv(mode);
    tm->setTransactions(parser.getTransactions(), mode);
    tm->processTransactions();
    return tm;
}

static bool hasLine(const std::vector<std::string> &lines, const std::string &line) {
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

// Securities and the broker's income / tax rows: KESt 27.5 % on realized
// gains (moving average per ISIN) and dividends, 25 % on interest; withheld
// from 2025 on, owed before; the drill-down lists name the rows.
void testLoadFitsASmallThreadStack() {
    SECTION("load: a save opens on a thread with 512 KB of stack (the default of an iOS worker)");
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "CRO", "10", "1", "crypto_purchase")});
    static std::string dir;
    dir = (std::filesystem::temp_directory_path() / "nf_tx_core_small_stack").string() + "/";
    std::filesystem::create_directories(dir);
    CHECK(tm->saveData(dir));
    static size_t rows;
    rows = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    CHECK(pthread_attr_setstacksize(&attr, 512 * 1024) == 0);
    pthread_t thread;
    CHECK(pthread_create(&thread, &attr, [](void *) -> void * {
        TransactionManager loaded;
        loaded.loadData(dir);
        rows = loaded.getTransactions().size();
        return nullptr;
    }, nullptr) == 0);
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attr);
    CHECK(rows == 1);
    std::filesystem::remove_all(dir);
}

void testTaxSecurities() {
    SECTION("tax: securities realized at the moving average, dividends, interest, withheld vs owed");
    {
        int nextId = 900000;
        auto row = [&nextId](const char *when, const char *currency, double amount, double native,
                             const char *kind, const std::string &to = "", double toAmount = 0,
                             const std::string &hash = "", const std::string &notes = "EUR",
                             const std::string &description = "") {
            TransactionStruct s;
            s.transactionId = nextId++;
            s.transactionDate = TimestampConverter::stringToTm(when);
            s.currencyType = currency;
            s.amount = amount;
            s.nativeAmount = native;
            s.transactionTypeString = kind;
            s.transactionType = ttConverter(kind);
            s.toCurrencyType = to;
            s.toAmount = toAmount;
            s.transactionHash = hash;
            s.notes = notes;
            s.description = description;
            BaseTransaction tx;
            tx.setTransactionData(s);
            return tx;
        };
        const std::vector<BaseTransaction> rows{
                row("2024-02-01 10:00:00", "IE00B4L5Y983", 10, 1000, "crypto_purchase"),
                row("2024-06-01 10:00:00", "IE00B4L5Y983", 10, 1200, "crypto_purchase"),
                row("2024-09-01 10:00:00", "IE00B4L5Y983", -5, -650, "crypto_viban_exchange", "EUR", 650),
                row("2024-10-01 10:00:00", "EUR", 20, 0, "Trade Republic Ertrag"),
                // a manual sale: its note is no currency
                row("2025-03-01 10:00:00", "IE00B4L5Y983", -5, -500, "crypto_purchase", "", 0, "manual:x", "Apple"),
                row("2025-03-02 10:00:00", "EUR", -5.5, -5.5, "Trade Republic Steuern"),
                // From 2025 the statement shows interest net of the 25 % KESt:
                // 7.50 received = 10 gross, 2.50 withheld.
                row("2025-04-25 10:00:00", "EUR", 7.5, 0, "Trade Republic Zinsen"),
                // A debit typed "Ertrag" (TR's "Dividend equivalent"): the KESt
                // on a fund's deemed distribution - 2.75 tax = 10 deemed income,
                // which also raises the fund's basis.
                row("2025-05-01 10:00:00", "EUR", -2.75, 0, "Trade Republic Ertrag", "", 0, "", "EUR",
                    "Dividend equivalent for ISIN IE00B4L5Y983"),
                // A statement sale with a gain: its proceeds are net of the tax.
                row("2025-06-01 10:00:00", "IE00B4L5Y983", -1, -150, "crypto_viban_exchange", "EUR", 150, "trs:"),
                // A net dividend: 7.25 received = 10 gross at 27.5 %.
                row("2025-07-01 10:00:00", "EUR", 7.25, 0, "Trade Republic Ertrag"),
        };
        CHECK(Tax::needs(rows).empty());   // all EUR: nothing to price
        const auto out = Tax::compute(rows, "");
        auto has = [&out](const std::string &line) {
            return std::find(out.begin(), out.end(), line) != out.end();
        };
        CHECK(has("TS;2024;100;0;20;0;120;33;0;OWED;1;0"));
        // kest = 27.5 % of (39 - 50 + 10 + 10) + 25 % of 10; withheld =
        // 5.50 + 2.50 + 2.75 + 2.75.
        CHECK(has("TS;2025;39;50;10;10;19;4.975;13.5;WITHHELD;2;10"));
        CHECK(has("TSD;2025-06-01;IE00B4L5Y983;1;150;111;39;981"));
        CHECK(has("TW;NETSALE;2025;1"));
        CHECK(has("TDF;2024;IE00B4L5Y983;-"));     // held at the end of 2024, nothing entered
        CHECK(has("TSD;2024-09-01;IE00B4L5Y983;5;650;550;100;994"));
        CHECK(has("TSD;2025-03-01;IE00B4L5Y983;5;500;550;-50;892"));
        CHECK(has("TW;DEEMED;2024;0"));            // a fund held over the end of 2024
        CHECK(!has("TW;DEEMED;2025;0"));           // the broker withholds from 2025
        CHECK(has("TI;SSELL:2024;900002"));
        CHECK(has("TI;SSELL:2025;900004,900008"));
        CHECK(has("TI;DIV:2024;900003"));
        // Tax paid: the tax row, the interest's withheld share, the
        // deemed-distribution KESt, the dividend's withheld share.
        CHECK(has("TI;TAXPAID:2025;900005,900006,900007,900009"));
        CHECK(has("TI;INT:2025;900006"));
        CHECK(has("TI;DIV:2025;900009"));
        for (const auto &l: out) CHECK(l.rfind("TY;", 0) != 0);   // no crypto year

        // The fund's deemed distribution for 2024 entered: taxed in 2024,
        // the flag goes, and the basis of the 15 shares held rises by it
        // (1650 + 30), so the 2025 sale is not taxed on it again.
        const Tax::DeemedEntries deemed2024{{{2024, "IE00B4L5Y983"}, 30.0}};
        const Tax::DeemedEntries deemed2023{{{2023, "IE00B4L5Y983"}, 99.0}};
        const auto withDeemed = Tax::compute(rows, "", deemed2024);
        auto hasD = [&withDeemed](const std::string &line) {
            return std::find(withDeemed.begin(), withDeemed.end(), line) != withDeemed.end();
        };
        CHECK(hasD("TS;2024;100;0;20;0;150;41.25;0;OWED;1;30"));
        CHECK(hasD("TDF;2024;IE00B4L5Y983;30"));
        CHECK(!hasD("TW;DEEMED;2024;0"));
        CHECK(hasD("TSD;2025-03-01;IE00B4L5Y983;5;500;560;-60;892"));
        CHECK(hasD("TS;2025;37;60;10;10;7;2.5;13.5;WITHHELD;2;10"));
        // An entry for a fund not held at that year's end changes nothing.
        CHECK(Tax::compute(rows, "", deemed2023) == out);
    }

    SECTION("tax: deemed distributions of funds held at the end of a withholding year");
    {
        int nextId = 905000;
        auto row = [&nextId](const char *when, const char *currency, double amount, double native,
                             const char *kind, const std::string &description = "") {
            TransactionStruct s;
            s.transactionId = nextId++;
            s.transactionDate = TimestampConverter::stringToTm(when);
            s.currencyType = currency;
            s.amount = amount;
            s.nativeAmount = native;
            s.transactionTypeString = kind;
            s.transactionType = ttConverter(kind);
            s.notes = "EUR";
            s.transactionHash = "trc:" + std::to_string(s.transactionId);
            s.description = description;
            BaseTransaction tx;
            tx.setTransactionData(s);
            return tx;
        };
        const std::string share = "IE00B4L5Y983", flat = "LU0274208692", none = "IE00BK5BQT80";
        const std::vector<BaseTransaction> rows{
                row("2024-02-01 10:00:00", share.c_str(), 10, 1000, "crypto_purchase"),
                row("2025-04-28 10:00:00", flat.c_str(), 2, 200, "crypto_purchase"),
                row("2025-04-28 10:00:00", none.c_str(), 3, 300, "crypto_purchase"),
                // 2.75 KESt = 10 deemed income on 10 shares: 1 per share. It
                // covers 2024 (before the withholding years: no effect).
                row("2025-05-01 10:00:00", "EUR", -2.75, 0, "Trade Republic Ertrag", "Dividend equivalent for ISIN " + share),
                // 5.50 = 20 on 10 shares, booked in 2026: covers 2025.
                row("2026-06-01 10:00:00", "EUR", -5.5, 0, "Trade Republic Ertrag", "Dividend equivalent for ISIN " + share),
        };
        const auto needs = Tax::needs(rows, 2027);
        auto needed = [&needs](const std::string &line) {
            return std::find(needs.begin(), needs.end(), line) != needs.end();
        };
        for (const auto &isin: {share, flat, none})
            for (const char *day: {"2024-12-31", "2025-12-31", "2026-12-31"})
                CHECK(needed("PX;" + isin + ";" + day));
        CHECK(!needed("PX;" + share + ";2023-12-31"));   // 2024 is no withholding year
        CHECK(!needed("PX;" + share + ";2027-12-31"));   // 2027 is open
        CHECK(Tax::needs(rows).size() < needs.size());  // 0 = up to the last row's year

        const std::string prices = "PX;" + flat + ";2024-12-31;100|PX;" + flat + ";2025-12-31;110|PX;" + flat +
                                   ";2026-12-31;160";
        const Tax::DeemedEntries entered{
                {{2025, share}, 30.0}, {{2026, share}, 40.0}, {{2025, none}, 12.0}};
        const auto out = Tax::compute(rows, prices, entered, {}, {}, 2027);
        auto has = [&out](const std::string &line) {
            return std::find(out.begin(), out.end(), line) != out.end();
        };
        // Covered by the 2026 row: the entry would count twice.
        CHECK(has("TDC;2025;" + share + ";30"));
        CHECK(!has("TDF;2025;" + share + ";30"));
        // Not covered, entered: counted like before 2025.
        CHECK(has("TDF;2026;" + share + ";40"));
        CHECK(has("TDF;2025;" + none + ";12"));
        // Flat rule: 90 % of the gain, at least 10 % of the year-end price.
        CHECK(has("TDE;2025;" + flat + ";2;22;FLAT;11;-"));
        CHECK(has("TDE;2026;" + flat + ";2;90;FLAT;45;-"));
        CHECK(has("TDE;2026;" + none + ";3;-;NONE;-;-"));
        CHECK(!has("TW;DEEMED;2025;0"));
        CHECK(!has("TW;DEEMED;2026;0"));
        for (const auto &l: out) CHECK(l.rfind("TDE;2027;", 0) != 0 && l.rfind("TDF;2027;", 0) != 0);

        // Without the entry for 2026 the last broker row gives the per-share estimate.
        const auto estimated = Tax::compute(rows, prices, {}, {}, {}, 2027);
        CHECK(std::find(estimated.begin(), estimated.end(),
                        "TDE;2026;" + share + ";10;20;SHARE;2;2026-06-01") != estimated.end());
        // A broker row counts in the year it is booked; the counted entries
        // add to their years: 2025 = 10 (row) + 12, 2026 = 20 (row) + 40.
        // No estimate is in a total.
        const auto deemedOf = [](const std::vector<std::string> &lines, const std::string &year) {
            for (const auto &l: lines)
                if (l.rfind("TS;" + year + ";", 0) == 0) return l.substr(l.rfind(';') + 1);
            return std::string("?");
        };
        CHECK(deemedOf(out, "2025") == "22");
        CHECK(deemedOf(out, "2026") == "60");
        CHECK(deemedOf(estimated, "2025") == "10");
        CHECK(deemedOf(estimated, "2026") == "20");
        // Without the open year the old close applies: up to the last row's year.
        const auto old = Tax::compute(rows, prices);
        for (const auto &l: old) CHECK(l.rfind("TDE;2026;", 0) != 0);
    }

    SECTION("tax: the transaction export's gross income with its own tax rows");
    {
        int nextId = 910000;
        auto row = [&nextId](const char *when, const char *currency, double amount, double native,
                             const char *kind, const std::string &to = "", double toAmount = 0) {
            TransactionStruct s;
            s.transactionId = nextId++;
            s.transactionDate = TimestampConverter::stringToTm(when);
            s.currencyType = currency;
            s.amount = amount;
            s.nativeAmount = native;
            s.transactionTypeString = kind;
            s.transactionType = ttConverter(kind);
            s.toCurrencyType = to;
            s.toAmount = toAmount;
            s.notes = "EUR";
            BaseTransaction tx;
            tx.setTransactionData(s);
            return tx;
        };
        const std::vector<BaseTransaction> rows{
                row("2025-01-10 10:00:00", "IE00BK5BQT80", 10, 1000, "crypto_purchase"),
                row("2025-02-01 10:00:00", "EUR", 10, 0, "Trade Republic Zinsen (brutto)"),
                row("2025-02-01 10:00:00", "EUR", -2.5, -2.5, "Trade Republic Steuern"),
                row("2025-03-01 10:00:00", "EUR", 10, 0, "Trade Republic Ertrag (brutto)"),
                row("2025-03-01 10:00:00", "EUR", -2.75, -2.75, "Trade Republic Steuern"),
                row("2025-04-01 10:00:00", "IE00BK5BQT80", -5, -600, "crypto_viban_exchange", "EUR", 600),
                row("2025-04-01 10:00:00", "EUR", -27.5, -27.5, "Trade Republic Steuern"),
        };
        const auto out = Tax::compute(rows, "");
        auto has = [&out](const std::string &line) {
            return std::find(out.begin(), out.end(), line) != out.end();
        };
        // Nothing grossed up a second time; what was withheld is the KESt.
        CHECK(has("TS;2025;100;0;10;10;120;32.75;32.75;WITHHELD;1;0"));
        for (const auto &l: out) CHECK(l.rfind("TW;NETSALE;", 0) != 0);
    }

    SECTION("tax: crypto rows name their figures for the drill-down");
    {
        auto tm = buildTmFromCdcLines({
                cdcLine("2023-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase"),
                cdcLine("2023-02-01 10:00:00", "BTC", "0.1", "0", "crypto_earn_interest_paid"),
                "2023-03-01 10:00:00,BTC -> EUR,BTC,-0.5,EUR,300,EUR,300,300,crypto_viban_exchange,",
                cdcLine("2023-04-01 10:00:00", "BTC", "1", "1", "mystery_kind"),
        });
        const auto out = Tax::compute(tm->getTransactions(), "");
        size_t refs = 0;
        for (const auto &l: out) {
            if (l.rfind("TI;SELL:2023;", 0) == 0 || l.rfind("TI;INCOME:2023;", 0) == 0 ||
                l.rfind("TI;SKIPPED:mystery_kind;", 0) == 0)
                ++refs;
        }
        CHECK(refs == 3);
    }
}

void testTaxOverview() {
    DataHolder::getInstance().resetForTests();
    SECTION("tax: FIFO across Alt and Neu, moving-average Neu basis, rewards at 0 (hand fixture)");
    {
        // CDC with EUR natives: no prices needed.
        auto tm = tmFromLines({
                CDC_HEADER,
                "2020-06-01 10:00:00,Buy,BTC,1,,,EUR,8000,8800,crypto_purchase,",
                "2021-06-01 10:00:00,Buy,BTC,1,,,EUR,30000,33000,crypto_purchase,",
                "2022-01-01 10:00:00,Buy,BTC,1,,,EUR,40000,44000,crypto_purchase,",
                "2023-03-01 10:00:00,BTC -> EUR,BTC,-1.5,EUR,30000,EUR,30000,32000,crypto_viban_exchange,",
                "2023-05-01 10:00:00,Earn,ETH,0.1,,,EUR,150,160,crypto_earn_interest_paid,",
                "2024-02-01 10:00:00,BTC -> EUR,BTC,-1.5,EUR,60000,EUR,60000,64000,crypto_viban_exchange,",
                "2024-03-01 10:00:00,ETH -> EUR,ETH,-0.1,EUR,300,EUR,300,320,crypto_viban_exchange,",
        }, Mode::CDC);
        CHECK(Tax::needs(tm->getTransactions()).empty());
        const auto out = Tax::compute(tm->getTransactions(), "");
        // 2023: 1 Alt (tax-free, 20000 of the proceeds) + 0.5 Neu at the
        // 35000 average (basis 17500, proceeds 10000 -> loss 7500). The Earn
        // interest is income on receipt (150), not a reward at cost 0.
        CHECK(hasLine(out, "TY;2023;0;7500;20000;-7350;0;1;0;0;0;150"));
        CHECK(hasLine(out, "TD;2023-03-01;BTC;1;20000;8000;12000;ALT"));
        CHECK(hasLine(out, "TD;2023-03-01;BTC;0.5;10000;17500;-7500;NEU"));
        // 2024: the 1.5 Neu left (basis 52500) for 60000 -> +7500; the
        // interest ETH (cost 150, its value on receipt) for 300 -> +150;
        // 27.5 % of 7650 = 2103.75.
        CHECK(hasLine(out, "TY;2024;7650;0;0;7650;2103.75;2;0;0;0;0"));
        CHECK(hasLine(out, "TD;2024-02-01;BTC;1.5;60000;52500;7500;NEU"));
        CHECK(hasLine(out, "TD;2024-03-01;ETH;0.1;300;150;150;NEU"));
        CHECK(hasLine(out, "TC;2023;-7350;0;0;0"));
        CHECK(hasLine(out, "TC;2024;7650;0;2103.75;0"));
    }

    SECTION("tax: USD natives convert at the day's rate; a sale beyond the lots is flagged");
    {
        auto tm = tmFromLines({
                CDC_HEADER,
                "2022-01-10 10:00:00,Buy,ETH,1,,,USD,3000,3000,crypto_purchase,",
                "2022-06-10 10:00:00,ETH -> EUR,ETH,-1.5,EUR,3000,USD,3150,3150,crypto_viban_exchange,",
        }, Mode::CDC);
        const auto needs = Tax::needs(tm->getTransactions());
        // The CDC row keeps no to-side: the sale's proceeds are its native
        // (USD) amount too.
        CHECK(needs == std::vector<std::string>({"FX;USD;2022-01-10", "FX;USD;2022-06-10"}));
        const auto out = Tax::compute(tm->getTransactions(), "FX;USD;2022-01-10;0.9|FX;USD;2022-06-10;0.95");
        // Cost 3000 USD * 0.9 = 2700; 1.5 sold of 1 held: the 0.5 beyond the
        // lots has basis 0. Proceeds 3150 USD * 0.95 = 2992.5 -> gain 292.5.
        CHECK(hasLine(out, "TD;2022-06-10;ETH;1.5;2992.5;2700;292.5;NEU"));
        CHECK(hasLine(out, "TW;UNCOVERED;ETH;0.5"));
        const auto noRate = Tax::compute(tm->getTransactions(), "FX;USD;2022-06-10;0.95");
        CHECK(hasLine(noRate, "TW;NOPRICE;USD;2022-01-10"));
        CHECK(!hasLine(noRate, "TW;NOPRICE;USD;2022-06-10"));
        // A year valued with a missing price is flagged, complete ones are not.
        CHECK(hasLine(noRate, "TW;INCOMPLETE;2022;1"));
        CHECK(!hasLine(out, "TW;INCOMPLETE;2022;1"));
        const auto noRates = Tax::compute(tm->getTransactions(), "");
        CHECK(hasLine(noRates, "TW;INCOMPLETE;2022;2"));
    }

    SECTION("tax: float dust left after a sale is not an uncovered oversale");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.01.2023 10:00:00", "Kraken", "Trade", "EUR", "3000", "ETH", "0.3"),
                bpLine("01.02.2023 10:00:00", "Kraken", "Trade", "ETH", "0.1", "EUR", "1000"),
                bpLine("01.03.2023 10:00:00", "Kraken", "Trade", "ETH", "0.2", "EUR", "2000"),
        }, Mode::BlockPit);
        // 0.3 - 0.1 leaves 0.19999999999999998: the second sale's 2.8e-17
        // beyond it is rounding, not a sale beyond the known buys.
        const auto out = Tax::compute(tm->getTransactions(), "");
        CHECK(std::none_of(out.begin(), out.end(),
                           [](const std::string &l) { return l.rfind("TW;UNCOVERED;", 0) == 0; }));
    }

    SECTION("tax: an incoming transfer marked as a payment is income, as a gift carries the donor's cost");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.02.2024 10:00:00", "Kraken", "Deposit", "", "", "ETH", "1"),
                bpLine("01.03.2024 10:00:00", "Kraken", "Deposit", "", "", "BTC", "0.1"),
                bpLine("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "3000"),
                bpLine("01.07.2024 10:00:00", "Kraken", "Trade", "BTC", "0.1", "EUR", "6000"),
        }, Mode::BlockPit);
        const std::string px = "PX;ETH;2024-02-01;2000|PX;BTC;2024-03-01;5000";
        const auto plain = Tax::compute(tm->getTransactions(), px);
        // Unmarked: both valued on arrival, no income.
        CHECK(hasLine(plain, "TD;2024-06-01;ETH;1;3000;2000;1000;NEU;D"));
        CHECK(hasLine(plain, "TD;2024-07-01;BTC;0.1;6000;500;5500;NEU;D"));
        CHECK(std::none_of(plain.begin(), plain.end(), [](const std::string &l) { return l.rfind("TOI;", 0) == 0; }));

        // ETH a payment, BTC a gift whose donor bought it in 2020 for 300.
        const std::vector<Tax::Received> marks{
                {"ETH", "2024-02-01 10:00", 1.0, false, -1, ""},
                {"BTC", "2024-03-01 10:00", 0.1, true, 300.0, "2020-06-01"},
        };
        const auto out = Tax::compute(tm->getTransactions(), px, {}, {}, marks);
        CHECK(hasLine(out, "TOI;2024;2000"));
        CHECK(hasLine(out, "TD;2024-06-01;ETH;1;3000;2000;1000;NEU;D"));
        // The donor's 2020 buy: Alt, tax-free.
        CHECK(hasLine(out, "TD;2024-07-01;BTC;0.1;6000;300;5700;ALT;D"));

        // A gift without the donor's cost: basis 0 + the warning.
        const std::vector<Tax::Received> bare{{"BTC", "2024-03-01 10:00", 0.1, true, -1, ""}};
        const auto noCost = Tax::compute(tm->getTransactions(), px, {}, {}, bare);
        CHECK(hasLine(noCost, "TD;2024-07-01;BTC;0.1;6000;0;6000;NEU;D"));
        CHECK(hasLine(noCost, "TW;GIFTBASIS;BTC;2024-03-01"));
        // Another amount does not match the mark.
        const std::vector<Tax::Received> other{{"BTC", "2024-03-01 10:00", 0.2, true, -1, ""}};
        CHECK(!hasLine(Tax::compute(tm->getTransactions(), px, {}, {}, other), "TW;GIFTBASIS;BTC;2024-03-01"));
    }

    SECTION("tax: transfer in at market value, an Alt swap is a tax-free sale at market value (BlockPit)");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.01.2020 10:00:00", "Kraken", "Deposit", "", "", "BTC", "1"),
                bpLine("01.01.2023 10:00:00", "Kraken", "Trade", "BTC", "1", "ETH", "20"),
                bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "ETH", "20", "EUR", "30000"),
        }, Mode::BlockPit);
        const auto needs = Tax::needs(tm->getTransactions());
        CHECK(hasLine(needs, "PX;BTC;2020-01-01"));
        // The Alt swap realizes at the BTC's market value on the swap day.
        CHECK(hasLine(needs, "PX;BTC;2023-01-01"));
        const auto out = Tax::compute(tm->getTransactions(), "PX;BTC;2020-01-01;6000|PX;BTC;2023-01-01;15000");
        // The Alt BTC (cost 6000) swapped at 15000: tax-free; the ETH is
        // Neu at 15000; sold for 30000 -> a taxable 15000.
        CHECK(hasLine(out, "TD;2023-01-01;BTC;1;15000;6000;9000;ALT"));
        CHECK(hasLine(out, "TY;2023;0;0;15000;0;0;1;0;0;0;0"));
        CHECK(hasLine(out, "TD;2024-01-01;ETH;20;30000;15000;15000;NEU;D"));
        CHECK(hasLine(out, "TY;2024;15000;0;0;15000;4125;1;0;0;0;0"));
        // Without the swap day's price: flagged, the ETH at cost 0.
        const auto noPx = Tax::compute(tm->getTransactions(), "PX;BTC;2020-01-01;6000");
        CHECK(hasLine(noPx, "TW;NOPRICE;BTC;2023-01-01"));
        CHECK(hasLine(noPx, "TD;2024-01-01;ETH;20;30000;0;30000;NEU;D"));
    }

    SECTION("tax: two swap rows in one minute each carry their own basis (BlockPit)");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.01.2023 10:00:00", "Kraken", "Trade", "EUR", "10000", "BTC", "1"),
                bpLine("01.01.2023 11:00:00", "Kraken", "Trade", "EUR", "1000", "SOL", "10"),
                bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "BTC", "1", "ETH", "20"),
                bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "SOL", "10", "ADA", "1000"),
                bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "ETH", "20", "EUR", "30000"),
                bpLine("01.02.2024 10:00:00", "Kraken", "Trade", "ADA", "1000", "EUR", "1500"),
        }, Mode::BlockPit);
        const auto out = Tax::compute(tm->getTransactions(), "");
        CHECK(hasLine(out, "TD;2024-01-01;ETH;20;30000;10000;20000;NEU;D"));
        CHECK(hasLine(out, "TD;2024-02-01;ADA;1000;1500;1000;500;NEU;D"));
    }

    SECTION("tax: a Kraken trade quoted in a coin is a swap that carries the basis");
    {
        auto tm = tmFromLines({
                R"("txid","ordertxid","pair","time","type","ordertype","price","cost","fee","vol","margin","misc","ledgers")",
                R"("T1","O1","XXBTZEUR","2023-01-01 10:00:00","buy","limit",10000.0,10000.0,0.0,1.0,0.0,"x","L1")",
                R"("T2","O2","XETHXXBT","2023-06-01 10:00:00","buy","limit",0.05,0.5,0.0,10.0,0.0,"x","L2")",
                R"("T3","O3","XETHZEUR","2024-01-01 10:00:00","sell","limit",2000.0,20000.0,0.0,10.0,0.0,"x","L3")",
        }, Mode::Kraken);
        CHECK(Tax::needs(tm->getTransactions()).empty());
        const auto out = Tax::compute(tm->getTransactions(), "");
        // Half the BTC (basis 5000) became the 10 ETH, sold for 20000.
        CHECK(hasLine(out, "TD;2024-01-01;ETH;10;20000;5000;15000;NEU"));
        CHECK(!hasLine(out, "TW;UNCOVERED;ETH;10"));
    }

    SECTION("tax: before 1.3.2022 the speculation rule - held at most a year vs longer, Neu always (hand fixture)");
    {
        auto tm = tmFromLines({
                CDC_HEADER,
                "2020-02-01 10:00:00,Buy,BTC,1,,,EUR,8000,8800,crypto_purchase,",
                "2020-12-01 10:00:00,Buy,BTC,1,,,EUR,15000,16500,crypto_purchase,",
                "2021-01-15 10:00:00,BTC -> EUR,BTC,-1,EUR,30000,EUR,30000,31000,crypto_viban_exchange,",
                "2021-06-01 10:00:00,Buy,ETH,10,,,EUR,20000,22000,crypto_purchase,",
                "2021-06-10 10:00:00,Earn,ETH,0.5,,,EUR,1000,1100,crypto_earn_interest_paid,",
                "2021-12-15 10:00:00,BTC -> EUR,BTC,-1,EUR,40000,EUR,40000,41000,crypto_viban_exchange,",
                "2021-12-20 10:00:00,ETH -> EUR,ETH,-2,EUR,6000,EUR,6000,6100,crypto_viban_exchange,",
                "2022-02-10 10:00:00,ETH -> EUR,ETH,-3,EUR,4000,EUR,4000,4100,crypto_viban_exchange,",
                "2022-05-01 10:00:00,ETH -> EUR,ETH,-5.5,EUR,15000,EUR,15000,15100,crypto_viban_exchange,",
        }, Mode::CDC);
        const auto out = Tax::compute(tm->getTransactions(), "");
        // 2021-01-15: the Feb-2020 lot, held under a year: speculation 22000.
        CHECK(hasLine(out, "TD;2021-01-15;BTC;1;30000;8000;22000;SPEC"));
        // 2021-12-15: the Dec-2020 lot, held over a year: tax-free.
        CHECK(hasLine(out, "TD;2021-12-15;BTC;1;40000;15000;25000;ALT"));
        // 2021-12-20: Neu (10.5 ETH, pool 20000): 2 at 3809.52 -> 2190.48.
        CHECK(hasLine(out, "TD;2021-12-20;ETH;2;6000;3809.52381;2190.47619;SPEC"));
        CHECK(hasLine(out, "TY;2021;0;0;40000;0;0;3;1;24190.47619;0;0"));
        CHECK(hasLine(out, "TW;OLDREWARD;2021;1"));
        // 2022-02-10 without the option: 3 of 8.5 (pool 16190.48) -> a
        // speculation loss of 1714.29; flagged as the option's subject.
        CHECK(hasLine(out, "TD;2022-02-10;ETH;3;4000;5714.285714;-1714.285714;SPEC"));
        CHECK(hasLine(out, "TW;OPT2022;2022;1"));
        // 2022-05-01, the new regime: 5.5 (basis 10476.19) -> 4523.81 at 27.5 %.
        CHECK(hasLine(out, "TD;2022-05-01;ETH;5.5;15000;10476.19048;4523.809524;NEU"));
        CHECK(hasLine(out, "TY;2022;4523.809524;0;0;4523.809524;1244.047619;2;0;0;1714.285714;0"));

        // With the 2022 option the Feb sale is a 27.5 % loss instead.
        const auto opt = Tax::compute(tm->getTransactions(), "", {}, {2022});
        CHECK(hasLine(opt, "TD;2022-02-10;ETH;3;4000;5714.285714;-1714.285714;NEU"));
        CHECK(hasLine(opt, "TW;OPT2022ON;2022;1"));
        CHECK(hasLine(opt, "TY;2022;4523.809524;1714.285714;0;2809.52381;772.6190476;2;0;0;0;0"));
        // The option does not reach 2021.
        CHECK(hasLine(opt, "TY;2021;0;0;40000;0;0;3;1;24190.47619;0;0"));
    }

    SECTION("tax: an old-regime swap is a sale at market value, its in coin a fresh acquisition (BlockPit)");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.01.2020 10:00:00", "Kraken", "Deposit", "", "", "BTC", "1"),
                bpLine("01.06.2020 10:00:00", "Kraken", "Trade", "BTC", "1", "ETH", "20"),
                bpLine("01.06.2021 10:00:00", "Kraken", "Deposit", "", "", "SOL", "10"),
                bpLine("01.09.2021 10:00:00", "Kraken", "Trade", "SOL", "10", "ADA", "1000"),
                bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "ETH", "20", "EUR", "30000"),
                bpLine("01.02.2024 10:00:00", "Kraken", "Trade", "ADA", "1000", "EUR", "500"),
        }, Mode::BlockPit);
        const auto needs = Tax::needs(tm->getTransactions());
        CHECK(hasLine(needs, "PX;BTC;2020-06-01"));
        CHECK(hasLine(needs, "PX;SOL;2021-09-01"));
        const auto out = Tax::compute(tm->getTransactions(),
                                      "PX;BTC;2020-01-01;6000|PX;BTC;2020-06-01;8000|PX;SOL;2021-06-01;30|"
                                      "PX;SOL;2021-09-01;100");
        // Alt BTC held five months: speculation 2000; the ETH is a fresh
        // Alt lot at 8000 and its 2024 sale tax-free.
        CHECK(hasLine(out, "TD;2020-06-01;BTC;1;8000;6000;2000;SPEC"));
        CHECK(hasLine(out, "TD;2024-01-01;ETH;20;30000;8000;22000;ALT;D"));
        // Neu SOL swapped in 2021: speculation 700; the ADA is Neu at 1000,
        // its 2024 sale a 27.5 % loss of 500.
        CHECK(hasLine(out, "TD;2021-09-01;SOL;10;1000;300;700;SPEC"));
        CHECK(hasLine(out, "TD;2024-02-01;ADA;1000;500;1000;-500;NEU;D"));
        CHECK(hasLine(out, "TY;2024;0;500;30000;-500;0;2;0;0;0;0"));
        // Without the swap day's price the realization is valued 0, flagged.
        const auto noPx = Tax::compute(tm->getTransactions(), "PX;BTC;2020-01-01;6000|PX;SOL;2021-06-01;30");
        CHECK(hasLine(noPx, "TW;NOPRICE;BTC;2020-06-01"));
        CHECK(hasLine(noPx, "TW;INCOMPLETE;2020;1"));
    }

    SECTION("tax: a manual sale is a disposal; a manual note is no currency code");
    {
        auto manual = [](const char *id, const char *time, ManualType type, double amount, double eur,
                         const char *note) {
            ManualTx t;
            t.id = id;
            t.time = time;
            t.type = type;
            t.symbol = "BTC";
            t.amount = amount;
            t.eur = eur;
            t.note = note;
            return DataHolder::manualRow(t);
        };
        const std::vector<BaseTransaction> rows = {
                manual("m1", "2024-01-10T10:00:00", ManualType::Buy, 1.0, 30000.0, "DCA buy"),
                manual("m2", "2024-06-10T10:00:00", ManualType::Sell, 0.5, 30000.0, "ATH"),
        };
        CHECK(Tax::needs(rows).empty());
        const auto out = Tax::compute(rows, "");
        CHECK(hasLine(out, "TD;2024-06-10;BTC;0.5;30000;15000;15000;NEU"));
        CHECK(hasLine(out, "TY;2024;15000;0;0;15000;4125;1;0;0;0;0"));
        for (const auto &l: out) CHECK(l.rfind("TW;", 0) != 0);
    }

    SECTION("tax: the query surface over the fixture exports");
    {
        auto &dh = DataHolder::getInstance();
        CHECK(initWithData(loadFixture("cdc_crypto.csv"), Mode::CDC, "tests.log", 0));
        const auto needs = dh.query("TAXNEEDS");
        CHECK(!needs.empty());   // the fixture's natives are USD
        std::string prices;
        for (const auto &n: needs) prices += (prices.empty() ? "" : "|") + n + ";0.9";
        const auto out = dh.query("TAX;" + prices);
        bool noprice = false;
        for (const auto &l: out) noprice |= l.rfind("TW;NOPRICE;", 0) == 0;
        CHECK(!noprice);
        CHECK(initWithData(loadFixture("blockpit_export.csv"), Mode::BlockPit, "tests.log", 0));
        CHECK(!dh.query("TAX;").empty());
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }
}

void testTaxAustrianRules() {
    DataHolder::getInstance().resetForTests();
    SECTION("tax: lending interest is income on receipt, staking a reward at cost 0 (BlockPit)");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.06.2023 10:00:00", "Kraken", "Interest", "", "", "ETH", "0.5"),
                bpLine("01.06.2023 11:00:00", "Kraken", "Staking", "", "", "ETH", "0.5"),
                bpLine("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "3000"),
        }, Mode::BlockPit);
        CHECK(hasLine(Tax::needs(tm->getTransactions()), "PX;ETH;2023-06-01"));
        const auto out = Tax::compute(tm->getTransactions(), "PX;ETH;2023-06-01;2000");
        // 0.5 ETH interest at 2000 = 1000 income; the staked 0.5 at cost 0.
        CHECK(hasLine(out, "TY;2023;0;0;0;1000;275;0;1;0;0;1000"));
        // 1 ETH, cost 1000, sold for 3000.
        CHECK(hasLine(out, "TD;2024-06-01;ETH;1;3000;1000;2000;NEU;D"));
        CHECK(hasLine(out, "TY;2024;2000;0;0;2000;550;1;0;0;0;0"));
        const auto e1kv = E1kv::compute(out, {});
        CHECK(hasLine(e1kv, "KZ;2023;172;1000.00;INCOME:2023"));
        // Without its price the income counts 0 and the year is flagged.
        CHECK(hasLine(Tax::compute(tm->getTransactions(), ""), "TW;INCOMPLETE;2023;1"));
    }

    SECTION("tax: Earn interest before 1.3.2022 stays a reward; a Kraken staking reward too");
    {
        auto tm = tmFromLines({
                CDC_HEADER,
                "2022-02-01 10:00:00,Earn,ETH,0.1,,,EUR,250,260,crypto_earn_interest_paid,",
                "2022-03-01 10:00:00,Earn,ETH,0.1,,,EUR,240,250,crypto_earn_interest_paid,",
        }, Mode::CDC);
        const auto out = Tax::compute(tm->getTransactions(), "");
        CHECK(hasLine(out, "TY;2022;0;0;0;240;66;0;1;0;0;240"));
    }

    SECTION("tax: an Alt + Neu swap after the old regime - Alt at market value, Neu basis carried (CDC)");
    {
        auto tm = tmFromLines({
                CDC_HEADER,
                "2020-06-01 10:00:00,Buy,BTC,1,,,EUR,8000,8800,crypto_purchase,",
                "2022-06-01 10:00:00,Buy,BTC,1,,,EUR,20000,22000,crypto_purchase,",
                "2023-01-01 10:00:00,BTC -> ETH,BTC,-2,,,EUR,30000,30000,crypto_wallet_swap_debited,",
                "2023-01-01 10:00:00,BTC -> ETH,ETH,40,,,EUR,30000,30000,crypto_wallet_swap_credited,",
                "2024-01-01 10:00:00,ETH -> EUR,ETH,-40,EUR,50000,EUR,50000,50000,crypto_viban_exchange,",
        }, Mode::CDC);
        CHECK(hasLine(Tax::needs(tm->getTransactions()), "PX;BTC;2023-01-01"));
        const auto out = Tax::compute(tm->getTransactions(), "PX;BTC;2023-01-01;15000");
        CHECK(hasLine(out, "TD;2023-01-01;BTC;1;15000;8000;7000;ALT"));
        // ETH cost = 15000 (the Alt part's value) + 20000 (the Neu basis).
        CHECK(hasLine(out, "TD;2024-01-01;ETH;40;50000;35000;15000;NEU"));
    }

    SECTION("tax: the Neu-first choice of a year sells Neu before Alt (CDC)");
    {
        auto tm = tmFromLines({
                CDC_HEADER,
                "2020-06-01 10:00:00,Buy,BTC,1,,,EUR,8000,8800,crypto_purchase,",
                "2022-06-01 10:00:00,Buy,BTC,1,,,EUR,30000,33000,crypto_purchase,",
                "2023-06-01 10:00:00,BTC -> EUR,BTC,-1,EUR,20000,EUR,20000,21000,crypto_viban_exchange,",
        }, Mode::CDC);
        const auto fifo = Tax::compute(tm->getTransactions(), "");
        CHECK(hasLine(fifo, "TD;2023-06-01;BTC;1;20000;8000;12000;ALT"));
        const auto neu = Tax::compute(tm->getTransactions(), "", {}, {}, {}, 0, {2023});
        CHECK(hasLine(neu, "TD;2023-06-01;BTC;1;20000;30000;-10000;NEU"));
        CHECK(hasLine(neu, "TY;2023;0;10000;0;-10000;0;1;0;0;0;0"));
        // Another year's choice does not reach 2023.
        CHECK(hasLine(Tax::compute(tm->getTransactions(), "", {}, {}, {}, 0, {2024}),
                      "TD;2023-06-01;BTC;1;20000;8000;12000;ALT"));
        BalanceSheet sheet;
        CHECK(sheet.setLine("TO;n2023;2023;NEUFIRST"));
        CHECK(!sheet.setLine("TO;n2023;2023;OTHER"));
        BalanceSheet copy;
        CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
        CHECK(copy.getTaxOptions().size() == 1 && copy.getTaxOptions()[0].kind == "NEUFIRST");
    }

    SECTION("tax: crypto losses offset securities gains in the year's combined estimate");
    {
        int nextId = 910000;
        auto row = [&nextId](const char *when, const char *currency, double amount, double native,
                             const char *kind, const std::string &to = "", double toAmount = 0) {
            TransactionStruct s;
            s.transactionId = nextId++;
            s.transactionDate = TimestampConverter::stringToTm(when);
            s.currencyType = currency;
            s.amount = amount;
            s.nativeAmount = native;
            s.transactionTypeString = kind;
            s.transactionType = ttConverter(kind);
            s.toCurrencyType = to;
            s.toAmount = toAmount;
            s.notes = "EUR";
            BaseTransaction tx;
            tx.setTransactionData(s);
            return tx;
        };
        const std::vector<BaseTransaction> rows{
                row("2024-01-10 10:00:00", "BTC", 1, 10000, "crypto_purchase"),
                row("2024-01-10 11:00:00", "IE00B4L5Y983", 10, 1000, "crypto_purchase"),
                row("2024-02-10 10:00:00", "BTC", -1, -9000, "crypto_viban_exchange", "EUR", 9000),
                row("2024-03-01 10:00:00", "IE00B4L5Y983", -10, -4000, "crypto_viban_exchange", "EUR", 4000),
                row("2024-04-01 10:00:00", "EUR", 500, 0, "Trade Republic Ertrag"),
                row("2024-05-01 10:00:00", "EUR", 100, 0, "Trade Republic Zinsen"),
        };
        const auto out = Tax::compute(rows, "");
        // -1000 crypto + 3000 gain + 500 dividends = 2500 at 27.5 %, the
        // interest at 25 % with no loss against it.
        CHECK(hasLine(out, "TC;2024;2500;100;712.5;0"));
    }

    SECTION("tax: a buy and its sale in one minute run by their seconds, whatever the file order");
    {
        // Newest first: the sale's row stands above the buy's.
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.06.2023 10:00:40", "Kraken", "Trade", "ETH", "1", "EUR", "3010"),
                bpLine("01.06.2023 10:00:05", "Kraken", "Trade", "EUR", "3000", "ETH", "1"),
        }, Mode::BlockPit);
        CHECK(hasLine(Tax::compute(tm->getTransactions(), ""), "TD;2023-06-01;ETH;1;3010;3000;10;NEU"));

        // A swapped-in coin sold in the same minute keeps the carried basis.
        auto swapped = tmFromLines({
                blockPitHeader(),
                bpLine("01.05.2023 10:00:00", "Kraken", "Trade", "EUR", "900", "USDT", "1000"),
                bpLine("01.06.2023 10:00:10", "Kraken", "Trade", "USDT", "1000", "SOL", "50"),
                bpLine("01.06.2023 10:00:50", "Kraken", "Trade", "SOL", "50", "EUR", "950"),
        }, Mode::BlockPit);
        CHECK(hasLine(Tax::compute(swapped->getTransactions(), ""), "TD;2023-06-01;SOL;50;950;900;50;NEU"));

        // Two rows of one swap: the credit may carry the earlier second.
        auto legs = tmFromLines({
                CDC_HEADER,
                "2023-05-01 10:00:00,Buy,DOGE,100,,,EUR,40,44,crypto_purchase,",
                "2023-06-01 10:00:01,Convert,DOGE,-100,,,EUR,50,55,dust_conversion_debited,",
                "2023-06-01 10:00:00,Convert,CRO,500,,,EUR,50,55,dust_conversion_credited,",
                "2023-07-01 10:00:00,CRO -> EUR,CRO,-500,EUR,60,EUR,60,66,crypto_viban_exchange,",
        }, Mode::CDC);
        CHECK(hasLine(Tax::compute(legs->getTransactions(), ""), "TD;2023-07-01;CRO;500;60;40;20;NEU"));
    }

    SECTION("tax: the oldest coin goes first, also after a move between wallets or as a gift");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.06.2019 10:00:00", "Kraken", "Trade", "EUR", "8000", "BTC", "1"),
                bpLine("01.06.2022 10:00:00", "Bitpanda", "Trade", "EUR", "30000", "BTC", "1"),
                bpLine("01.02.2023 10:00:00", "Kraken", "Withdrawal", "BTC", "1", "", ""),
                bpLine("01.02.2023 10:05:00", "Bitpanda", "Deposit", "", "", "BTC", "1"),
                bpLine("01.06.2023 10:00:00", "Bitpanda", "Trade", "BTC", "1", "EUR", "40000"),
        }, Mode::BlockPit);
        CHECK(hasLine(Tax::compute(tm->getTransactions(), ""), "TD;2023-06-01;BTC;1;40000;8000;32000;ALT"));

        auto gift = tmFromLines({
                blockPitHeader(),
                bpLine("01.06.2022 10:00:00", "Kraken", "Trade", "EUR", "30000", "BTC", "1"),
                bpLine("01.02.2023 10:00:00", "Kraken", "Deposit", "", "", "BTC", "1"),
                bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "BTC", "1", "EUR", "40000"),
        }, Mode::BlockPit);
        const std::vector<Tax::Received> marks{{"BTC", "2023-02-01 10:00", 1.0, true, 300.0, "2020-06-01"}};
        CHECK(hasLine(Tax::compute(gift->getTransactions(), "", {}, {}, marks),
                      "TD;2023-06-01;BTC;1;40000;300;39700;ALT"));
    }

    SECTION("tax: a missing price marks every year whose gain it changes");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.02.2023 10:00:00", "Kraken", "Deposit", "", "", "ETH", "1"),
                bpLine("01.03.2023 10:00:00", "Kraken", "Trade", "ETH", "1", "SOL", "50"),
                bpLine("01.06.2024 10:00:00", "Kraken", "Trade", "SOL", "50", "EUR", "3000"),
                bpLine("01.02.2025 10:00:00", "Kraken", "Trade", "EUR", "100", "ADA", "100"),
                bpLine("01.06.2025 10:00:00", "Kraken", "Trade", "ADA", "100", "EUR", "120"),
        }, Mode::BlockPit);
        const auto out = Tax::compute(tm->getTransactions(), "");
        CHECK(hasLine(out, "TW;INCOMPLETE;2023;1"));
        CHECK(hasLine(out, "TW;INCOMPLETE;2024;1"));   // sold at a basis of 0
        CHECK(std::none_of(out.begin(), out.end(),
                           [](const std::string &l) { return l.rfind("TW;INCOMPLETE;2025", 0) == 0; }));
        const auto priced = Tax::compute(tm->getTransactions(), "PX;ETH;2023-02-01;1500");
        CHECK(std::none_of(priced.begin(), priced.end(),
                           [](const std::string &l) { return l.rfind("TW;INCOMPLETE", 0) == 0; }));
    }

    SECTION("tax: a mark finds its row although the app only knows 6 decimals of the amount");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.02.2024 10:00:00", "Kraken", "Deposit", "", "", "BTC", "0.12345678"),
        }, Mode::BlockPit);
        const std::vector<Tax::Received> marks{{"BTC", "2024-02-01 10:00", 0.123457, false, -1, ""}};
        CHECK(hasLine(Tax::compute(tm->getTransactions(), "PX;BTC;2024-02-01;10000", {}, {}, marks), "TOI;2024;1234.5678"));
        const std::vector<Tax::Received> other{{"BTC", "2024-02-01 10:00", 0.123459, false, -1, ""}};
        const auto none = Tax::compute(tm->getTransactions(), "PX;BTC;2024-02-01;10000", {}, {}, other);
        CHECK(std::none_of(none.begin(), none.end(), [](const std::string &l) { return l.rfind("TOI;", 0) == 0; }));
    }

    SECTION("tax: the moving average is kept per wallet; a move carries the lots (BlockPit)");
    {
        auto tm = tmFromLines({
                blockPitHeader(),
                bpLine("01.01.2023 10:00:00", "Kraken", "Trade", "EUR", "1000", "ETH", "1"),
                bpLine("01.01.2023 11:00:00", "Bitpanda", "Trade", "EUR", "3000", "ETH", "1"),
                bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "2000"),
                // Kraken holds none: the shortfall comes from Bitpanda.
                bpLine("01.07.2023 10:00:00", "Kraken", "Trade", "ETH", "0.5", "EUR", "1000"),
        }, Mode::BlockPit);
        const auto out = Tax::compute(tm->getTransactions(), "");
        CHECK(hasLine(out, "TD;2023-06-01;ETH;1;2000;1000;1000;NEU"));
        CHECK(hasLine(out, "TD;2023-07-01;ETH;0.5;1000;1500;-500;NEU"));
        CHECK(std::none_of(out.begin(), out.end(),
                           [](const std::string &l) { return l.rfind("TW;UNCOVERED;", 0) == 0; }));

        auto moved = tmFromLines({
                blockPitHeader(),
                bpLine("01.01.2023 10:00:00", "Kraken", "Trade", "EUR", "1000", "ETH", "1"),
                bpLine("01.01.2023 11:00:00", "Bitpanda", "Trade", "EUR", "3000", "ETH", "1"),
                bpLine("01.02.2023 10:00:00", "Bitpanda", "Withdrawal", "ETH", "1", "", ""),
                bpLine("01.02.2023 10:05:00", "Kraken", "Deposit", "", "", "ETH", "1"),
                bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "2000"),
        }, Mode::BlockPit);
        // Kraken's average over both coins: (1000 + 3000) / 2.
        CHECK(hasLine(Tax::compute(moved->getTransactions(), ""), "TD;2023-06-01;ETH;1;2000;2000;0;NEU"));
    }

    SECTION("tax: securities keep their moving average per depot");
    {
        int nextId = 920000;
        auto row = [&nextId](const char *when, double amount, double native, const char *kind,
                             const char *source, double toAmount = 0) {
            TransactionStruct s;
            s.transactionId = nextId++;
            s.transactionDate = TimestampConverter::stringToTm(when);
            s.currencyType = "IE00B4L5Y983";
            s.amount = amount;
            s.nativeAmount = native;
            s.transactionTypeString = kind;
            s.transactionType = ttConverter(kind);
            s.toCurrencyType = toAmount > 0 ? "EUR" : "";
            s.toAmount = toAmount;
            s.notes = "EUR";
            s.source = source;
            BaseTransaction tx;
            tx.setTransactionData(s);
            return tx;
        };
        const std::vector<BaseTransaction> rows{
                row("2024-01-10 10:00:00", 10, 1000, "crypto_purchase", "tr"),
                row("2024-01-11 10:00:00", 10, 3000, "crypto_purchase", "flatex"),
                row("2024-03-01 10:00:00", -10, -2000, "crypto_viban_exchange", "tr", 2000),
                row("2024-04-01 10:00:00", -5, -1000, "crypto_viban_exchange", "tr", 1000),
        };
        const auto out = Tax::compute(rows, "");
        CHECK(hasLine(out, "TSD;2024-03-01;IE00B4L5Y983;10;2000;1000;1000;994"));
        // The TR depot is empty: the flatex average (300 a share) answers.
        CHECK(hasLine(out, "TSD;2024-04-01;IE00B4L5Y983;5;1000;1500;-500;892"));
        CHECK(std::none_of(out.begin(), out.end(),
                           [](const std::string &l) { return l.rfind("TW;UNCOVERED;", 0) == 0; }));
    }
}

void testTradeRepublicStatement() {
    DataHolder::getInstance().resetForTests();
    SECTION("trade republic: statement rows, signs from the running balance (synthetic fixture)");
    {
        const auto lines = loadFixture("tr_statement.txt");
        CHECK(TransactionParser::detectMode(lines) == Mode::TradeRepublic);
        const auto st = TrStatement::parseStatement(lines);
        CHECK_NEAR(st.opening, 10.0, 1e-9);
        CHECK(st.rows.size() == 11);
        CHECK(st.failed == 0);
        double in = 0, out = 0;
        for (const auto &r: st.rows) (r.amount > 0 ? in : out) += r.amount;
        CHECK_NEAR(in, 1704.46, 1e-9);
        CHECK_NEAR(out, -1621.54, 1e-9);
        if (st.rows.size() == 11) {
            CHECK(st.rows[0].type == "Überweisung");
            CHECK(st.rows[0].date.tm_mday == 2 && st.rows[0].date.tm_mon == 0 && st.rows[0].date.tm_year == 125);
            CHECK(st.rows[5].type == "Kartentransaktion");
            CHECK(st.rows[5].description == "CRV*AMZN Mktp DE");   // the glued page footer is gone
            CHECK_NEAR(st.rows[5].amount, -25.54, 1e-9);
            CHECK(st.rows[6].date.tm_mon == 2);                    // "März", after the page break
            CHECK_NEAR(st.rows.back().balance, 92.92, 1e-9);
        }
        TrStatement::Trade t;
        CHECK(TrStatement::parseTrade(st.rows[1].description, t));
        CHECK(t.buy && t.isin == "LU1681043599" && t.quantity == 2.0);
        CHECK(t.name == "Amundi Index Solutions - Amundi MSCI World UCITS ETF - EUR (C)");
        CHECK(!TrStatement::parseTrade("Private Markets Kauforder", t));
        // German grouping: the dot is the thousands separator.
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 1.234,5", t));
        CHECK(t.quantity == 1234.5);
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 0,25", t));
        CHECK(t.quantity == 0.25);
        CHECK(TrStatement::parseTrade("Buy trade IE00B4L5Y983 iShares Core MSCI World, quantity: 1,234.5", t));
        CHECK(t.quantity == 1234.5);
        // One separator: the label's language decides whether it groups.
        auto qty = [&t](const std::string &label, const std::string &q) {
            t.quantity = 0;
            return TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, " + label + ": " + q, t)
                   ? t.quantity : -1.0;
        };
        CHECK(qty("Menge", "1.000") == 1000.0);
        CHECK(qty("Menge", "1.000.000") == 1000000.0);
        CHECK(qty("Menge", "0.5") == 0.5);              // not a 3-digit group: a decimal dot
        CHECK(qty("Menge", "1,000") == 1.0);            // German comma = decimal
        CHECK(qty("Stück", "2.500") == 2500.0);
        CHECK(qty("quantity", "1,000") == 1000.0);
        CHECK(qty("quantity", "1.000") == 1.0);
        CHECK(qty("quantity", "8.181966") == 8.181966); // the real statement's format
        CHECK(qty("Menge", "1.234.5") == -1.0);         // no reading: refused, not 1.234
        // A quantity both separators read keeps the other reading for the
        // unit-price cross-check; an unambiguous one has none.
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 1.000", t));
        CHECK(t.quantity == 1000.0 && t.altQuantity == 1.0);
        CHECK(TrStatement::parseTrade("Buy trade IE00B4L5Y983 iShares Core MSCI World, quantity: 1,000", t));
        CHECK(t.quantity == 1000.0 && t.altQuantity == 1.0);
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 1,000", t));
        CHECK(t.quantity == 1.0 && t.altQuantity == 1000.0);
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 0,250", t));
        CHECK(t.altQuantity == 0);
        CHECK(TrStatement::parseTrade("Buy trade IE00B4L5Y983 iShares Core MSCI World, quantity: 8.181966", t));
        CHECK(t.altQuantity == 0);
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 1.000.000", t));
        CHECK(t.altQuantity == 0);
        // 100 EUR for "1.000" read as 1000 = 0.10 a share, the fund's other
        // trade says ~100: the other reading (1 share) fits.
        CHECK(TrStatement::parseTrade("Kauf IE00B4L5Y983 iShares Core MSCI World, Menge: 1.000", t));
        CHECK(TrStatement::preferAlternate(t, 100.0, 98.0));
        CHECK(!TrStatement::preferAlternate(t, 100000.0, 98.0));   // 1000 shares at 100 fit
        CHECK(!TrStatement::preferAlternate(t, 100.0, 0.0));       // no yardstick: the label decides
        CHECK(qty("quantity", "0,5") == 0.5);           // not a 3-digit group: a decimal comma
        CHECK(qty("quantity", "12") == 12.0);
        CHECK(TrStatement::mentionsIsin("Saveback IE00B4L5Y983 iShares Core MSCI World"));
        CHECK(!TrStatement::mentionsIsin("Private Markets Kauforder"));
        CHECK(TrStatement::cryptoSymbolOf("XF000BTC0017") == "BTC");
        CHECK(TrStatement::cryptoSymbolOf("LU1681043599").empty());
    }

    SECTION("trade republic: the Android extractor's no-break spaces and padded page numbers");
    {
        // PdfBox writes "€\u00A0123,45" and "Seite   1 von 2", with trailing
        // spaces on the date lines.
        auto lines = loadFixture("tr_statement.txt");
        for (auto &l: lines) {
            for (size_t at = l.find("€ "); at != std::string::npos; at = l.find("€ ", at + 1))
                l.replace(at, std::string("€ ").size(), "€\xC2\xA0");
            const size_t seite = l.find("Seite ");
            if (seite != std::string::npos) l.replace(seite, 6, "Seite   ");
            if (l.size() <= 4) l += " ";
        }
        const auto st = TrStatement::parseStatement(lines);
        CHECK(st.rows.size() == 11);
        CHECK(st.failed == 0);
        CHECK_NEAR(st.opening, 10.0, 1e-9);
        CHECK(st.rows.size() == 11 && st.rows[5].description == "CRV*AMZN Mktp DE");
    }

    SECTION("trade republic: cash, crypto, card and positions booked; a second copy books nothing");
    {
        const auto lines = loadFixture("tr_statement.txt");
        TransactionManager tm;
        CHECK(tm.importTradeRepublic(lines) == 12);   // 11 rows + the opening balance
        // A restart rebuilds the ledgers from the saved rows: the sale must
        // replay as booked, or the ETF drops out of the daily series.
        checkLedgersSurviveLoad(tm, "tr");
        const auto &eur = tm.getWallets().at("EUR");
        CHECK_NEAR(static_cast<double>(eur.getBalance()), 92.92, 1e-9);
        // Money in and out (deposits, trades, card, payout) moves "spent";
        // interest 0.46 + dividend 3 + bonus 1 do not: 92.92 - 4.46.
        CHECK_NEAR(static_cast<double>(eur.getMoneySpent()), 88.46, 1e-9);
        const auto &btc = tm.getWallets().at("BTC");
        CHECK_NEAR(static_cast<double>(btc.getBalance()), 0.001, 1e-12);
        CHECK_NEAR(static_cast<double>(btc.getMoneySpent()), 90.0, 1e-9);
        CHECK(tm.getCardWallets().count("Trade Republic") == 1);
        const auto spend = Spending::rowsFrom(tm.getCardTransactions());
        CHECK(spend.size() == 1);
        CHECK(!spend.empty() && std::fabs(spend[0].eur - 25.54) < 1e-9);
        // The ETF is a wallet of its ISIN with one dated row per trade:
        // 2 + 0.05 bought for 1030, 1 sold for 500 (the sale books its
        // proceeds out of "spent", like a coin sold for EUR).
        CHECK(tm.getWallets().count("LU1681043599") == 1);
        if (tm.getWallets().count("LU1681043599") == 1) {
            const auto &etf = tm.getWallets().at("LU1681043599");
            CHECK_NEAR(static_cast<double>(etf.getBalance()), 1.05, 1e-12);
            CHECK_NEAR(static_cast<double>(etf.getMoneySpent()), 530.0, 1e-9);
            const auto rows = etf.getTransactions();
            CHECK(rows.size() == 3);
            CHECK(rows.size() == 3 && rows[0].getTransactionData().transactionDate.tm_mday == 3 &&
                  rows[1].getTransactionData().transactionDate.tm_mon == 2);
        }
        // Securities are not crypto: no crypto line carries the ETF; its
        // sale is a security disposal against the moving average
        // (1030 / 2.05 per share).
        bool etfInCrypto = false;
        std::string sale;
        for (const auto &l: Tax::compute(tm.getTransactions(), "")) {
            if (l.find("LU1681043599") == std::string::npos) continue;
            if (l.rfind("TSD;", 0) == 0) sale = l;
            else if (l.rfind("TI;", 0) != 0 && l.rfind("TW;", 0) != 0 && l.rfind("TSK;", 0) != 0) etfInCrypto = true;
        }
        CHECK(!etfInCrypto);
        CHECK(sale.rfind("TSD;", 0) == 0 && sale.find(";LU1681043599;1;500;") != std::string::npos);
        CHECK(tm.importTradeRepublic(lines) == 0);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 92.92, 1e-9);
    }

    SECTION("trade republic: statement rows hold no time; an older save's invented 12:00 goes on load");
    {
        const auto lines = loadFixture("tr_statement.txt");
        TransactionManager tm;
        CHECK(tm.importTradeRepublic(lines) == 12);
        auto noTime = [](const std::tm &t) { return t.tm_hour == 0 && t.tm_min == 0 && t.tm_sec == 0; };
        bool midnight = true;
        for (const auto &tx: tm.getTransactions()) midnight = midnight && noTime(tx.getTransactionData().transactionDate);
        CHECK(midnight);
        // An earlier build's save: the same rows at 12:00.
        const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_tr_noon").string() + "/";
        std::filesystem::remove_all(dir);
        CHECK(tm.saveData(dir));
        std::vector<WalletStruct> stored;
        TransactionManagerState state;
        CHECK(BinaryUtil::readWalletStore(dir + "wallets", stored) > 0);
        CHECK(BinaryUtil::readStateFile(dir + "state", state) > 0);
        for (auto &w: stored)
            for (auto &t: w.transactions) t.transactionDate.tm_hour = 12;
        for (auto &t: state.unbookedTransactions) t.transactionDate.tm_hour = 12;
        CHECK(BinaryUtil::writeWalletStore(dir + "wallets", stored, false, state.saveNumber));
        CHECK(BinaryUtil::writeStateFile(dir + "state", state));
        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(loaded.getTransactions().size() == tm.getTransactions().size());
        bool retimed = true;
        for (const auto &tx: loaded.getTransactions()) retimed = retimed && noTime(tx.getTransactionData().transactionDate);
        for (const auto &[currency, wallet]: loaded.getWallets())
            for (const auto &tx: wallet.transactionsView()) retimed = retimed && noTime(tx.getTransactionData().transactionDate);
        CHECK(retimed);
        // The same statement again books nothing: its rows are the loaded ones.
        CHECK(loaded.importTradeRepublic(lines) == 0);
    }

    SECTION("trade republic: consecutive statements book only the earliest opening, in either order");
    {
        const auto q1 = loadFixture("tr_statement.txt");
        const auto q2 = loadFixture("tr_statement_q2.txt");
        for (const bool q1First: {true, false}) {
            TransactionManager tm;
            const size_t first = tm.importTradeRepublic(q1First ? q1 : q2);
            const size_t second = tm.importTradeRepublic(q1First ? q2 : q1);
            // q1: 11 rows + its opening; q2: 2 rows, its opening (q1's
            // closing) is dropped - when q2 came first, by q1's import.
            CHECK(first == (q1First ? 12u : 3u));
            CHECK(second == (q1First ? 2u : 12u));
            const auto &eur = tm.getWallets().at("EUR");
            CHECK_NEAR(static_cast<double>(eur.getBalance()), 180.92, 1e-9);
            CHECK_NEAR(static_cast<double>(eur.getMoneySpent()), 88.46 + 100.0 - 12.0, 1e-9);
            size_t openings = 0;
            for (const auto &tx: tm.getTransactions())
                openings += tx.getTransactionTypeString() == "Trade Republic Opening balance";
            CHECK(openings == 1);
            CHECK(tm.importTradeRepublic(q2) == 0);
            CHECK(tm.importTradeRepublic(q1) == 0);
            CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 180.92, 1e-9);
        }
    }

    SECTION("spent by part: a currency subset's own spent, daily and per slot");
    {
        const auto lines = loadFixture("tr_statement.txt");
        auto tm = std::make_unique<TransactionManager>();
        CHECK(tm->importTradeRepublic(lines) == 12);
        auto sumOf = [](const std::vector<std::string> &rows) {
            double sum = 0;
            for (const auto &r: rows) sum += std::stod(r.substr(r.rfind(';') + 1));
            return sum;
        };
        const auto crypto = tm->getSpentSeriesOf({"BTC"});
        CHECK(crypto.size() == 1 && crypto[0] == "2025-02-06;90.000000");
        // The ETF: 1000 + 30 bought, 500 sold -> 530, one line per trade day.
        const auto etf = tm->getSpentSeriesOf({"LU1681043599"});
        CHECK(etf.size() == 3);
        CHECK_NEAR(sumOf(etf), 530.0, 1e-9);
        // The parts add up to the wallets' own spent (the EUR buffer is never a part).
        CHECK_NEAR(sumOf(tm->getSpentSeriesOf({"BTC", "LU1681043599"})), 620.0, 1e-9);
        CHECK(tm->getSpentSeriesOf({"DOGE"}).empty());
        const auto slots = tm->getSpentSeriesOf({"BTC"}, 3600);
        CHECK(slots.size() == 1 && slots[0].rfind("2025-02-06 ", 0) == 0);

        auto &dh = DataHolder::getInstance();
        dh.setTransactionManager(std::move(tm));
        CHECK(dh.query("SPENTBY;BTC") == crypto);
        CHECK(dh.query("SPENTBY;BTC|LU1681043599").size() == 4);
        CHECK(dh.query("SPENTBYSUB;3600;BTC") == slots);
        CHECK(dh.query("SPENTBYSUB;x;BTC").empty());
        CHECK(dh.query("SPENTBYSUB;BTC").empty());
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }

    SECTION("trade republic: private-market orders become the buy of the asset sold later");
    {
        const auto lines = loadFixture("tr_private_markets.txt");
        TransactionManager tm;
        CHECK(tm.importTradeRepublic(lines) == 5);   // 4 rows + the opening balance
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 1011.29, 1e-9);
        CHECK(tm.getWallets().count("LU3176111881") == 1);
        if (tm.getWallets().count("LU3176111881") == 1) {
            const auto &eltif = tm.getWallets().at("LU3176111881");
            // Bought 1.01 for 1 + 101, sold for 103.29: closed, never negative.
            CHECK_NEAR(static_cast<double>(eltif.getBalance()), 0.0, 1e-12);
            CHECK_NEAR(static_cast<double>(eltif.getMoneySpent()), -1.29, 1e-9);
            const auto rows = eltif.getTransactions();
            CHECK(rows.size() == 2);
            CHECK(rows.size() == 2 && rows[0].getTransactionData().transactionDate.tm_mday == 3 &&
                  rows[0].getTransactionData().transactionDate.tm_mon == 0);
        }
        CHECK(tm.importTradeRepublic(lines) == 0);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("LU3176111881").getBalance()), 0.0, 1e-12);
        // The buy is in the row list too, or the tax sees a sale without a purchase.
        const auto tax = Tax::compute(tm.getTaxRows(), "");
        CHECK(std::find(tax.begin(), tax.end(), "TSD;2025-03-05;LU3176111881;1.01;103.29;102;1.29;994") != tax.end());
        for (const auto &l: tax) CHECK(l.rfind("TW;UNCOVERED", 0) != 0);
        checkLedgersSurviveLoad(tm, "tr_private_markets");
    }

    SECTION("trade republic: a private-market order of an earlier statement is the buy of a later sale");
    {
        auto whole = loadFixture("tr_private_markets.txt");
        // The rows from the sale on, and the rows before it, as two statements.
        size_t sale = 0;
        for (size_t i = 0; i < whole.size(); ++i)
            if (whole[i].find("LU3176111881") != std::string::npos && sale == 0) sale = i;
        while (sale > 0 && whole[sale] != "05") --sale;
        size_t first = 0;
        for (size_t i = 0; i < whole.size(); ++i) {
            if (whole[i].rfind("DATUM TYP", 0) == 0) first = i + 1;
        }
        CHECK(first > 0 && sale > first);
        std::vector<std::string> early(whole.begin(), whole.begin() + static_cast<long>(sale));
        std::vector<std::string> late(whole.begin(), whole.begin() + static_cast<long>(first));
        late.insert(late.end(), whole.begin() + static_cast<long>(sale), whole.end());
        for (auto &l: late)
            if (l.rfind("Cashkonto", 0) == 0) l = "Cashkonto € 908,00 € 103,29 € 0,00 € 1.011,29";
        for (const auto *second: {&late, &whole}) {   // a later period, or a longer statement
            TransactionManager tm;
            CHECK(tm.importTradeRepublic(early) > 0);
            CHECK(tm.importTradeRepublic(*second) > 0);
            CHECK(tm.getWallets().count("LU3176111881") == 1);
            if (tm.getWallets().count("LU3176111881") == 0) continue;
            const auto &eltif = tm.getWallets().at("LU3176111881");
            CHECK_NEAR(static_cast<double>(eltif.getBalance()), 0.0, 1e-12);
            CHECK_NEAR(static_cast<double>(eltif.getMoneySpent()), -1.29, 1e-9);
            // Once consumed, the orders are nobody else's buy.
            CHECK(tm.importTradeRepublic(whole) == 0);
            CHECK(tm.getWallets().at("LU3176111881").getTransactions().size() == 2);
        }
    }

    SECTION("trade republic: a private-market order never becomes the buy of an unrelated oversold stock");
    {
        TransactionManager tm;
        CHECK(tm.importTradeRepublic(loadFixture("tr_private_unrelated.txt")) == 5);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 1030.0, 1e-9);
        CHECK(tm.getWallets().count("LU1681043599") == 1);
        if (tm.getWallets().count("LU1681043599") == 1) {
            const auto &etf = tm.getWallets().at("LU1681043599");
            CHECK(etf.getTransactions().size() == 2);   // the buy and the sale, nothing invented
            CHECK_NEAR(static_cast<double>(etf.getBalance()), -1.0, 1e-12);
        }
    }

    SECTION("trade republic: a private-market order never becomes the buy of a stock bought in an earlier statement");
    {
        // The ETF was bought before this statement; the order is unrelated
        // (TR's order rows name no asset - only an ELTIF sale can be theirs).
        TransactionManager tm;
        CHECK(tm.importTradeRepublic(loadFixture("tr_private_earlier_buy.txt")) == 4);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 1020.0, 1e-9);
        CHECK(tm.getWallets().count("LU1681043599") == 1);
        if (tm.getWallets().count("LU1681043599") == 1) {
            const auto &etf = tm.getWallets().at("LU1681043599");
            CHECK(etf.getTransactions().size() == 1);   // the sale only, no invented buy
            CHECK_NEAR(static_cast<double>(etf.getBalance()), -1.0, 1e-12);
        }
    }

    SECTION("trade republic: the C surface starts a model and adds onto one");
    {
        auto &dh = DataHolder::getInstance();
        CHECK(initWithData(loadFixture("tr_statement.txt"), Mode::TradeRepublic, "tests.log", 0));
        CHECK(dh.getTransactionManager()->getWallets().count("LU1681043599") == 1);
        CHECK(initWithData(loadFixture("cdc_crypto.csv"), Mode::CDC, "tests.log", 0));
        CHECK(appendWithData(loadFixture("tr_statement.txt"), Mode::TradeRepublic, "tests.log", 0));
        CHECK(dh.getTransactionManager()->getWallets().count("EUR") == 1);
        CHECK(dh.getTransactionManager()->getWallets().count("LU1681043599") == 1);
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }
}

// Trade Republic's transaction export: the same booking as the statement,
// gross income with its own tax rows, trades from the columns, and the
// export superseding the statement on the days it covers.
//! [statement] with one booking whose amounts cannot be read.
static std::vector<std::string> withUnreadableLine(std::vector<std::string> statement) {
    const auto amount = std::find(statement.begin(), statement.end(), "€ 1.000,00 € 1.010,00");
    CHECK(amount != statement.end());
    *amount = "1.000,00";
    return statement;
}

void testTradeRepublicExport() {
    SECTION("trade republic export: detected, booked gross with tax rows, positions from the columns");
    {
        const auto lines = afterTrSwitch(loadFixture("tr_transactions.csv"));
        CHECK(TrStatement::looksLikeCsv(lines));
        CHECK(!TrStatement::looksLikeStatement(lines));
        CHECK(TransactionParser::detectMode(lines) == Mode::TradeRepublic);
        CHECK(!TrStatement::looksLikeCsv(loadFixture("tr_statement.txt")));

        TransactionManager tm;
        // 13 export rows + 4 tax rows (the deemed-distribution tax is its
        // own "Ertrag" debit); the private-market buy is a position leg only.
        CHECK(tm.importTradeRepublic(lines) == 17);
        CHECK(tm.getFailedLines() == 0);
        tm.calculateWalletBalances();
        const auto &eur = tm.getWallets().at("EUR");
        // Cash = amount + fee + tax per row.
        CHECK_NEAR(static_cast<double>(eur.getBalance()), 278.95, 1e-9);
        // Deposits, trades, card and payout move "spent"; income and its tax do not.
        CHECK_NEAR(static_cast<double>(eur.getMoneySpent()), 306.0, 1e-9);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("IE00B4L5Y983").getBalance()), 2.0, 1e-12);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("LU3176111881").getBalance()), 0.0, 1e-12);
        CHECK(tm.getCardWallets().count("Trade Republic") == 1);
        CHECK(tm.getCardWallets().at("Trade Republic").getTransactions().size() == 2);
        const auto spend = Spending::rowsFrom(tm.getCardTransactions());
        CHECK(spend.size() == 1 && std::fabs(spend[0].eur - 25.54) < 1e-9);
        for (const auto &tx: tm.getTransactions()) CHECK(tx.getTransactionHash().rfind("trc:t", 0) == 0);

        const auto out = Tax::compute(tm.getTransactions(), "");
        auto has = [&out](const std::string &line) {
            return std::find(out.begin(), out.end(), line) != out.end();
        };
        // gains 95 + 10, dividend 4, interest 2, deemed 2.75 / 27.5 % = 10;
        // kest 27.5 % of 119 + 25 % of 2; withheld = the five tax rows.
        CHECK(has("TS;2025;105;0;4;2;121;33.225;34.05;WITHHELD;2;10"));
        // The order fee is neither cost nor a deduction from the proceeds;
        // the deemed income raised the basis.
        CHECK(has("TSD;2025-08-01;IE00B4L5Y983;2;300;205;95;981"));
        CHECK(has("TSD;2025-08-02;LU3176111881;1;110;100;10;981"));
        // The fee rides in the notes after the currency (save, export, cloud).
        size_t feeRows = 0;
        for (const auto &tx: tm.getTransactions()) {
            if (tx.getCurrencyType() != "IE00B4L5Y983" || tx.getAmount() <= 0) continue;
            CHECK(notesFee(tx.getNotes()) == 1.0 && leadingNotesCurrency(tx.getNotes()) == "EUR" && notesAssetClass(tx.getNotes()) == "FUND");
            ++feeRows;
        }
        CHECK(feeRows == 1);
        CHECK(leadingNotesCurrency("EUR | Fee: 1") == "EUR");
        CHECK(notesFee("EUR | Fee: 1.5") == 1.5);
        CHECK(notesFee("USD | Source: Kraken") == 0.0);
        CHECK(notesFee("EUR | Fee: x") == 0.0);
        CHECK(withNotesFee("EUR", 0) == "EUR");
        for (const auto &l: out) CHECK(l.rfind("TW;", 0) != 0);

        // Imported again: every row already booked.
        CHECK(tm.importTradeRepublic(lines) == 0);

        // A restart keeps the tax rows, the tags and the figures.
        checkLedgersSurviveLoad(tm, "trcsv");
        const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_tr_export").string() + "/";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        CHECK(tm.saveData(dir));
        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(Tax::compute(loaded.getTransactions(), "") == out);
        std::filesystem::remove_all(dir);
    }

    SECTION("trade republic: a statement the export covers whole is accepted, also with an unreadable line");
    {
        auto csv = loadFixture("tr_transactions.csv");
        std::string early = csv.at(1);   // widens the export's days to before the statement
        for (size_t at = early.find("2025-"); at != std::string::npos; at = early.find("2025-", at)) early.replace(at, 5, "2024-");
        early.replace(early.find("\"t13\""), 5, "\"t00\"");
        csv.push_back(early);
        auto statement = loadFixture("tr_statement.txt");
        const auto check = [&](const std::vector<std::string> &file) {
            DataHolder::getInstance().resetForTests();
            CHECK(initWithData(csv, static_cast<int>(Mode::TradeRepublic), "tests.log", 0));
            const bool accepted = appendWithData(file, static_cast<int>(Mode::TradeRepublic), "tests.log", 0);
            const size_t failed = DataHolder::getInstance().getTransactionManager()->getFailedLines();
            DataHolder::getInstance().resetForTests();
            return std::make_pair(accepted, failed);
        };
        CHECK(check(statement) == std::make_pair(true, size_t{0}));
        const auto [accepted, failed] = check(withUnreadableLine(statement));
        CHECK(accepted && failed > 0);
    }

    SECTION("trade republic export: supersedes the statement on its days, in either order");
    {
        const auto statement = loadFixture("tr_statement.txt");
        const auto csv = loadFixture("tr_transactions.csv");
        TransactionManager first;
        first.importTradeRepublic(statement);
        CHECK(first.importTradeRepublic(csv) == 17);
        TransactionManager second;
        second.importTradeRepublic(csv);
        // Before the export's first day (1 Feb) only: the opening balance,
        // the 2 Jan deposit and the 3 Jan buy.
        CHECK(second.importTradeRepublic(statement) == 3);
        for (auto *tm: {&first, &second}) {
            tm->calculateWalletBalances();
            // 10 opening + 1000 in - 1000 bought + the export's 278.95.
            CHECK_NEAR(static_cast<double>(tm->getWallets().at("EUR").getBalance()), 288.95, 1e-9);
            // The statement's 2 shares bought on 3 Jan stay; its March sale is
            // inside the export's range.
            CHECK_NEAR(static_cast<double>(tm->getWallets().at("LU1681043599").getBalance()), 2.0, 1e-12);
            CHECK(tm->getWallets().count("BTC") == 0);
            CHECK(tm->getTransactions().size() == first.getTransactions().size());
        }
        // The same figures (the drill-down ids differ with the booking order).
        auto figures = [](TransactionManager &tm) {
            std::vector<std::string> lines;
            for (const auto &l: Tax::compute(tm.getTransactions(), ""))
                if (l.rfind("TI;", 0) != 0) lines.push_back(l);
            return lines;
        };
        CHECK(figures(first) == figures(second));
        CHECK(!figures(first).empty());
    }
}

static SpendRow fireRow(int year, int month, double eur) {
    SpendRow r;
    r.merchant = "Shop";
    r.key = "shop";
    r.year = year;
    r.month = month;
    r.epochDay = DateUtil::epochDay(year, month, 1);
    r.eur = eur;
    return r;
}

static std::string firstWithPrefix(const std::vector<std::string> &lines, const std::string &prefix) {
    for (const auto &l: lines) {
        if (l.rfind(prefix, 0) == 0) return l;
    }
    return "";
}

static size_t countWithPrefix(const std::vector<std::string> &lines, const std::string &prefix) {
    return std::count_if(lines.begin(), lines.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
}

void testFire() {
    std::tm today{};
    today.tm_year = 2026 - 1900;
    today.tm_mon = 2;
    today.tm_mday = 15;

    SECTION("fire: settings line serde and validation");
    {
        FireSettings s;
        CHECK(Fire::lineOf(s) == "FI;4;-;-;7.1;15;-;-;2;-;-;-;-");
        // The older 8-field line held a real return: it loads as the nominal
        // return that keeps it at the default 2 % inflation (0.99 x 1.02).
        CHECK(Fire::parseLine("FI;3.5;2000;-;-1;0;1990;60", 2026, s));
        CHECK(s.swrPct == 3.5 && s.expensesMonthly == 2000 && s.savingsMonthly < 0);
        CHECK(s.returnPct == 0.98 && s.inflationPct == 2 && s.volatilityPct == 0 && s.birthYear == 1990 &&
              s.retireAge == 60);
        CHECK(Fire::lineOf(s) == "FI;3.5;2000;-;0.98;0;1990;60;2;-;-;-;-");
        CHECK(Fire::parseLine("FI;4;-;-;6;15;1990;60;3;1200;67;95;2040-06", 2026, s));
        CHECK(s.returnPct == 6 && s.inflationPct == 3 && s.pensionMonthly == 1200 && s.pensionAge == 67 &&
              s.endAge == 95 && s.stopYear == 2040 && s.stopMonth == 6 && s.stopAge == 0);
        CHECK(Fire::lineOf(s) == "FI;4;-;-;6;15;1990;60;3;1200;67;95;2040-06");
        CHECK(Fire::parseLine("FI;4;-;-;6;15;1990;60;-1;-;-;-;55", 2026, s));
        CHECK(s.stopAge == 55 && s.stopYear == 0 && s.inflationPct == -1);
        CHECK(Fire::lineOf(s) == "FI;4;-;-;6;15;1990;60;-1;-;-;-;55");
        FireSettings untouched;
        CHECK(!Fire::parseLine("FI;0;-;-;5;15;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;25;-;-;5;15;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-5;-;5;15;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;2030;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;20", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;x", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;26;15;-;-;2;-;-;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;21;-;-;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;2;-5;-;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;2;-;20;-;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;2;-;-;40;-", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;2;-;-;-;2030-13", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;2;-;-;-;20", 2026, untouched));
        CHECK(!Fire::parseLine("FI;4;-;-;5;15;-;-;2;-;-;-", 2026, untouched));
        CHECK(untouched.swrPct == 4.0);
    }

    SECTION("fire: the sheet keeps one settings line, delete resets it");
    {
        BalanceSheet sheet;
        CHECK(sheet.listLines("FI", today).empty());
        CHECK(sheet.setLine("FI;4;2500;-;5;15;1990;60"));
        CHECK(sheet.setLine("FI;3;2500;-;5;15;1990;60"));
        CHECK(sheet.listLines("FI", today) == std::vector<std::string>({"FI;3;2500;-;7.1;15;1990;60;2;-;-;-;-"}));
        CHECK(!sheet.setLine("FI;3;2500"));
        BalanceSheet back;
        CHECK(back.parse(sheet.serialize(today)) == 0);
        CHECK(back.fireSettings().swrPct == 3.0 && back.fireSettings().expensesMonthly == 2500);
        CHECK(back.deleteEntry("FI"));
        CHECK(back.listLines("FI", today).empty());
        CHECK(back.fireSettings().swrPct == 4.0);
        CHECK(!back.deleteEntry("FI"));
    }

    SECTION("fire: automatic expenses = the latest 12 months, annualized when shorter, at least 3");
    {
        std::vector<SpendRow> rows{fireRow(2023, 1, 999)};
        for (int i = 0; i < 12; ++i) rows.push_back(fireRow(2023 + (i + 1) / 12, (i + 1) % 12 + 1, 200));
        rows.push_back(fireRow(2024, 1, -100));
        rows.push_back(fireRow(2024, 1, 100));
        // No inflation: the months count as recorded (today's euros: its own section).
        FireSettings s;
        s.inflationPct = 0;
        auto out = Fire::compute(s, 30000, rows, "", today);
        CHECK(out[0] == "FI;4;-;-;7.1;15;-;-;0;-;-;-;-");
        // 2023-02 .. 2024-01: 12 x 200, the refund nets out; 2400 / 4 % = 60000.
        CHECK(firstWithPrefix(out, "FN;").rfind("FN;30000;2400;AUTO;12;60000;0.5;-;NONE;", 0) == 0);

        const std::vector<SpendRow> partial{fireRow(2024, 1, 300), fireRow(2024, 3, 300)};
        out = Fire::compute(s, 30000, partial, "", today);
        CHECK(firstWithPrefix(out, "FN;").rfind("FN;30000;2400;AUTO;3;60000;", 0) == 0);

        // Under three months of card spending: no automatic figure (one
        // month annualized is not a year), the month count stays.
        out = Fire::compute(s, 30000, {fireRow(2024, 1, 300), fireRow(2024, 2, 300)}, "", today);
        CHECK(firstWithPrefix(out, "FN;").rfind("FN;30000;-;NONE;2;-;", 0) == 0);
        out = Fire::compute(s, 30000, {fireRow(2024, 3, 7)}, "", today);
        CHECK(firstWithPrefix(out, "FN;").rfind("FN;30000;-;NONE;1;-;", 0) == 0);

        // Refunds only: no expenses, no FIRE number (never a 0 target).
        out = Fire::compute(s, 30000, {fireRow(2024, 1, -50)}, "", today);
        CHECK(firstWithPrefix(out, "FN;") == "FN;30000;-;NONE;1;-;-;-;NONE;-;-");
        CHECK(countWithPrefix(out, "CO;") == 0);
        CHECK(firstWithPrefix(out, "PJ;1;").substr(firstWithPrefix(out, "PJ;1;").size() - 2) == ";-");
    }

    SECTION("fire: the running month is no month of the average, a few days are no monthly saving");
    {
        FireSettings s;
        s.inflationPct = 0;
        const int year = today.tm_year + 1900, month = today.tm_mon + 1;
        std::vector<SpendRow> rows;
        for (int back = 12; back >= 1; --back) {
            const int idx = year * 12 + month - 1 - back;
            rows.push_back(fireRow(idx / 12, idx % 12 + 1, 2000));
        }
        rows.push_back(fireRow(year, month, 60));
        CHECK(firstWithPrefix(Fire::compute(s, 30000, rows, "", today), "FN;").rfind("FN;30000;24000;AUTO;12;600000;", 0) == 0);
        const auto fn = SheetSerde::splitLine(firstWithPrefix(Fire::compute(s, 1000, {}, "R;2026-03-01;1000;1000", today), "FN;"));
        CHECK(fn.size() == 11 && fn[7] == "-" && fn[8] == "NONE");
    }

    SECTION("fire: a pot that is drawn down ends at 0, not in a growing debt");
    {
        FireSettings s;
        s.expensesMonthly = 3000;
        Flow::Measured measured;
        measured.valid = true;
        measured.months = 12;
        measured.expensesMonthly = 3000;
        measured.savingsMonthly = -500;
        bool negative = false;
        for (const auto &line: Fire::compute(s, 20000, {}, "", today, measured)) {
            if (line.rfind("PJ;", 0) != 0) continue;
            const auto f = SheetSerde::splitLine(line);
            for (int i = 2; i <= 5; ++i) negative = negative || std::stod(f[i]) < 0.0;
        }
        CHECK(!negative);
        // A debt at the start is paid off by the saving, never waived.
        s.returnPct = 0;
        s.inflationPct = 0;
        s.volatilityPct = 0;
        s.savingsMonthly = 100;
        CHECK(firstWithPrefix(Fire::compute(s, -2000, {}, "", today), "PJ;1;").rfind("PJ;1;-800;-800;-800;-800;", 0) == 0);
        // Nor by the simulated paths of the chart: without a spread they are the plain line.
        s.stopYear = 2036;
        s.stopMonth = 12;
        s.endAge = 0;
        size_t paths = 0;
        for (const auto &line: Fire::compute(s, -2000, {}, "", today)) {
            if (line.rfind("WP;", 0) != 0) continue;
            const auto f = SheetSerde::splitLine(line);
            ++paths;
            CHECK_NEAR(std::stod(f[4]), std::stod(f[2]), 0.02);
        }
        CHECK(paths > 10);
    }

    SECTION("fire: the simulated spread is the one the volatility means");
    {
        // 100,000 without saving at 7 % and 15 % volatility: the pot after y years is lognormal, its percentiles are known exactly.
        FireSettings s;
        s.returnPct = 7;
        s.inflationPct = 0;
        s.volatilityPct = 15;
        s.savingsMonthly = 0;
        const auto out = Fire::compute(s, 100000, {}, "", today);
        const double variance = std::log(1.0 + (0.15 / 1.07) * (0.15 / 1.07));
        for (const int y: {1, 4, 10}) {
            const auto f = SheetSerde::splitLine(firstWithPrefix(out, "PJ;" + std::to_string(y) + ";"));
            const double spread = std::sqrt(variance * y);
            const double median = 100000 * std::exp(y * (std::log(1.07) - variance / 2.0));
            CHECK_NEAR(std::stod(f[2]), 100000 * std::pow(1.07, y), 1.0);
            // 1000 paths: a fifth of the spread is four to five standard errors.
            CHECK_NEAR(std::stod(f[3]) / (median * std::exp(-1.28155 * spread)), 1.0, spread / 5);
            CHECK_NEAR(std::stod(f[4]) / median, 1.0, spread / 5);
            CHECK_NEAR(std::stod(f[5]) / (median * std::exp(1.28155 * spread)), 1.0, spread / 5);
        }
    }

    SECTION("fire: the withdrawal phase grows by the month, its simulation without a spread is the same line");
    {
        // 250,000 at 7 %, 1000 a month from now on, taken at each month's end.
        FireSettings s;
        s.expensesMonthly = 1000;
        s.savingsMonthly = 0;
        s.returnPct = 7;
        s.inflationPct = 0;
        s.volatilityPct = 0;
        s.stopYear = 2026;
        s.stopMonth = 3;
        const auto out = Fire::compute(s, 250000, {}, "", today);
        const double g = std::pow(1.07, 1.0 / 12.0);
        for (const int y: {1, 5, 12}) {
            const auto f = SheetSerde::splitLine(firstWithPrefix(out, "WP;" + std::to_string(y) + ";"));
            const double grown = std::pow(1.07, y);
            const double expected = 250000 * grown - 1000 * (grown - 1.0) / (g - 1.0);
            for (int i = 2; i <= 5; ++i) CHECK_NEAR(std::stod(f[static_cast<size_t>(i)]), expected, 0.5);
        }
        // Years before the withdrawals, with a spread: the lognormal pot again, from this simulation's own yearly steps.
        s.stopYear = 2036;
        s.volatilityPct = 15;
        const double variance = std::log(1.0 + (0.15 / 1.07) * (0.15 / 1.07));
        const auto f = SheetSerde::splitLine(firstWithPrefix(Fire::compute(s, 100000, {}, "", today), "WP;4;"));
        const double spread = std::sqrt(variance * 4), median = 100000 * std::exp(4 * (std::log(1.07) - variance / 2.0));
        CHECK_NEAR(std::stod(f[3]) / (median * std::exp(-1.28155 * spread)), 1.0, spread / 5);
        CHECK_NEAR(std::stod(f[4]) / median, 1.0, spread / 5);
        CHECK_NEAR(std::stod(f[5]) / (median * std::exp(1.28155 * spread)), 1.0, spread / 5);
    }

    SECTION("fire: the way there, Coast FIRE and the history");
    {
        FireSettings s;
        CHECK(Fire::parseLine("FI;4;200;1000;0;0;1990;60;0;-;-;-;-", 2026, s));
        // Series: 365 days, 3650 in total inflow -> 304.38 a month (overridden here).
        const std::string series = "R;2026-01-01;100;50|R;2026-01-31;150;0|R;2026-02-10;170;20";
        auto out = Fire::compute(s, 50000, {}, series, today);
        // 2400 a year -> 60000; 50000 + 1000 a month at 0 % -> 10 months -> 2027-01.
        CHECK(firstWithPrefix(out, "FN;") == "FN;50000;2400;MANUAL;0;60000;0.8333333333;1000;MANUAL;10;2027-01");
        // 10000 short at 0 % over 24 years = 288 months -> 34.72 a month.
        CHECK(firstWithPrefix(out, "CO;") == "CO;36;60;60000;0;34.72");
        // Volatility 0: the spread collapses onto the deterministic way.
        CHECK(firstWithPrefix(out, "PJ;1;") == "PJ;1;62000;62000;62000;62000;1");
        CHECK(countWithPrefix(out, "PJ;") == 10);
        CHECK(hasLine(out, "AH;2026-01;150"));
        CHECK(hasLine(out, "AH;2026-02;170"));

        CHECK(Fire::parseLine("FI;4;200;-;5;15;1990;60;0;-;-;-;-", 2026, s));
        out = Fire::compute(s, 50000, {}, series, today);
        // Auto saving: 70 over the 41 days of the series -> 70 / 41 * 30.4375.
        CHECK(firstWithPrefix(out, "FN;").find(";51.97;AUTO;") != std::string::npos);
        // Coast reached: growth alone gets there, no saving needed.
        CHECK(firstWithPrefix(out, "CO;") == "CO;36;60;18604.07;1;0");
        CHECK(Fire::compute(s, 50000, {}, series, today) == out);
        // 10000 at 5 % a year (monthly compounding) grows short of 60000 in 24
        // years: (60000 - 10000 g^288)(g - 1) / (g^288 - 1), g = 1.05^(1/12).
        CHECK(firstWithPrefix(Fire::compute(s, 10000, {}, series, today), "CO;") == "CO;36;60;18604.07;0;50.81");
        bool ordered = true;
        for (const auto &line: out) {
            if (line.rfind("PJ;", 0) != 0) continue;
            const auto f = SheetSerde::splitLine(line);
            ordered = ordered && std::stod(f[3]) < std::stod(f[4]) && std::stod(f[4]) < std::stod(f[5]);
        }
        CHECK(ordered);
    }

    SECTION("fire: out of reach within 100 years");
    {
        FireSettings s;
        CHECK(Fire::parseLine("FI;4;5000;0;0;0;-;-", 2026, s));
        const auto out = Fire::compute(s, 100, {}, "", today);
        const auto fn = SheetSerde::splitLine(firstWithPrefix(out, "FN;"));
        CHECK(fn.size() == 11 && fn[5] == "1500000" && std::fabs(std::stod(fn[6]) - 100.0 / 1500000) < 1e-12);
        CHECK(fn.size() == 11 && fn[9] == "-" && fn[10] == "-");
        CHECK(countWithPrefix(out, "PJ;") == 50);
        CHECK(firstWithPrefix(out, "PJ;50;") == "PJ;50;100;100;100;100;0");
        // Out of reach and no stop setting: no withdrawal phase.
        CHECK(countWithPrefix(out, "WD;") == 0 && countWithPrefix(out, "WP;") == 0);
    }

    SECTION("fire: the nominal return over inflation is the real return of the older line");
    {
        FireSettings older, nominal;
        CHECK(Fire::parseLine("FI;4;200;-;5;15;1990;60", 2026, older));
        CHECK(Fire::parseLine("FI;4;200;-;7.1;15;1990;60;2;-;-;-;-", 2026, nominal));
        const std::string series = "R;2026-01-01;100;50|R;2026-02-10;170;20";
        auto a = Fire::compute(older, 30000, {}, series, today);
        auto b = Fire::compute(nominal, 30000, {}, series, today);
        CHECK(a == b);
        // Inflation over the nominal return lowers the real one: a later FIRE month.
        CHECK(Fire::parseLine("FI;4;200;-;7.1;15;1990;60;4;-;-;-;-", 2026, nominal));
        const auto later = Fire::compute(nominal, 30000, {}, series, today);
        CHECK(std::stoi(SheetSerde::splitLine(firstWithPrefix(later, "FN;"))[9]) >
              std::stoi(SheetSerde::splitLine(firstWithPrefix(a, "FN;"))[9]));
    }

    SECTION("fire: the coast date");
    {
        FireSettings s;
        // 0 % real: the pot has to reach 60000 itself - 10 months of 1000 from 50000.
        CHECK(Fire::parseLine("FI;4;200;1000;0;0;1990;60;0;-;-;-;-", 2026, s));
        CHECK(firstWithPrefix(Fire::compute(s, 50000, {}, "", today), "CD;") == "CD;2027-01");
        CHECK(firstWithPrefix(Fire::compute(s, 10000, {}, "", today), "CD;") == "CD;2030-05");
        CHECK(firstWithPrefix(Fire::compute(s, 60000, {}, "", today), "CD;") == "CD;now");
        // Saving nothing never gets there.
        CHECK(Fire::parseLine("FI;4;200;0;0;0;1990;60;0;-;-;-;-", 2026, s));
        CHECK(firstWithPrefix(Fire::compute(s, 10000, {}, "", today), "CD;") == "CD;-");
        // At 5 % real 50000 grows past 60000 by 60 alone.
        CHECK(Fire::parseLine("FI;4;200;1000;5;0;1990;60;0;-;-;-;-", 2026, s));
        CHECK(firstWithPrefix(Fire::compute(s, 50000, {}, "", today), "CD;") == "CD;now");
        // Without the ages: no coast date.
        CHECK(Fire::parseLine("FI;4;200;1000;0;0;-;-;0;-;-;-;-", 2026, s));
        CHECK(countWithPrefix(Fire::compute(s, 50000, {}, "", today), "CD;") == 0);
    }

    SECTION("fire: the withdrawal phase - how long it lasts, the pension, the start");
    {
        FireSettings s;
        // 0 % real, no spread: 12000 a year -> 300000; 250000 + 500 a month
        // reaches it in 100 months (2034-07); then 1000 a month for 300 months.
        CHECK(Fire::parseLine("FI;4;1000;500;0;0;1990;60;0;-;-;-;-", 2026, s));
        auto out = Fire::compute(s, 250000, {}, "", today);
        CHECK(firstWithPrefix(out, "WD;") == "WD;2034-07;12000;-;300;2059-07;0;2090-03");
        // One WP line per year to the end age 100, the way there included.
        CHECK(countWithPrefix(out, "WP;") == 64);
        CHECK(firstWithPrefix(out, "WP;1;") == "WP;1;256000;256000;256000;256000;1");
        CHECK(firstWithPrefix(out, "WP;9;") == "WP;9;292000;292000;292000;292000;1");
        CHECK(firstWithPrefix(out, "WP;64;") == "WP;64;0;0;0;0;0");
        // The PJ lines keep saving: the withdrawal has its own stream.
        CHECK(firstWithPrefix(out, "PJ;1;") == "PJ;1;256000;256000;256000;256000;0");

        // A pension of 400 from 67 (2057-03) stretches it to 318 months.
        CHECK(Fire::parseLine("FI;4;1000;500;0;0;1990;60;0;400;67;-;-", 2026, s));
        out = Fire::compute(s, 250000, {}, "", today);
        CHECK(firstWithPrefix(out, "WD;") == "WD;2034-07;12000;2057-03;318;2061-01;0;2090-03");
        // A pension that covers the expenses from the start: nothing is drawn.
        CHECK(Fire::parseLine("FI;4;1000;500;0;0;1990;60;0;1000;-;-;-", 2026, s));
        out = Fire::compute(s, 250000, {}, "", today);
        CHECK(firstWithPrefix(out, "WD;") == "WD;2034-07;0;2034-07;forever;-;1;2090-03");

        // The stop month or age moves the start; the end age the horizon.
        CHECK(Fire::parseLine("FI;4;1000;500;0;0;1990;60;0;-;-;80;2030-01", 2026, s));
        out = Fire::compute(s, 250000, {}, "", today);
        CHECK(firstWithPrefix(out, "WD;").rfind("WD;2030-01;12000;-;", 0) == 0);
        CHECK(firstWithPrefix(out, "WD;").substr(firstWithPrefix(out, "WD;").size() - 8) == ";2070-03");
        CHECK(Fire::parseLine("FI;4;1000;500;0;0;1990;60;0;-;-;-;40", 2026, s));
        CHECK(firstWithPrefix(Fire::compute(s, 250000, {}, "", today), "WD;").rfind("WD;2030-03;", 0) == 0);
        // A stop age without a birth year falls back to the FIRE month; 50 years then.
        CHECK(Fire::parseLine("FI;4;1000;500;0;0;-;-;0;-;-;-;40", 2026, s));
        CHECK(firstWithPrefix(Fire::compute(s, 250000, {}, "", today), "WD;") ==
              "WD;2034-07;12000;-;300;2059-07;0;2084-07");

        // With a spread: the shares are fractions, the bands ordered, the same every run.
        CHECK(Fire::parseLine("FI;4;1000;500;7;15;1990;60;2;-;-;-;-", 2026, s));
        out = Fire::compute(s, 250000, {}, "", today);
        const auto wd = SheetSerde::splitLine(firstWithPrefix(out, "WD;"));
        CHECK(wd.size() == 8 && std::stod(wd[6]) > 0.0 && std::stod(wd[6]) < 1.0);
        bool banded = true;
        for (const auto &line: out) {
            if (line.rfind("WP;", 0) != 0) continue;
            const auto f = SheetSerde::splitLine(line);
            banded = banded && std::stod(f[3]) <= std::stod(f[4]) && std::stod(f[4]) <= std::stod(f[5]) &&
                     std::stod(f[6]) >= 0.0 && std::stod(f[6]) <= 1.0;
        }
        CHECK(banded);
        CHECK(Fire::compute(s, 250000, {}, "", today) == out);
    }

    SECTION("fire: past inputs count in today's euros");
    {
        FireSettings s;
        CHECK(Fire::parseLine("FI;4;-;-;7.1;15;-;-;2;-;-;-;-", 2026, s));
        // 100 a month in 2025-03 .. 2026-02: each month grown by 2 % a year to 2026-03.
        std::vector<SpendRow> rows;
        for (int i = 0; i < 12; ++i) rows.push_back(fireRow(2025 + (i + 2) / 12, (i + 2) % 12 + 1, 100));
        auto out = Fire::compute(s, 30000, rows, "", today);
        CHECK(firstWithPrefix(out, "FN;").rfind("FN;30000;1212.96;AUTO;12;30324.02;", 0) == 0);
        // The saving and the history: a 1000 inflow and value twelve months back are 1020 today.
        const std::string series = "R;2025-03-31;1000;1000|R;2026-03-10;500;0";
        out = Fire::compute(s, 30000, {}, series, today);
        CHECK(firstWithPrefix(out, "FN;").find(";89.99;AUTO;") != std::string::npos);
        CHECK(hasLine(out, "AH;2025-03;1020"));
        CHECK(hasLine(out, "AH;2026-03;500"));
        // The measured months, the same way.
        Flow::Measured m;
        m.valid = true;
        m.months = 12;
        m.expensesMonthly = 100;
        m.savingsMonthly = 50;
        for (int i = 0; i < 12; ++i) m.monthly.push_back({2025 * 12 + 2 + i, 100, 50});
        out = Fire::compute(s, 30000, {}, "", today, m);
        CHECK(firstWithPrefix(out, "FN;").rfind("FN;30000;1212.96;MEASURED;12;30324.02;", 0) == 0);
        CHECK(firstWithPrefix(out, "FN;").find(";50.54;MEASURED;") != std::string::npos);
        // No inflation: as recorded.
        CHECK(Fire::parseLine("FI;4;-;-;7.1;15;-;-;0;-;-;-;-", 2026, s));
        CHECK(firstWithPrefix(Fire::compute(s, 30000, rows, "", today), "FN;").rfind("FN;30000;1200;AUTO;12;30000;", 0) == 0);
    }

    SECTION("fire: a flat saving loses value, an indexed one keeps it");
    {
        FireSettings s;
        CHECK(Fire::parseLine("FI;4;1000;500;2;0;1990;60;2;-;-;-;-", 2026, s));
        CHECK(s.savingsIndexed);
        CHECK(Fire::lineOf(s) == "FI;4;1000;500;2;0;1990;60;2;-;-;-;-");
        auto out = Fire::compute(s, 250000, {}, "", today);
        CHECK(firstWithPrefix(out, "FN;") == "FN;250000;12000;MANUAL;0;300000;0.8333333333;500;MANUAL;100;2034-07");
        CHECK(firstWithPrefix(Fire::compute(s, 10000, {}, "", today), "CO;") == "CO;36;60;300000;0;1006.94");

        CHECK(Fire::parseLine("FI;4;1000;500;2;0;1990;60;2;-;-;-;-;flat", 2026, s));
        CHECK(!s.savingsIndexed);
        CHECK(Fire::lineOf(s) == "FI;4;1000;500;2;0;1990;60;2;-;-;-;-;flat");
        CHECK(Fire::parseLine("FI;4;1000;500;2;0;1990;60;2;-;-;-;-;indexed", 2026, s) && s.savingsIndexed);
        FireSettings untouched;
        CHECK(!Fire::parseLine("FI;4;1000;500;2;0;1990;60;2;-;-;-;-;x", 2026, untouched));
        CHECK(Fire::parseLine("FI;4;1000;500;2;0;1990;60;2;-;-;-;-;flat", 2026, s));
        // 500 a month losing 2 % a year: 110 months instead of 100.
        out = Fire::compute(s, 250000, {}, "", today);
        CHECK(firstWithPrefix(out, "FN;") == "FN;250000;12000;MANUAL;0;300000;0.8333333333;500;MANUAL;110;2035-05");
        CHECK(std::stod(SheetSerde::splitLine(firstWithPrefix(out, "PJ;1;"))[2]) < 256000);
        CHECK(SheetSerde::splitLine(firstWithPrefix(out, "PJ;1;"))[2] ==
              SheetSerde::splitLine(firstWithPrefix(out, "WP;1;"))[2]);
        CHECK(firstWithPrefix(out, "WD;").rfind("WD;2035-05;", 0) == 0);
        // The first month's saving that closes the gap when it does not grow.
        CHECK(firstWithPrefix(Fire::compute(s, 10000, {}, "", today), "CO;") == "CO;36;60;300000;0;1264.07");
    }
}

// DataHolder instances are independent cores: neither the manager nor
// the sheet is shared, and a reset returns one to the never-initialized
// state the process singleton starts in.
void testDataHolderInstances() {
    SECTION("DataHolder: instances do not share the manager or the sheet");
    {
        DataHolder a;
        DataHolder b;
        CHECK(!a.isInitialized());
        bool threw = false;
        try { a.getTransactionManager(); } catch (const std::runtime_error &) { threw = true; }
        CHECK(threw);                       // cold: no manager yet

        a.setTransactionManager(std::make_unique<TransactionManager>());
        b.setTransactionManager(std::make_unique<TransactionManager>());
        CHECK(a.getTransactionManager() != b.getTransactionManager());
        // Independent of the test order: the process instance gets its own manager here.
        DataHolder::getInstance().resetForTests();
        DataHolder::getInstance().setTransactionManager(std::make_unique<TransactionManager>());
        CHECK(a.getTransactionManager() != DataHolder::getInstance().getTransactionManager());

        CHECK(a.sheetSet("L;loan-a;Car;12000;4.5;2024-01-01;2029-01-01;223.71"));
        CHECK(a.sheetList("L").size() == 1);
        CHECK(b.sheetList("L").empty());
        CHECK(b.getSheet().getLiabilities().empty());

        a.resetForTests();
        CHECK(!a.isInitialized());
        CHECK(a.getSheet().getLiabilities().empty());
        CHECK(a.sheetList("L").empty());    // no live core: empty, no throw
    }
}

// Every row carries the export it came from (RowSource.h): the parsers tag
// it, the v7 save keeps it, and rows without one (an older save, the own
// export) get it from their marks.
void testRowSource() {
    SECTION("row source: tagged by the parser, kept by the save, guessed for old rows");
    CHECK(parseCdc(cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")).getSource() == "cdc");
    CHECK(parseBlockPit("01.03.2024 10:00:00;Kraken;Trade;EUR;100;BTC;0.002;;;;t3;API;Kraken").getSource() == "blockpit");
    ManualTx m;
    m.id = "s1";
    m.time = "2024-01-10T10:00:00";
    m.type = ManualType::Buy;
    m.symbol = "BTC";
    m.amount = 1.0;
    m.eur = 100.0;
    CHECK(DataHolder::manualRow(m).getSource() == "manual");

    // The guess reads the marks the rows already carry.
    CHECK(guessRowSource("manual:x", "", "", false) == "manual");
    CHECK(guessRowSource("mpd:p:BUY:1", "", "", false) == "mapped");
    CHECK(guessRowSource("trs:abc", "EUR", "", false) == "tr");
    CHECK(guessRowSource("flx:1", "EUR", "", false) == "flatex");
    CHECK(guessRowSource("krl:L1", "", "", false) == "kraken");
    CHECK(guessRowSource("", "Source: Kraken", "Trade", false) == "blockpit");
    CHECK(guessRowSource("t3", "EUR (USD 200) | Source: Kraken", "Trade", false) == "blockpit");
    CHECK(guessRowSource("t4", "USD | Source: Kraken | Comment: x", "Trade", false) == "blockpit");
    // The mark leads the notes or follows a " | ": a "Source: " inside other
    // text, or on a hash-prefixed row, is no BlockPit row (the same rule
    // picks the rows the BlockPit overlap check compares against).
    CHECK(guessRowSource("", "Open Source: x", "crypto_purchase", false) == "cdc");
    CHECK(guessRowSource("mp:p:BUY:1", "Source: Kraken", "", false) == "mapped");
    CHECK(guessRowSource("", "", "Swap", false) == "kraken");
    CHECK(guessRowSource("", "EUR", "buy", false) == "kraken");
    CHECK(guessRowSource("", "USD", "crypto_purchase", false) == "cdc");
    CHECK(guessRowSource("", "", "", true) == "card");
    CHECK(guessRowSource("curve-1", "Food: x", "", true) == "curve");

    // The XML the app reads carries it.
    TransactionData d;
    d.source = "blockpit";
    TransactionData back;
    back.deserializeFromXml(TransactionData::serializeToXml(d));
    CHECK(back.source == "blockpit");

    // A v7 save + load keeps every row's tag.
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_row_source").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm->saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(!loaded.getTransactions().empty());
    for (const auto &tx: loaded.getTransactions()) CHECK(tx.getSource() == "cdc");
    for (const auto &[c, w]: loaded.getWallets())
        for (const auto &tx: w.getTransactions()) CHECK(tx.getSource() == "cdc");

    // Rows handed in without a tag (an older cloud document) get the guess.
    TransactionData blockPitRow;
    blockPitRow.transactionId = 1;
    blockPitRow.currencyType = "BTC";
    blockPitRow.transactionTypeOrdinal = crypto_purchase;
    blockPitRow.notes = "Source: Bitpanda";
    TransactionManager fresh;
    fresh.setTransactionData({blockPitRow});
    CHECK(fresh.getTransactions().size() == 1 && fresh.getTransactions()[0].getSource() == "blockpit");
}

void testRowParty() {
    SECTION("row party: kept by the XML and the save; a v7 record reads without it");
    TransactionData d;
    d.party = "iban=AT099999900077979860|account=AT989999900000004711";
    TransactionData back;
    back.deserializeFromXml(TransactionData::serializeToXml(d));
    CHECK(back.party == d.party);

    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_row_party").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    TransactionData row;
    row.transactionDate.tm_year = 124;
    row.transactionDate.tm_mday = 2;
    row.currencyType = "EUR";
    row.source = "mapped";
    row.party = "iban=AT099999900077979860";
    {
        std::ofstream f(dir + "v8", std::ios::binary);
        BinaryUtil::Writer w(f);
        BinaryUtil::writeTransaction(w, row);
    }
    // A v8 record is the v9 one without the copy role.
    std::filesystem::resize_file(dir + "v8", std::filesystem::file_size(dir + "v8") - 1);
    BinaryUtil::Reader r8;
    CHECK(r8.open(dir + "v8"));
    TransactionData read8;
    CHECK(BinaryUtil::readTransaction(r8, read8, BinaryUtil::TxRecordLayout::V8));
    CHECK(read8.party == row.party && read8.source == "mapped" && r8.remaining() == 0);
    CHECK(BinaryUtil::txLayoutOf(8) == BinaryUtil::TxRecordLayout::V8);
    CHECK(BinaryUtil::txLayoutOf(7) == BinaryUtil::TxRecordLayout::V7);

    // A v7 record is the v8 one without the trailing party string.
    row.party.clear();
    {
        std::ofstream f(dir + "v7", std::ios::binary);
        BinaryUtil::Writer w(f);
        BinaryUtil::writeTransaction(w, row);
    }
    std::filesystem::resize_file(dir + "v7", std::filesystem::file_size(dir + "v7") - 5);
    BinaryUtil::Reader r7;
    CHECK(r7.open(dir + "v7"));
    TransactionData read7;
    read7.party = "stale";
    CHECK(BinaryUtil::readTransaction(r7, read7, BinaryUtil::TxRecordLayout::V7));
    CHECK(read7.source == "mapped" && read7.party.empty() && r7.remaining() == 0);
    CHECK(BinaryUtil::minTransactionSize(BinaryUtil::TxRecordLayout::V8) ==
          BinaryUtil::minTransactionSize(BinaryUtil::TxRecordLayout::V7) + 4);

    // A save + load keeps the card rows' party.
    const auto lines = loadFixture("stmk_umsaetze.csv");
    const MappedCsv::Profile *p = MappedCsv::matchBuiltin(lines);
    CHECK(p != nullptr);
    if (p == nullptr) return;
    TransactionManager tm;
    CHECK(tm.importMapped(lines, *p) == 1004);
    CHECK(tm.saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(loaded.getCardTransactions().size() == 1004);
    size_t same = 0, filled = 0;
    for (size_t i = 0; i < loaded.getCardTransactions().size() && i < tm.getCardTransactions().size(); ++i) {
        if (loaded.getCardTransactions()[i].getParty() == tm.getCardTransactions()[i].getParty()) ++same;
        if (!loaded.getCardTransactions()[i].getParty().empty()) ++filled;
    }
    CHECK(same == 1004 && filled == 1004);
}

//! Wallet, id, sign and role of every copy that is not the row itself.
static std::multiset<std::string> copyRoles(TransactionManager &tm) {
    std::multiset<std::string> out;
    for (const auto &[key, wallet]: tm.getWallets())
        for (const auto &tx: wallet.getTransactions())
            if (tx.getCopyRole() != CopyRole::Row)
                out.insert(key + ";" + std::to_string(tx.getTransactionId()) + ";" + (tx.getAmount() < 0 ? "-" : "+") + ";" +
                           std::to_string(static_cast<int>(tx.getCopyRole())));
    return out;
}

void testCopyRoles() {
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_copy_roles").string() + "/";
    const auto fresh = [&] {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    };

    SECTION("copy role: a role the build does not know makes the record unreadable");
    fresh();
    TransactionData row;
    row.transactionDate.tm_year = 124;
    row.transactionDate.tm_mday = 2;
    row.copyRole = CopyRole::Fee;
    for (const int role: {-1, 4}) {
        {
            std::ofstream f(dir + "row", std::ios::binary);
            BinaryUtil::Writer w(f);
            BinaryUtil::writeTransaction(w, row);
        }
        if (role >= 0) {
            std::fstream f(dir + "row", std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(-1, std::ios::end);
            f.put(static_cast<char>(role));
        }
        BinaryUtil::Reader r;
        CHECK(r.open(dir + "row"));
        TransactionData read;
        CHECK(BinaryUtil::readTransaction(r, read, BinaryUtil::txLayoutOf(BinaryUtil::kVersionCurrent)) == (role < 0));
        if (role < 0) CHECK(read.copyRole == CopyRole::Fee && r.remaining() == 0);
    }
    CHECK(BinaryUtil::minTransactionSize(BinaryUtil::TxRecordLayout::V9) ==
          BinaryUtil::minTransactionSize(BinaryUtil::TxRecordLayout::V8) + 1);

    // A restore numbers the rows anew.
    const auto unnumbered = [](const std::multiset<std::string> &roles) {
        std::multiset<std::string> out;
        for (const auto &r: roles) {
            const size_t a = r.find(';'), b = r.find(';', a + 1);
            out.insert(r.substr(0, a) + r.substr(b));
        }
        return out;
    };

    SECTION("copy role: the import names each copy, the guess for older data agrees on every fixture");
    const std::vector<std::string> kfee{
            blockPitHeader(),
            bpLine("01.01.2024 10:00:00", "Kraken", "Gift Received", "", "", "KFEE", "1000"),
            bpLine("02.01.2024 10:00:00", "Kraken", "Deposit", "", "", "ADA", "100", "KFEE", "5"),
            bpLine("03.01.2024 10:00:00", "Kraken", "Staking", "", "", "ADA", "1", "KFEE", "2"),
            bpLine("04.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "BTC", "0.01", "KFEE", "3"),
            bpLine("05.01.2024 10:00:00", "Kraken", "Trade", "BTC", "0.004", "ETH", "0.05", "KFEE", "1"),
            bpLine("06.01.2024 10:00:00", "Kraken", "Trade", "ETH", "0.02", "EUR", "45")};
    std::set<CopyRole> seen;
    const auto check = [&](TransactionManager &tm, const char *name) {
        const auto live = copyRoles(tm);
        for (const auto &[key, wallet]: tm.getWallets())
            for (const auto &tx: wallet.getTransactions()) seen.insert(tx.getCopyRole());
        const auto taxRows = tm.getTaxRows().size();
        const auto legs = tm.getUncostedLegs();
        fresh();
        CHECK(tm.saveData(dir));
        TransactionManager loaded;
        CHECK(loaded.loadData(dir));
        CHECK(copyRoles(loaded) == live);
        CHECK(loaded.getTaxRows().size() == taxRows);
        CHECK(loaded.getUncostedLegs() == legs);
        // An own export does not say what a copy is: the restore guesses.
        BalanceSheet empty;
        std::tm now{};
        now.tm_year = 126;
        now.tm_mday = 1;
        TransactionManager restored;
        std::string section;
        restored.restoreOwnExport(fileLines(CsvExport::buildCsvFile(tm, empty, now)), section);
        const auto named = unnumbered(live), guessed = unnumbered(copyRoles(restored));
        CHECK(named == guessed);
        if (named != guessed) printf("  %s: %zu copies named, %zu guessed\n", name, named.size(), guessed.size());
    };
    check(*buildTmFromBlockPitLines(kfee), "kfee");
    const struct { const char *name; Mode mode; } files[] = {
            {"cdc_crypto.csv", Mode::CDC}, {"blockpit_export.csv", Mode::BlockPit}, {"blockpit_10k.csv", Mode::CDC},
            {"bitpanda_export.csv", Mode::BitpandaCsv}, {"kraken_trades.csv", Mode::Kraken}, {"kraken_ledger.csv", Mode::Kraken}};
    for (const auto &f: files) {
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData(loadFixture(f.name), static_cast<int>(f.mode), "tests.log", 0));
        TransactionManager &tm = *DataHolder::getInstance().getTransactionManager();
        check(tm, f.name);
        clearAll();
    }
    for (const char *name: {"tr_transactions.csv", "tr_linked.csv", "tr_statement.txt"}) {
        TransactionManager tm;
        CHECK(tm.importTradeRepublic(loadFixture(name)) > 0);
        check(tm, name);
    }
    for (const char *name: {"mapped_exchange.csv", "onchain_btc.csv"}) {
        const auto lines = loadFixture(name);
        const auto *profile = MappedCsv::matchBuiltin(lines);
        if (profile == nullptr) continue;
        TransactionManager tm;
        CHECK(tm.importMapped(lines, *profile) > 0);
        check(tm, name);
    }
    CHECK(seen.size() == 4);   // every role occurs

    SECTION("copy role: a save a v8 build wrote loads with the roles and is kept as the present version");
    auto live = buildTmFromBlockPitLines(kfee);
    fresh();
    for (const char *name: {"wallets", "cardWallets", "state"})
        std::filesystem::copy_file(std::filesystem::path(NF_TX_CORE_TEST_DATA_DIR) / "save_v8" / name, dir + name);
    TransactionManager old;
    CHECK(old.loadData(dir));
    CHECK(unnumbered(copyRoles(old)) == unnumbered(copyRoles(*live)));
    CHECK(old.getTaxRows().size() == live->getTaxRows().size());
    for (const auto &[key, wallet]: live->getWallets()) {
        CHECK_NEAR(static_cast<double>(old.getWallets().at(key).getBalance()), static_cast<double>(wallet.getBalance()), 1e-12);
        CHECK_NEAR(static_cast<double>(old.getWallets().at(key).getMoneySpent()), static_cast<double>(wallet.getMoneySpent()), 1e-9);
        CHECK(old.getWallets().at(key).getLedger().size() == wallet.getLedger().size());
    }
    CHECK(old.saveData(dir));
    std::vector<WalletStruct> stored;
    CHECK(BinaryUtil::readWalletStore(dir + "wallets", stored) == BinaryUtil::kVersionCurrent);
}

void testThirdTokenFeeSurvivesLoad() {
    SECTION("load: a one-leg row with its fee in a third token rebuilds both wallets' ledgers");
    std::vector<std::string> data{
            blockPitHeader(),
            bpLine("01.01.2024 10:00:00", "Kraken", "Gift Received", "", "", "KFEE", "1000"),
            bpLine("02.01.2024 10:00:00", "Kraken", "Deposit", "", "", "ADA", "100", "KFEE", "5"),
            bpLine("03.01.2024 10:00:00", "Kraken", "Staking", "", "", "ADA", "1", "KFEE", "2"),
            bpLine("04.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "BTC", "0.01", "KFEE", "3"),
    };
    auto tm = buildTmFromBlockPitLines(data);
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("ADA").getBalance()), 101.0, 1e-12);
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("KFEE").getBalance()), 990.0, 1e-12);
    checkLedgersSurviveLoad(*tm, "third_token_fee");
    // The tax sees the three fees, each as a row of its own.
    CHECK(tm->getTaxRows().size() == tm->getTransactions().size() + 3);
}
