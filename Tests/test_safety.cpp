// What a damaged save, a cut parse or a broken line may cost: never the
// user's own entries, never more than the line itself.
#include "test_util.h"
#include "../MappedCsv.h"

#include <chrono>
#include <sstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

void testConsoleCanBeSilent() {
    SECTION("log: with the console off a line goes to the file only");
    const std::string log = freshDir("console") + "core.log";
    FileLog::init(log, true, FileLog::kInfo);
    std::ostringstream out;
    auto *const before = std::cout.rdbuf(out.rdbuf());
    auto *const errBefore = std::cerr.rdbuf(out.rdbuf());
    CHECK((coreQuery("CONSOLE;0") == std::vector<std::string>{"0"}));
    FileLog::i("Test", "a row text");
    FileLog::e("Test", "another row text");
    const std::string silent = out.str();
    CHECK((coreQuery("CONSOLE;1") == std::vector<std::string>{"1"}));
    FileLog::i("Test", "a row text");
    std::cout.rdbuf(before);
    std::cerr.rdbuf(errBefore);
    CHECK(silent.empty());
    CHECK(out.str().find("a row text") != std::string::npos);
    std::ifstream in(log);
    const std::string file((std::istreambuf_iterator<char>(in)), {});
    CHECK(file.find("another row text") != std::string::npos);
    FileLog::init("tests.log", true, FileLog::kError);
}

void testLogStaysSmall() {
    SECTION("log: the file is cut while the program runs, the newest lines stay");
    const std::string log = freshDir("log_cap") + "core.log";
    FileLog::setToConsole(false);
    FileLog::init(log, true, FileLog::kInfo);
    const std::string text(200, 'x');
    for (int i = 0; i < 12000; ++i) FileLog::i("Test", text + std::to_string(i));
    CHECK(std::filesystem::file_size(log) < 2 * 1024 * 1024);
    std::ifstream in(log);
    std::string line, last;
    int lines = 0;
    bool whole = true;
    while (std::getline(in, line)) {
        ++lines;
        whole = whole && line.find(": Info: ") != std::string::npos;
        last = line;
    }
    CHECK(whole);
    CHECK(lines >= 500);
    CHECK(last.size() > 5 && last.substr(last.size() - 5) == "11999");
    FileLog::init("tests.log", true, FileLog::kError);
    FileLog::setToConsole(true);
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

void testNegativeBalanceHasAPrice() {
    SECTION("unpriced: a priced wallet below zero is no missing price, a reached goal re-arms");
    DataHolder::getInstance().resetForTests();
    const std::vector<std::string> data{CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase"),
                                        cdcLine("2024-01-02 10:00:00", "ETH", "-2", "20", "crypto_withdrawal")};
    CHECK(initWithData(data, static_cast<int>(Mode::CDC), "tests.log", 0));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    const auto price = [&](double btc, double eth) {
        std::vector<double> prices;
        for (const auto &c: tm->getCurrencies()) prices.push_back(c == "BTC" ? btc : c == "ETH" ? eth : 1.0);
        tm->setPrices(prices);
        tm->calculateWalletBalances();
    };
    price(1000.0, 5.0);
    CHECK(tm->getWallets().at("ETH").getBalance() < 0.0L);
    CHECK(tm->getUnpricedHeld().empty());
    const auto look = coreQuery("LOOKTHROUGH;COUNTRY;");
    CHECK(!look.empty());
    CHECK(std::none_of(look.begin(), look.end(), [](const std::string &l) { return l.rfind("LU;", 0) == 0; }));
    CHECK(sheetSet("G;g1;Fund;500;-;ASSETS"));
    CHECK(DataHolder::getInstance().alertCheck().size() == 1);
    price(100.0, 5.0);
    CHECK(DataHolder::getInstance().alertCheck().empty());
    price(1000.0, 5.0);
    CHECK(DataHolder::getInstance().alertCheck().size() == 1);   // reached again
    // Below zero and without a price: still named.
    price(1000.0, 0.0);
    CHECK(tm->getUnpricedHeld() == std::set<std::string>{"ETH"});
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

void testBudgetLatchFollowsTheBudget() {
    const std::tm asOf = SheetSerde::todayWallClock();
    BalanceSheet sheet;
    CHECK(sheet.setLine("BG;b1;GROCERIES;100"));
    sheet.setBudgetLatch("b1", "2026-01", 100);

    SECTION("budget: saved again unchanged it stays notified, a new limit or category notifies again");
    CHECK(sheet.setLine("BG;b1;GROCERIES;100"));
    CHECK(sheet.budgetLatch("b1", "2026-01") == 100);
    CHECK(sheet.setLine("BG;b1;GROCERIES;300"));
    CHECK(sheet.budgetLatch("b1", "2026-01") == 0);
    sheet.setBudgetLatch("b1", "2026-01", 80);
    CHECK(sheet.setLine("BG;b1;DINING;300"));
    CHECK(sheet.budgetLatch("b1", "2026-01") == 0);

    SECTION("budget: deleted, nothing of it stays in the sheet");
    sheet.setBudgetLatch("b1", "2026-01", 80);
    CHECK(sheet.deleteEntry("BGb1"));
    CHECK(sheet.serialize(asOf, false).empty());
}

void testTextsStartingWithTheSeparator() {
    SECTION("sheet: a text that starts with ';' never moves into the field before it");
    const auto fields = SheetSerde::splitLine("L;id1;" + SheetSerde::escapeField(";ab;c") + ";5");
    CHECK(fields == (std::vector<std::string>{"L", "id1", "ab;c", "5"}));
    CHECK(SheetSerde::splitLine("a;" + SheetSerde::escapeField(";;") + ";b").size() == 3);

    SECTION("sheet: a fund split's keys survive save + load");
    BalanceSheet sheet;
    CHECK(sheet.setLine("FS;f1;IE00B4L5Y983;REGION;a;;b=10|c=20"));
    BalanceSheet loaded;
    CHECK(loaded.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(loaded.listLines("FS", SheetSerde::todayWallClock()) == sheet.listLines("FS", SheetSerde::todayWallClock()));

    SECTION("sheet: an amount keeps every digit the user typed");
    for (const char *typed: {"1234567.12345678", "123456789.12", "12345678901.5", "0.1", "33.33"})
        CHECK(SheetSerde::formatEntry(std::strtod(typed, nullptr)) == typed);
}

void testCutStoreIsUnreadable() {
    SECTION("load: a save file cut at any byte is unreadable, never a store with rows missing");
    const std::string dir = freshDir("cut");
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    tm->setBalanceSheetText(kNote);
    CHECK(tm->saveData(dir));
    auto readablePrefixes = [&](const std::string &name, const std::function<int(const std::string &)> &read) {
        std::ifstream in(dir + name, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        int readable = 0;
        for (size_t size = 0; size < bytes.size(); ++size) {
            std::ofstream(dir + "part", std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(size));
            if (read(dir + "part") != 0) ++readable;
        }
        CHECK(read(dir + name) == BinaryUtil::kVersionCurrent);
        return readable;
    };
    CHECK(readablePrefixes("wallets", [](const std::string &path) {
              std::vector<WalletStruct> out;
              return BinaryUtil::readWalletStore(path, out);
          }) == 0);
    CHECK(readablePrefixes("state", [](const std::string &path) {
              TransactionManagerState out;
              return BinaryUtil::readStateFile(path, out);
          }) == 0);
}

void testTaxOptionKeepsManualRows() {
    const std::string dir = freshDir("options");
    DataHolder &holder = DataHolder::getInstance();
    holder.resetForTests();
    CHECK(initWithData({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")},
                       static_cast<int>(Mode::CDC), "tests.log", 0));
    CHECK(holder.sheetSet(kNote));
    auto manualId = [&] {
        for (const auto &tx: holder.getTransactionManager()->getTransactions())
            if (tx.getTransactionHash().rfind("manual:", 0) == 0) return tx.getTransactionId();
        return -1;
    };
    SECTION("sheet: a tax option or tax price removed leaves the manual rows alone");
    const int id = manualId();
    CHECK(id >= 0);
    CHECK(holder.sheetSet("TO;o2022;2022"));
    CHECK(holder.sheetDelete("TOo2022"));
    CHECK(manualId() == id);
    CHECK(holder.sheetDelete("Tt1"));
    CHECK(manualId() == -1);

    SECTION("load: a loaded core counts as initialized, a second init keeps it");
    CHECK(holder.saveData(dir));
    holder.resetForTests();
    CHECK(init("tests.log", dir));
    CHECK(holder.isInitialized());
    CHECK(init("tests.log", ""));
    CHECK(holder.getTransactionManager()->getTransactions().size() == 1);
    holder.resetForTests();
}

void testUtcSecondsAreTheLibrarys() {
    SECTION("time: UTC seconds and parts, there and back, parts out of range carry over");
    auto parts = [](int y, int mo, int d, int h, int mi, int s) {
        std::tm t{};
        t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi; t.tm_sec = s;
        return t;
    };
    CHECK(DateUtil::utcSeconds(parts(1970, 1, 1, 0, 0, 0)) == 0);
    CHECK(DateUtil::utcSeconds(parts(2024, 2, 29, 12, 30, 5)) == 1709209805);
    CHECK(DateUtil::utcSeconds(parts(2024, 14, 1, 0, 0, 0)) == DateUtil::utcSeconds(parts(2025, 2, 1, 0, 0, 0)));
    CHECK(DateUtil::utcSeconds(parts(2024, 3, 0, 0, 0, 0)) == DateUtil::utcSeconds(parts(2024, 2, 29, 0, 0, 0)));
    CHECK(DateUtil::utcSeconds(parts(2024, 1, 1, -1, 0, 0)) == DateUtil::utcSeconds(parts(2023, 12, 31, 23, 0, 0)));
    const std::tm before = DateUtil::utcFromSeconds(-1);
    CHECK(before.tm_year == 69 && before.tm_mon == 11 && before.tm_mday == 31 && before.tm_sec == 59 && before.tm_wday == 3 && before.tm_yday == 364);
    bool same = true;
    unsigned long long seed = 7;
    for (int i = 0; i < 20000; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        const long long at = static_cast<long long>(seed >> 31) - 4000000000LL;   // about 1843 .. 2115
        const std::tm utc = DateUtil::utcFromSeconds(at);
        same = same && DateUtil::utcSeconds(utc) == at;
#ifndef _WIN32
        const auto t = static_cast<time_t>(at);
        std::tm lib{};
        gmtime_r(&t, &lib);
        same = same && lib.tm_year == utc.tm_year && lib.tm_mon == utc.tm_mon && lib.tm_mday == utc.tm_mday && lib.tm_hour == utc.tm_hour &&
               lib.tm_min == utc.tm_min && lib.tm_sec == utc.tm_sec && lib.tm_wday == utc.tm_wday && lib.tm_yday == utc.tm_yday;
        std::tm odd = utc;
        odd.tm_mon += static_cast<int>(seed % 40) - 20;
        odd.tm_mday += static_cast<int>(seed % 90) - 45;
        std::tm copy = odd;
        same = same && static_cast<long long>(timegm(&copy)) == DateUtil::utcSeconds(odd);
#endif
    }
    CHECK(same);
}

void testFolderWithAnUmlaut() {
    SECTION("save: a folder with an umlaut and a space is written, replaced and read");
    const std::string dir = freshDir("umlaut") + "Bücher für mich/save/";
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    CHECK(tm->saveData(dir));
    tm->setBalanceSheetText(kNote);
    CHECK(tm->saveData(dir));
    CHECK(std::filesystem::exists(FileUtil::pathOf(dir) / "state"));
    TransactionManager loaded;
    CHECK(loaded.checkSavedData(dir));
    CHECK(loaded.loadData(dir));
    CHECK(loaded.getTransactions().size() == 1);
    CHECK(loaded.getBalanceSheetText().find("mine") != std::string::npos);
}

#ifdef _WIN32
void testHeldFileLeavesTheOldSave() {
    SECTION("save: a file another program holds leaves all three old ones");
    const std::string dir = freshDir("held");
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    CHECK(tm->saveData(dir));
    auto bytes = [&](const char *name) {
        std::ifstream f(FileUtil::pathOf(dir + name), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    for (const char *held: {"wallets", "cardWallets", "state"}) {
        const std::string wallets = bytes("wallets"), cards = bytes("cardWallets"), state = bytes("state");
        const HANDLE file = ::CreateFileW(FileUtil::pathOf(dir + held).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(file != INVALID_HANDLE_VALUE);
        tm->setBalanceSheetText(std::string(kNote) + held);
        CHECK(!tm->saveData(dir));
        CHECK(bytes("wallets") == wallets && bytes("cardWallets") == cards && bytes("state") == state);
        CHECK(!std::filesystem::exists(FileUtil::pathOf(dir + held + ".tmp")));
        ::CloseHandle(file);
        CHECK(tm->saveData(dir));
        CHECK(bytes("state") != state);
    }
}
#endif

//! A state file nobody may read for now (on Windows another program's lock) is no missing one.
void testUnopenableStateIsKept() {
#ifndef _WIN32
    SECTION("load: a state file that is there but cannot be opened is never saved over");
    const std::string dir = freshDir("unopenable");
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    tm->setBalanceSheetText(kNote);
    CHECK(tm->saveData(dir));
    const auto size = std::filesystem::file_size(dir + "state");
    std::filesystem::permissions(dir + "state", std::filesystem::perms::none);
    if (std::ifstream(dir + "state").good()) return;   // root reads everything
    TransactionManager loaded;
    CHECK(loaded.checkSavedData(dir));
    CHECK(!loaded.loadData(dir));
    std::filesystem::permissions(dir + (std::filesystem::exists(dir + "state") ? "state" : "state.damaged"),
                                 std::filesystem::perms::owner_all);
    CHECK(loaded.saveData(dir));
    CHECK(std::filesystem::exists(dir + "state.damaged") && std::filesystem::file_size(dir + "state.damaged") == size);

    SECTION("load: ... nor after an import put another model in its place");
    for (const bool wiped: {false, true}) {
        namespace fs = std::filesystem;
        const std::string home = freshDir("unopenable_import"), store = home + "save/";
        const std::vector<std::string> file{CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")};
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData(file, 0, "tests.log", 0));
        CHECK(sheetSet("G;g1;House;500000;-;ASSETS"));
        CHECK(save(store));
        const auto stored = fs::file_size(store + "state");
        DataHolder::getInstance().resetForTests();
        init("tests.log", "");
        // For the length of the load it can be neither read, copied nor renamed.
        fs::permissions(store + "state", fs::perms::none);
        fs::permissions(store, fs::perms::owner_read | fs::perms::owner_exec);
        loadData(store);
        fs::permissions(store, fs::perms::owner_all);
        fs::permissions(store + "state", fs::perms::owner_all);
        CHECK(sheetList("G").empty());
        // A file that is gone by then (a wipe) is nothing to wait for.
        if (wiped) fs::remove(store + "state");
        CHECK(initWithData(file, 0, "tests.log", 0));
        CHECK(save(store));
        if (wiped) CHECK(fs::exists(store + "state") && !fs::exists(store + "state.damaged"));
        else CHECK(fs::exists(store + "state.damaged") && fs::file_size(store + "state.damaged") == stored);
        DataHolder::getInstance().resetForTests();
    }
#endif
}

void testDamagedDateIsUnreadable() {
    SECTION("load: a record with a date no calendar has makes the store unreadable");
    const std::string dir = freshDir("date");
    auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    CHECK(tm->saveData(dir));
    std::string bytes;
    {
        std::ifstream in(dir + "wallets", std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), {});
    }
    const std::string stored("\xE8\x07\x00\x00\x01\x01\x0A", 7);   // 2024, January, the 1st, 10 h
    const size_t at = bytes.find(stored);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    for (const std::string &bad: {std::string("\x00\x00\x00\x80\x01\x01\x0A", 7), std::string("\xE8\x07\x00\x00\xFF\x01\x0A", 7)}) {
        std::string patched = bytes;
        patched.replace(at, bad.size(), bad);
        std::ofstream(dir + "wallets", std::ios::binary | std::ios::trunc) << patched;
        TransactionManager loaded;
        CHECK(!loaded.loadData(dir));
    }

    SECTION("save: a date the load would refuse is refused before it replaces a good save");
    CHECK(tm->saveData(dir));
    const auto goodSave = std::filesystem::file_size(dir + "wallets");
    BaseTransaction good = tm->getTransactions().front();
    TransactionStruct odd = good.getTransactionStruct();
    odd.transactionDate.tm_mon = 12;
    BaseTransaction row;
    row.fromTransactionStruct(odd);
    std::vector<BaseTransaction> rows{good, row};
    TransactionManager bad;
    bad.setTransactions(rows, Mode::CDC);
    bad.processTransactions();
    CHECK(!bad.saveData(dir));
    CHECK(std::filesystem::file_size(dir + "wallets") == goodSave);
    TransactionManager still;
    CHECK(still.loadData(dir));
    CHECK(still.getTransactions().size() == 1);
}

void testOldTextWithoutItsEnd() {
    SECTION("legacy v2: a text that fills its field to the last byte ends there");
    auto w = std::make_unique<BinaryUtil::V2::Wallet>();
    std::memset(w->currencyType, 'A', sizeof w->currencyType);
    std::memset(w->notes, 'N', sizeof w->notes);
    CHECK(BinaryUtil::V2::convertWallet(*w).currencyType == std::string(BinaryUtil::V2::kMaxString, 'A'));
    CHECK(BinaryUtil::V2::convertWallet(*w).notes == std::string(BinaryUtil::V2::kMaxString, 'N'));
}

void testNamelessCardPaymentRestores() {
    SECTION("own export: a card payment without a description comes back");
    const std::string header = "Timestamp (UTC),Transaction Description,Currency,Amount,To Currency,To Amount,"
                               "Native Currency,Native Amount,Native Amount (in USD),Transaction Kind,Transaction Hash";
    TransactionParser parser(std::vector<std::string>{header, "2024-01-01 10:00:00,Shop,EUR,-20,,,EUR,-20,-22,,",
                                                      "2024-01-02 10:00:00,,EUR,-30,,,EUR,-30,-33,,"});
    parser.parseFromCsv(Mode::Card);
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::Card);
    tm.processTransactions();
    CHECK(tm.getCardTransactions().size() == 2);
    const std::string file = CsvExport::buildCsvFile(tm, BalanceSheet(), SheetSerde::todayWallClock());
    // As written now, and as earlier builds wrote it: an empty column.
    std::string old = file;
    const size_t marker = old.find(";-;card;");
    CHECK(marker != std::string::npos);
    if (marker != std::string::npos) old.replace(marker, 8, ";;card;");
    for (const std::string &text: {file, old}) {
        TransactionManager restored;
        std::string sheet;
        restored.restoreOwnExport(linesOf(text), sheet);
        CHECK(restored.getFailedLines() == 0);
        CHECK(restored.getCardTransactions().size() == 2);
        double spent = 0.0;
        for (const auto &tx: restored.getCardTransactions()) spent += static_cast<double>(tx.getAmount());
        CHECK_NEAR(spent, -50.0, 1e-9);
        CHECK(CsvExport::buildCsvFile(restored, BalanceSheet(), SheetSerde::todayWallClock()).substr(0, 400) == file.substr(0, 400));
    }

    SECTION("crypto.com: a row without a timestamp is a failed line, not a booking of the year 1900");
    TransactionParser undated(std::vector<std::string>{CDC_HEADER, cdcLine("", "BTC", "1", "100", "crypto_purchase"),
                                                       cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
    undated.parseFromCsv(Mode::CDC);
    CHECK(undated.getTransactions().size() == 1);
    BaseTransaction card;
    checkThrows([&] { card.parseCard(",Shop,EUR,-20,,,EUR,-20,-22,,"); });
}

//! Two devices edit the same entries: each names when, and reads the other's save.
void testEntriesNameWhenTheyChanged() {
    SECTION("sheet: an edit has its time, the same line again is none, another device's keeps its own");
    const std::string dir = freshDir("changed");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")}, 0, "tests.log", 0));
    const auto timeOf = [](const std::string &key) {
        for (const auto &l: coreQuery("SHEETOF")) if (l.rfind("CT;" + key + ";", 0) == 0) return std::stoll(l.substr(l.rfind(';') + 1));
        return 0LL;
    };
    CHECK(sheetSet("G;g1;House;500;-;ASSETS"));
    CHECK(timeOf("G;g1") > 1700000000000LL);
    CHECK(coreQuery("SHEETPUT;1234;G;g1;Bigger house;900;-;ASSETS") == std::vector<std::string>{"1"});
    CHECK(timeOf("G;g1") == 1234);
    CHECK(sheetSet("G;g1;Bigger house;900;-;ASSETS"));
    CHECK(timeOf("G;g1") == 1234);
    CHECK(coreQuery("SHEETPUT;0;L;l1;Home;150000;3.5;2019-02-01;-;-") == std::vector<std::string>{"1"});
    CHECK(timeOf("L;l1") == 0);
    CHECK(coreQuery("SHEETPUT;77;FI;4;-;-;7.1;15;-;-;2;-;-;-;-") == std::vector<std::string>{"1"});
    CHECK(timeOf("FI;-") == 77);
    CHECK(coreQuery("SHEETPUT;5;G;g2;broken") == std::vector<std::string>{"0"});
    CHECK(!sheetSet("CT;G;g1;5"));

    SECTION("sheet: an entry about a merchant names the key the core matches it by");
    const auto keyOf = [](const std::string &entry) {
        for (const auto &l: coreQuery("SHEETOF")) if (l.rfind("MK;" + entry + ";", 0) == 0) return l.substr(entry.size() + 4);
        return std::string("-");
    };
    CHECK(sheetSet("CM;c1;Amazon.de;SHOPPING") && sheetSet("MA;m1;Billa Plus;Billa Shop"));
    CHECK(keyOf("CM;c1") == Spending::merchantKey("Amazon"));
    CHECK(keyOf("MA;m1") == Spending::merchantKey("Billa Plus") + ";" + Spending::merchantKey("Billa Shop"));
    CHECK(keyOf("G;g1") == "-");
    CHECK(exportCsv().find("MK;") == std::string::npos);
    CHECK(sheetDelete("CMc1") && sheetDelete("MAm1"));
    CHECK(exportCsv().find("CT;") == std::string::npos);

    SECTION("sheet: the entries of a save are read without loading it, the times too");
    // The day's sheet value ("SV") is noted by reads of the net worth and by saves.
    const auto entries = [](const std::string &query) {
        auto lines = coreQuery(query);
        std::erase_if(lines, [](const std::string &l) { return l.rfind("SV;", 0) == 0; });
        return lines;
    };
    const auto live = entries("SHEETOF");
    CHECK(live.size() == 5);
    CHECK(save(dir));
    // A deletion saves into the same folder at once.
    std::filesystem::copy_file(dir + "state", dir + "copied");
    CHECK(sheetDelete("Gg1"));
    CHECK(timeOf("G;g1") == 0);
    CHECK(entries("SHEETOF;" + dir + "copied") == live);
    CHECK(coreQuery("SHEETOF;" + dir + "nothing") == std::vector<std::string>{"UNREADABLE"});
    CHECK(sheetList("G").empty());
    BalanceSheet broken;
    CHECK(broken.parse("CT;G;g1\nCT;G;g1;x\nCT;G;g1;-5\nCT;;;5") == 4);

    SECTION("sheet: what is not wanted here is noted, saved, cleared with the rest and in no export");
    const auto noted = [](const std::string &query) {
        std::vector<std::string> out;
        for (const auto &l: coreQuery(query)) if (l.rfind("NW;", 0) == 0) out.push_back(l);
        return out;
    };
    const std::vector<std::string> one{"1"}, none{"0"};
    CHECK(coreQuery("SHEETNOT;1234;G;ab12") == one && coreQuery("SHEETNOT;5;CM;cd34") == one);
    CHECK(coreQuery("SHEETNOT;2000;G;ab12") == one);
    // An older note does not take the place of a later one.
    CHECK(coreQuery("SHEETNOT;7;G;ab12") == one);
    CHECK((noted("SHEETOF") == std::vector<std::string>{"NW;CM;cd34;5", "NW;G;ab12;2000"}));
    for (const char *bad: {"SHEETNOT;0;G;ab12", "SHEETNOT;-1;G;ab12", "SHEETNOT;x;G;ab12", "SHEETNOT;5;G;", "SHEETNOT;5;;ab", "SHEETNOT;5;G;a;b", "SHEETNOT;5;G;a\nb", "SHEETNOT;5"})
        CHECK(coreQuery(bad) == none);
    CHECK(!sheetSet("NW;G;ab12;5"));
    CHECK(exportCsv().find("NW;") == std::string::npos);
    CHECK(save(dir));
    CHECK(noted("SHEETOF;" + dir + "state").size() == 2);
    CHECK(broken.parse("NW;G;ab12\nNW;G;ab12;x\nNW;;ab12;5\nNW;G;;5") == 4);
    sheetClear();
    CHECK(noted("SHEETOF").empty());
    clearAll();
    sheetClear();
}

// Three files are one save. A rename that failed in between, or a backup that
// brought one of them back, leaves files of two saves side by side.
void testFilesOfTwoSavesAreNoSave() {
    SECTION("save: files of two saves are an inconsistent store, the entries stay");
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_two_saves").string() + "/";
    const std::string first = dir + "first/", second = dir + "second/", mixed = dir + "mixed/";
    const std::vector<std::string> names{"wallets", "cardWallets", "state"};
    std::filesystem::remove_all(dir);
    const auto fill = [&](const std::filesystem::path &from) {
        std::filesystem::remove_all(mixed);
        std::filesystem::create_directories(mixed);
        for (const auto &name: names) std::filesystem::copy_file(from / name, mixed + name);
    };
    std::vector<std::string> data{blockPitHeader(), bpLine("01.01.2026 10:00:00", "Kraken", "Deposit", "", "", "ETH", "1")};
    auto older = buildTmFromBlockPitLines(data);
    older->setBalanceSheetText("A;a1;Old house;REAL_ESTATE;1;2025-06-15T14:05:09;-");
    CHECK(older->saveData(first));
    data.push_back(bpLine("02.01.2026 10:00:00", "Kraken", "Deposit", "", "", "ETH", "2"));
    auto newer = buildTmFromBlockPitLines(data);
    newer->setBalanceSheetText("A;a1;House;REAL_ESTATE;2;2025-06-15T14:05:09;-");
    CHECK(newer->saveData(second));
    for (const auto &stale: names) {
        fill(second);
        std::filesystem::copy_file(first + stale, mixed + stale, std::filesystem::copy_options::overwrite_existing);
        TransactionManager tm;
        CHECK(!tm.loadData(mixed));
        CHECK(tm.getTransactions().empty());
        CHECK(tm.getBalanceSheetText() == (stale == "state" ? older : newer)->getBalanceSheetText());
        // The next save is whole again.
        CHECK(newer->saveData(mixed));
        CHECK(tm.loadData(mixed));
        CHECK(tm.getTransactions().size() == 2);
    }

    SECTION("save: an upgrade cut off between the files is one of them");
    const auto v9 = std::filesystem::path(NF_TX_CORE_TEST_DATA_DIR) / "save_v9";
    for (const auto &stale: names) {
        fill(second);
        std::filesystem::copy_file(v9 / stale, mixed + stale, std::filesystem::copy_options::overwrite_existing);
        TransactionManager tm;
        CHECK(!tm.loadData(mixed));
    }

    SECTION("save: a whole v9 save has no number and loads");
    fill(v9);
    TransactionManager old;
    CHECK(old.loadData(mixed));
    CHECK(old.getTransactions().size() == 2);
    CHECK(old.getBalanceSheetText() == newer->getBalanceSheetText());
    CHECK(old.saveData(mixed));
    TransactionManagerState state;
    CHECK(BinaryUtil::readStateFile(mixed + "state", state) == BinaryUtil::kVersionCurrent);
    CHECK(old.loadData(mixed));

    SECTION("save: two saves in one moment have two numbers");
    CHECK(newer->saveData(first));
    CHECK(newer->saveData(second));
    std::filesystem::copy_file(first + "wallets", second + "wallets", std::filesystem::copy_options::overwrite_existing);
    CHECK(!old.loadData(second));
    std::filesystem::remove_all(dir);
}

void testUnknownSheetKindSurvives() {
    SECTION("sheet: a line of a kind only a later build knows is kept and written back");
    BalanceSheet sheet;
    CHECK(sheet.parse("ZZ;1;x\nL;broken") == 1);   // a known kind with a broken line stays refused
    const std::string text = sheet.serialize(SheetSerde::todayWallClock());
    CHECK(text.find("ZZ;1;x") != std::string::npos);
    BalanceSheet again;
    CHECK(again.parse(text) == 0);
    CHECK(again.serialize(SheetSerde::todayWallClock()) == text);
    CHECK(again.parse("") == 0);
    CHECK(again.serialize(SheetSerde::todayWallClock()).empty());
    CHECK(sheet.parse("no kind at all\n;x\nlower;1") == 3);
}

} // namespace

void testSafety() {
    testUtcSecondsAreTheLibrarys();
    testFolderWithAnUmlaut();
#ifdef _WIN32
    testHeldFileLeavesTheOldSave();
#endif
    testBudgetLatchFollowsTheBudget();
    testTextsStartingWithTheSeparator();
    testCutStoreIsUnreadable();
    testTaxOptionKeepsManualRows();
    testKeepNothing();
    testConsoleCanBeSilent();
    testLogStaysSmall();
    testAlertsWithoutPrice();
    testNegativeBalanceHasAPrice();
    testDamagedSaveKeepsSheet();
    testUnopenableStateIsKept();
    testDamagedDateIsUnreadable();
    testOldTextWithoutItsEnd();
    testNamelessCardPaymentRestores();
    testUnknownSheetKindSurvives();
    testFilesOfTwoSavesAreNoSave();
    testEntriesNameWhenTheyChanged();
    testTradeWithoutSides();
    testSheetTextsSurviveLoad();
    testOwnExportRestore();
    testRestoredWalletsWithoutRows();
    testCardPaymentNextToBank();
}

//! Apart from the others: it parses a 60000-row file several times.
void testCutParse() { testCutParseKeepsRows(); }
