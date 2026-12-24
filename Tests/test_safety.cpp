// What a damaged save, a cut parse or a broken line may cost: never the
// user's own entries, never more than the line itself.
#include "test_util.h"
#include "../MappedCsv.h"

#include <chrono>
#include <sstream>

namespace {

std::string freshDir(const char *name) {
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_safety" / name).string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

void cutTail(const std::string &path, size_t bytes) {
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - bytes);
}

std::vector<std::string> linesOf(const std::string &text) {
    std::vector<std::string> out;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
}

const char *const kNote = "T;t1;2024-05-01T10:00:00;BUY;BTC;1;100;mine";

void testDamagedSaveKeepsSheet() {
    SECTION("load: a damaged or missing wallet file never costs the balance sheet");
    for (const bool missing: {false, true}) {
        const std::string dir = freshDir(missing ? "missing" : "damaged");
        auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
        tm->setBalanceSheetText(kNote);
        CHECK(tm->saveData(dir));
        if (missing) std::filesystem::remove(dir + "wallets");
        else cutTail(dir + "wallets", 20);

        TransactionManager loaded;
        CHECK(loaded.checkSavedData(dir));
        loaded.loadData(dir);
        CHECK(loaded.getTransactions().empty());
        CHECK(loaded.getBalanceSheetText() == kNote);
        CHECK(loaded.saveData(dir));
        TransactionManager again;
        again.loadData(dir);
        CHECK(again.getBalanceSheetText() == kNote);
    }

    SECTION("load: an unreadable state file is set aside before anything overwrites it");
    const std::string dir = freshDir("state");
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    tm->setBalanceSheetText(kNote);
    CHECK(tm->saveData(dir));
    cutTail(dir + "state", 3);
    const auto size = std::filesystem::file_size(dir + "state");
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(loaded.saveData(dir));
    CHECK(std::filesystem::exists(dir + "state.damaged") && std::filesystem::file_size(dir + "state.damaged") == size);
}

void testCutParseKeepsRows() {
    SECTION("budget: a file cut while parsing books the rows it read and reports the rest");
    std::vector<std::string> data{CDC_HEADER};
    for (int i = 0; i < 60000; ++i) data.push_back(cdcLine("2024-01-01 10:00:00", "BTC", "1", "10", "crypto_purchase"));
    const auto begin = std::chrono::steady_clock::now();
    TransactionParser whole(data);
    whole.parseFromCsv(Mode::CDC);
    const auto fullMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
    bool cutMidFile = false;
    // The host decides where a budget lands: try shares of the whole parse.
    for (int percent = 90; percent >= 10 && !cutMidFile; percent -= 10) {
        DataHolder::getInstance().resetForTests();
        if (!initWithData(data, static_cast<int>(Mode::CDC), "tests.log", std::max<long long>(1, fullMs * percent / 100))) continue;
        TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
        const size_t rows = tm->getTransactions().size();
        if (rows == 60000) continue;
        cutMidFile = true;
        CHECK(ParseBudget::wasCut());
        CHECK(ParseBudget::unprocessedRows() == static_cast<int>(60000 - rows));
        CHECK(tm->getWallets().count("BTC") == 1 && tm->getWallets().at("BTC").getTransactions().size() == rows);
    }
    CHECK(cutMidFile);
    DataHolder::getInstance().resetForTests();
}

void testTradeWithoutSides() {
    SECTION("BlockPit: a trade line that names no side is one failed line, not a failed import");
    const std::vector<std::string> data{
            blockPitHeader(),
            bpLine("01.01.2024 10:00:00", "Bitpanda", "Trade", "", "", "", ""),
            bpLine("02.01.2024 10:00:00", "Bitpanda", "Trade", "EUR", "100", "BTC", "0.01"),
    };
    TransactionParser parser(data);
    parser.parseFromCsv(Mode::BlockPit);
    CHECK(parser.getFailedLines() == 1);
    CHECK(parser.getTransactions().size() == 1);
    DataHolder::getInstance().resetForTests();
    bool ok = false;
    try {
        ok = initWithData(data, static_cast<int>(Mode::BlockPit), "tests.log", 0);
    } catch (const std::exception &) {
    }
    CHECK(ok);
    DataHolder::getInstance().resetForTests();
}

void testSheetTextsSurviveLoad() {
    SECTION("sheet: a line break pasted into a note does not cut the entry");
    const std::tm now = SheetSerde::todayWallClock();
    BalanceSheet sheet;
    CHECK(sheet.setLine("T;t1;2024-05-01T10:00:00;BUY;BTC;1;100;first\nsecond"));
    CHECK(sheet.setLine("A;a1;Car;ART;5000;2024-05-01T10:00:00;one\r\ntwo"));
    BalanceSheet back;
    CHECK(back.parse(sheet.serialize(now)) == 0);
    CHECK(back.serialize(now) == sheet.serialize(now));
    CHECK(back.serialize(now).find("first second") != std::string::npos);

    SECTION("sheet: a raise notice of a mandate without a creditor survives the load");
    BalanceSheet raised;
    raised.setRaiseLatch("", "MANDATE-1", "2024-05-01");
    BalanceSheet loaded;
    CHECK(loaded.parse(raised.serialize(now)) == 0);
    CHECK(loaded.raiseLatch("", "MANDATE-1") == "2024-05-01");
}

void testOwnExportRestore() {
    const std::tm now = SheetSerde::todayWallClock();
    SECTION("own export: amounts beyond ten digits come back whole, the ledger survives save + load");
    {
        auto tm = buildTmFromCdcLines({CDC_HEADER,
                                       cdcLine("2024-01-01 10:00:00", "ADA", "1234.12345644", "500", "crypto_purchase"),
                                       cdcLine("2024-01-02 10:00:00", "ADA", "2345.23456744", "900", "crypto_purchase"),
                                       cdcLine("2024-01-03 10:00:00", "ADA", "-3579.35802388", "1600", "crypto_viban_exchange")});
        TransactionManager restored;
        std::string sheet;
        CHECK(restored.restoreOwnExport(linesOf(CsvExport::buildCsvFile(*tm, BalanceSheet(), now)), sheet) > 0);
        for (const auto &tx: restored.getWallets().at("ADA").getTransactions())
            if (tx.getAmount() > 2000.0L) CHECK_NEAR(static_cast<double>(tx.getAmount()), 2345.23456744, 1e-10);
        checkLedgersSurviveLoad(restored, "own_export_digits");
    }

    SECTION("own export: a restored withdrawal stays in its coin's wallet list, also after save + load");
    {
        auto tm = buildTmFromCdcLines({CDC_HEADER,
                                       cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase"),
                                       cdcLine("2024-01-02 10:00:00", "BTC", "-0.1", "10", "crypto_withdrawal"),
                                       cdcLine("2024-01-03 10:00:00", "BTC", "0.2", "0", "crypto_deposit")});
        const auto inCoin = [](TransactionManager &m) {
            const int id = m.getWallets().at("BTC").getWalletId();
            size_t n = 0;
            for (const auto &tx: m.getTransactions()) n += tx.getWalletId() == id;
            return n;
        };
        CHECK(inCoin(*tm) == 3);
        TransactionManager restored;
        std::string sheet;
        CHECK(restored.restoreOwnExport(linesOf(CsvExport::buildCsvFile(*tm, BalanceSheet(), now)), sheet) > 0);
        CHECK(inCoin(restored) == 3);
        const std::string dir = freshDir("outside");
        CHECK(restored.saveData(dir));
        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(inCoin(loaded) == 3);
        checkLedgersSurviveLoad(restored, "own_export_outside");
    }
}

void testRestoredWalletsWithoutRows() {
    SECTION("legacy restore: wallets that hold totals but no rows stay when a row is added");
    TransactionManager tm;
    WalletData cro;
    WalletData::deserializeFromXml(walletDataXml(Wallet::getWalletIdCounter() + 10, "CRO", 500.0), cro);
    tm.setWalletData({cro});
    CHECK(tm.getWallets().count("CRO") == 1);
    std::vector<BaseTransaction> added{parseCdc(cdcLine("2024-01-01 10:00:00", "ETH", "1", "10", "crypto_purchase"))};
    tm.appendTransactions(added, Mode::CDC);
    CHECK(tm.getWallets().count("CRO") == 1 && tm.getWallets().count("ETH") == 1);
}

void testCardPaymentNextToBank() {
    SECTION("card: a payment never joins a bank account's wallet that shares its first word");
    const auto lines = loadFixture("stmk_umsaetze.csv");
    const MappedCsv::Profile *bank = MappedCsv::matchBuiltin(lines);
    CHECK(bank != nullptr);
    if (bank == nullptr) return;
    TransactionManager tm;
    CHECK(tm.importMapped(lines, *bank) > 0);
    CHECK(tm.getCardWallets().count(bank->name) == 1);
    const auto before = tm.getCardWallets().at(bank->name).getBalance();
    const std::string word = bank->name.substr(0, bank->name.find(' '));
    TransactionParser parser({CDC_HEADER, "2024-04-02 12:00:00," + word + " Graz ATM,EUR,-200.00,,,EUR,-200.00,-220.00,0,"});
    parser.parseFromCsv(Mode::Card);
    tm.appendTransactions(parser.getTransactions(), Mode::Card);
    CHECK(tm.getCardWallets().at(bank->name).getCurrencyType() == bank->name);
    CHECK_NEAR(static_cast<double>(tm.getCardWallets().at(bank->name).getBalance()), static_cast<double>(before), 1e-9);
    tm.calculateWalletBalances();
    CHECK_NEAR(std::fabs(tm.getTotalMoneySpentCard()), 200.0, 1e-9);
}

void testAlertsWithoutPrice() {
    SECTION("alerts: a held position without a price fires no price alert and keeps a reached goal reached");
    DataHolder::getInstance().resetForTests();
    const std::vector<std::string> data{CDC_HEADER, cdcLine("2024-01-01 10:00:00", "XYZQ", "1", "100", "crypto_purchase")};
    CHECK(initWithData(data, static_cast<int>(Mode::CDC), "tests.log", 0));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    const auto price = [&](double eur) {
        std::vector<double> prices;
        for (const auto &c: tm->getCurrencies()) prices.push_back(c == "XYZQ" ? eur : 1.0);
        tm->setPrices(prices);
        tm->calculateWalletBalances();
    };
    CHECK(sheetSet("AL;a1;XYZQ;BELOW;5;0;-"));
    CHECK(sheetSet("G;g1;Fund;150;-;ASSETS"));
    price(200.0);
    CHECK(DataHolder::getInstance().alertCheck().size() == 1);   // the goal
    price(0.0);
    CHECK(DataHolder::getInstance().alertCheck().empty());
    price(200.0);
    CHECK(DataHolder::getInstance().alertCheck().empty());
    price(4.0);
    CHECK(DataHolder::getInstance().alertCheck().size() == 1);   // the price alert, once it has one
    price(200.0);
    CHECK(DataHolder::getInstance().alertCheck().size() == 1);   // the goal swung: reached again
    DataHolder::getInstance().resetForTests();
}

void testKeepNothing() {
    SECTION("keep nothing: no save, no auto-save and no log line reaches the disk until it is switched back");
    const std::string dir = freshDir("keep");
    const std::string log = dir + "core.log";
    DataHolder::getInstance().resetForTests();
    CHECK((coreQuery("KEEP;0") == std::vector<std::string>{"0"}));
    const std::vector<std::string> data{CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")};
    CHECK(initWithData(data, static_cast<int>(Mode::CDC), log, 0));
    CHECK(DataHolder::getInstance().saveData(dir + "save/"));   // nothing to keep is no failure
    CHECK(sheetSet(kNote));
    FileLog::e("Test", "a line");
    CHECK(!std::filesystem::exists(dir + "save") && !std::filesystem::exists(log));

    CHECK((coreQuery("KEEP;1") == std::vector<std::string>{"1"}));
    CHECK(DataHolder::getInstance().saveData(dir + "save/"));
    CHECK(std::filesystem::exists(dir + "save/state"));
    DataHolder::getInstance().resetForTests();
    FileLog::init("tests.log", true, FileLog::kError);
}

} // namespace

void testSafety() {
    testKeepNothing();
    testAlertsWithoutPrice();
    testDamagedSaveKeepsSheet();
    testCutParseKeepsRows();
    testTradeWithoutSides();
    testSheetTextsSurviveLoad();
    testOwnExportRestore();
    testRestoredWalletsWithoutRows();
    testCardPaymentNextToBank();
}
