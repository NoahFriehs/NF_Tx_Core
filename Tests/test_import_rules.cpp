// Rows a file states in a way that was read wrong without a word: numbers,
// dates, reversals, fees, equal rows of two accounts, exchange special cases.
#include "test_util.h"
#include "../E1kv.h"
#include "../Income.h"
#include "../MappedCsv.h"
#include "../SheetSerde.h"
#include "../Util/Date.h"
#include <array>
#include <filesystem>
#include <sstream>

using MappedCsv::Kind;

namespace {

MappedCsv::Profile coins() {
    MappedCsv::Profile p;
    p.id = "u-c";
    p.name = "Exchange";
    p.delimiter = ';';
    p.columns = {{"date", "Date"}, {"kind", "Type"}, {"asset", "Asset"}, {"quantity", "Quantity"},
                 {"amount", "Amount"}, {"fee", "Fee"}};
    p.kinds = {{"Buy", Kind::Buy}, {"Sell", Kind::Sell}, {"Deposit", Kind::Deposit}, {"Withdrawal", Kind::Withdrawal},
               {"Dividend", Kind::Dividend}};
    p.dateFormat = "auto";
    p.target = MappedCsv::Target::Crypto;
    p.bookCash = true;
    return p;
}

MappedCsv::Profile bank(const char *id, const char *name) {
    MappedCsv::Profile p;
    p.id = id;
    p.name = name;
    p.delimiter = ';';
    p.columns = {{"date", "Date"}, {"amount", "Amount"}, {"description", "Text"}, {"id", "Ref"}, {"fee", "Fee"}};
    p.defaultKind = Kind::Withdrawal;
    p.dateFormat = "auto";
    p.target = MappedCsv::Target::Bank;
    return p;
}

const char *const kCoinHeader = "Date;Type;Asset;Quantity;Amount;Fee";

double held(const TransactionManager &tm, const std::string &coin) {
    auto &wallets = const_cast<TransactionManager &>(tm).getWallets();
    const auto at = wallets.find(coin);
    return at == wallets.end() ? 0.0 : static_cast<double>(at->second.getBalance());
}

void testNumbers() {
    SECTION("mapped numbers: a thousands mark groups three digits and never follows a lone zero");
    double v = 0;
    CHECK(!MappedCsv::parseNumber("0.125", ',', v));
    CHECK(!MappedCsv::parseNumber("0,125", '.', v));
    CHECK(!MappedCsv::parseNumber("12.50", ',', v));
    CHECK(!MappedCsv::parseNumber("1.23.456", ',', v));
    CHECK(MappedCsv::parseNumber("1.234.567,89", ',', v) && std::fabs(v - 1234567.89) < 1e-6);
    CHECK(MappedCsv::parseNumber("-1,234.5", '.', v) && std::fabs(v + 1234.5) < 1e-9);
    CHECK(MappedCsv::parseNumber("$1,234.56", 0, v) && std::fabs(v - 1234.56) < 1e-9);
    CHECK(MappedCsv::parseNumber("-$5.00", '.', v) && std::fabs(v + 5.0) < 1e-9);

    TransactionManager tm;
    CHECK(tm.importMapped({kCoinHeader, "2025-01-02;Buy;BTC;0.125;1.200,50;", "2025-01-03;Buy;BTC;0.250;600,00;"}, coins()) == 2);
    CHECK_NEAR(held(tm, "BTC"), 0.375, 1e-12);

    const auto fees = MappedCsv::parse({kCoinHeader, "2025-01-02;Buy;BTC;1;1200.50;$1.50", "2025-01-02;Buy;BTC;1;10.50;1#2",
                                        "2025-01-02;Buy;BTC;1;10.50;-"}, coins());
    CHECK(fees.rows.size() == 2 && std::fabs(fees.rows[0].fee - 1.5) < 1e-12 && fees.rows[1].fee == 0.0);
    CHECK(fees.errors.size() == 1);
}

void testDates() {
    SECTION("mapped dates: one month-first date makes the whole file month-first");
    const auto us = MappedCsv::parse({kCoinHeader, "03/04/2025;Deposit;;;10.50;", "03/25/2025 14:05;Deposit;;;10.50;"}, coins());
    CHECK(us.rows.size() == 2 && us.errors.empty());
    if (us.rows.size() == 2) CHECK(us.rows[0].date.tm_mon == 2 && us.rows[0].date.tm_mday == 4 && us.rows[1].date.tm_hour == 14);
    const auto eu = MappedCsv::parse({kCoinHeader, "03/04/2025;Deposit;;;10.50;", "25/03/2025;Deposit;;;10.50;"}, coins());
    CHECK(eu.rows.size() == 2 && eu.rows[0].date.tm_mon == 3 && eu.rows[0].date.tm_mday == 3);
    const auto open = MappedCsv::parse({kCoinHeader, "03/04/2025;Deposit;;;10.50;"}, coins());
    CHECK(open.rows.size() == 1 && open.rows[0].date.tm_mon == 3);
}

void testReversal() {
    SECTION("mapped: a cancelled trade is not a second trade");
    const auto r = MappedCsv::parse({kCoinHeader, "2025-01-02;Buy;BTC;1;-100.50;", "2025-01-03;Buy cancelled;BTC;-1;100.50;",
                                     "2025-01-04;Sell;BTC;1;-90.50;", "2025-01-05;Sell;BTC;-1;90.50;",
                                     "2025-01-06;Buy;BTC;1;100.50;"}, coins());
    CHECK(r.rows.size() == 3);
    CHECK(r.errors.size() == 2 && r.errors[0].line == 3 && r.errors[1].line == 4);
}

void testFees() {
    SECTION("mapped: the fee column counts on every row that moves money");
    TransactionManager tm;
    CHECK(tm.importMapped({kCoinHeader, "2025-01-02;Deposit;;;1000.00;2.00", "2025-01-03;Withdrawal;;;-100.00;1.50",
                           "2025-01-04;Dividend;;;10.00;1.00"}, coins()) == 3);
    CHECK_NEAR(held(tm, "EUR"), 905.5, 1e-9);
    size_t gross = 0;
    for (const auto &tx: tm.getTransactions()) gross += std::fabs(static_cast<double>(tx.getAmount()) - 10.0) < 1e-9;
    CHECK(gross == 1);   // the income stays whole, the fee is its own row
    checkLedgersSurviveLoad(tm, "mapped_fees");

    TransactionManager giro;
    const std::vector<std::string> file{"Date;Amount;Text;Ref;Fee", "2025-01-02;-5.00;Abroad;R1;1.00"};
    CHECK(giro.importMapped(file, bank("u-a", "BankA")) == 1);
    CHECK_NEAR(static_cast<double>(giro.getCardWallets().at("BankA").getBalance()), -6.0, 1e-9);
    CHECK(giro.importMapped(file, bank("u-a", "BankA")) == 0);
    CHECK_NEAR(static_cast<double>(giro.getCardWallets().at("BankA").getBalance()), -6.0, 1e-9);
}

void testTwoAccounts() {
    SECTION("mapped: the same row at two banks is two rows; an overlapping statement of one is not");
    const std::vector<std::string> a{"Date;Amount;Text;Ref;Fee", "2025-01-02;-5.00;Kontogebuehr;A1;"};
    const std::vector<std::string> b{"Date;Amount;Text;Ref;Fee", "2025-01-02;-5.00;Kontogebuehr;B1;"};
    TransactionManager tm;
    CHECK(tm.importMapped(a, bank("u-a", "BankA")) == 1);
    CHECK(tm.importMapped(b, bank("u-b", "BankB")) == 1);
    CHECK(tm.getCardWallets().count("BankB") == 1);
    CHECK(tm.importMapped(a, bank("u-a", "BankA")) == 0);
    CHECK(tm.importMapped(a, bank("u-a2", "BankA")) == 0);   // the profile made again
    CHECK(tm.getCardTransactions().size() == 2);

    TransactionManager twins;
    const std::vector<std::string> two{"Date;Amount;Text;Ref;Fee", "2025-01-02;-5.00;Fee;R1;", "2025-01-02;-5.00;Fee;R2;"};
    CHECK(twins.importMapped(two, bank("u-a", "BankA")) == 2);
    CHECK(twins.importMapped(two, bank("u-a", "BankA")) == 0);
    std::set<std::string> hashes;
    for (const auto &tx: twins.getCardTransactions()) hashes.insert(tx.getTransactionHash());
    CHECK(hashes.size() == 2);
}

void testExchanges() {
    SECTION("Trade Republic: a fraction below one is no thousands group");
    for (const char *text: {"Kauf IE00BK5BQT80 Fund, Menge: 0.125", "Buy trade IE00BK5BQT80 Fund, quantity: 0,125"}) {
        TrStatement::Trade t;
        CHECK(TrStatement::parseTrade(text, t));
        CHECK_NEAR(t.quantity, 0.125, 1e-12);
    }

    SECTION("Kraken: a bonded coin is the coin; a coin with digits in its name stays");
    CHECK(getKrakenCurrencyType("DOT28.S") == "DOT");
    CHECK(getKrakenCurrencyType("SOL03.S") == "SOL");
    CHECK(getKrakenCurrencyType("C98.S") == "C98");
    CHECK(getKrakenCurrencyType("DOT28") == "DOT28");

    SECTION("Kraken: exchanging one currency for another books no money out of nothing");
    TransactionParser parser({"\"txid\",\"ordertxid\",\"pair\",\"time\",\"type\",\"ordertype\",\"price\",\"cost\",\"fee\",\"vol\",\"margin\",\"misc\",\"ledgers\"",
                              "\"T1\",\"O1\",\"ZEURZUSD\",\"2024-01-02 10:00:00\",\"buy\",\"limit\",1.08,1080.0,1.0,1000.0,0.0,\"\",\"L1\"",
                              "\"T2\",\"O2\",\"XXBTZEUR\",\"2024-01-03 10:00:00\",\"buy\",\"limit\",40000.0,1000.0,0.0,0.025,0.0,\"\",\"L2\""});
    parser.parseFromCsv(Mode::Kraken);
    CHECK(parser.getTransactions().size() == 1 && parser.getFailedLines() == 0);

    SECTION("BlockPit: a fee in a third currency leaves that currency only");
    auto tm = buildTmFromBlockPitLines({blockPitHeader(),
                                        bpLine("01.01.2024 10:00:00", "Kraken", "Deposit", "", "", "USD", "50"),
                                        bpLine("02.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "BTC", "0.01", "USD", "5")});
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("BTC").getMoneySpent()), 100.0, 1e-9);
    CHECK_NEAR(held(*tm, "USD"), 45.0, 1e-9);
}

void testLooseCells() {
    const auto timeOf = [](const std::string &cell) -> std::string {
        const auto r = MappedCsv::parse({kCoinHeader, cell + ";Deposit;;;10.50;"}, coins());
        if (r.rows.size() != 1) return "error";
        char buf[32];
        std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &r.rows[0].date);
        return buf;
    };
    SECTION("mapped dates: the time survives a comma, a T without seconds and AM / PM");
    CHECK(timeOf("01/02/2025 11:30 PM") == "2025-02-01 23:30:00");
    CHECK(timeOf("01/02/2025 12:05:09 am") == "2025-02-01 00:05:09");
    // Some exports count the hour after midnight as 0.
    CHECK(timeOf("01/02/2025 00:30 AM") == "2025-02-01 00:30:00");
    CHECK(timeOf("01/02/2025 13:30 AM") == "error");
    CHECK(timeOf("02.01.2025, 14:30") == "2025-01-02 14:30:00");
    CHECK(timeOf("2025-01-02T10:30Z") == "2025-01-02 10:30:00");
    CHECK(timeOf("2025-01-02T10:30:05.123Z") == "2025-01-02 10:30:05");
    CHECK(timeOf("2025-01-02 10:30:05+02:00") == "2025-01-02 10:30:05");
    CHECK(timeOf("02.01.2025") == "2025-01-02 00:00:00");
    CHECK(timeOf("02.01.2025 Valuta") == "2025-01-02 00:00:00");
    const auto us = MappedCsv::parse({kCoinHeader, "03/25/2025, 2:05 PM;Deposit;;;10.50;"}, coins());
    CHECK(us.rows.size() == 1 && us.rows[0].date.tm_mon == 2 && us.rows[0].date.tm_hour == 14);

    SECTION("mapped numbers: the digits of a unit are no digits of the number");
    double v = 0;
    CHECK(MappedCsv::parseNumber("100 1INCH", 0, v) && v == 100);
    CHECK(MappedCsv::parseNumber("5 C98", 0, v) && v == 5);
    CHECK(MappedCsv::parseNumber("7.5 LUNA2", '.', v) && v == 7.5);
    CHECK(!MappedCsv::parseNumber("100 USD 5", 0, v));
    CHECK(MappedCsv::parseNumber("1 234,56 EUR", ',', v) && std::fabs(v - 1234.56) < 1e-9);
    CHECK(MappedCsv::parseNumber("EUR 1 234 567", ',', v) && v == 1234567);
    CHECK(MappedCsv::parseNumber("1.5e-7 BTC", '.', v) && std::fabs(v - 1.5e-7) < 1e-15);
    CHECK(MappedCsv::parseNumber("1234EUR", '.', v) && v == 1234);

    SECTION("mapped cells: a currency sign is its currency");
    MappedCsv::Profile signs = coins();
    signs.columns["currency"] = "Cur";
    const auto cur = MappedCsv::parse({std::string(kCoinHeader) + ";Cur", "2025-01-02;Deposit;;;10;;€", "2025-01-02;Deposit;;;10;;$",
                                       "2025-01-02;Deposit;;;10;;£", "2025-01-02;Deposit;;;10;;chf"}, signs);
    CHECK(cur.rows.size() == 4);
    if (cur.rows.size() == 4)
        CHECK(cur.rows[0].currency == "EUR" && cur.rows[1].currency == "USD" && cur.rows[2].currency == "GBP" && cur.rows[3].currency == "CHF");

    SECTION("mapped cells: in a money file a currency is three letters, Euro is EUR, anything else a failed row");
    for (const auto target: {MappedCsv::Target::Bank, MappedCsv::Target::Card, MappedCsv::Target::Securities}) {
        MappedCsv::Profile money = signs;
        money.target = target;
        const auto r = MappedCsv::parse({std::string(kCoinHeader) + ";Cur", "2025-01-02;Deposit;;;10;;Euro", "2025-01-02;Deposit;;;10;;123",
                                         "2025-01-02;Deposit;;;10;;usd", "2025-01-02;Deposit;;;10;;USDT", "2025-01-02;Deposit;;;10;;12.50",
                                         "2025-01-02;Deposit;;;10;;", "2025-01-02;Deposit;;;10;;$"}, money);
        CHECK(r.rows.size() == 4);
        if (r.rows.size() == 4)
            CHECK(r.rows[0].currency == "EUR" && r.rows[1].currency == "USD" && r.rows[2].currency == money.currency && r.rows[3].currency == "USD");
        CHECK(r.errors.size() == 3);
        if (r.errors.size() == 3) CHECK(r.errors[0].line == 3 && r.errors[0].reason == "currency" && r.errors[2].line == 6);
    }
    const auto coinCash = MappedCsv::parse({std::string(kCoinHeader) + ";Cur", "2025-01-02;Deposit;;;10;;USDT"}, signs);
    CHECK(coinCash.rows.size() == 1 && coinCash.errors.empty() && coinCash.rows[0].currency == "USDT");

    SECTION("mapped errors: the line number is the file's, also after a line break in quotes");
    const auto broken = MappedCsv::parse({kCoinHeader, "2025-01-02;Deposit;\"two", "lines\";;10;", "never;Deposit;;;10;"}, coins());
    CHECK(broken.errors.size() == 1 && broken.errors[0].line == 4);
}

TransactionManager &live() { return *DataHolder::getInstance().getTransactionManager(); }

void start(const std::vector<std::string> &lines, Mode mode) {
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData(lines, static_cast<int>(mode), "tests.log", 0));
}

void testBrokenBrokerRows() {
    SECTION("trade republic export: a date re-saved by a spreadsheet is one failed row, not a failed file");
    auto csv = loadFixture("tr_transactions.csv");
    const size_t at = csv.at(1).find("\"2025-04-03\"");
    CHECK(at != std::string::npos);
    csv[1].replace(at, 12, "\"03.04.2025\"");
    TransactionManager tm;
    size_t booked = 0;
    try {
        booked = tm.importTradeRepublic(csv);
    } catch (const std::exception &) {
    }
    CHECK(booked == 16);
    CHECK(tm.getFailedLines() == 1);

    SECTION("import: a day or time no calendar has is a failed row, in every reader of a file");
    for (const char *when: {"2024-02-30 10:00:00", "2023-02-29 10:00:00", "2024-04-31 10:00:00", "2024-00-10 10:00:00", "2024-01-00 10:00:00"}) {
        checkThrows([&] { (void) TimestampConverter::stringToTmOrThrow(when); });
        checkThrows([&] { (void) TimestampConverter::stringToTmCurve(when); });
        checkThrows([&] { (void) TimestampConverter::stringToTmCurve(std::string(when).substr(0, 10)); });
    }
    checkThrows([&] { (void) TimestampConverter::stringToTmBlockPit("30.02.2024 10:00:00"); });
    CHECK(TimestampConverter::stringToTmOrThrow("2024-02-29 23:59:59").tm_mday == 29);
    CHECK(TimestampConverter::stringToTmBlockPit("29.02.2024 00:00:00").tm_mday == 29);
    CHECK(TimestampConverter::stringToTmCurve("2024-12-31").tm_mon == 11);
    // A row stored by an earlier build still loads.
    CHECK(TimestampConverter::stringToTm("2024-02-30 10:00:00").tm_mday == 30);
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "0.1", "100", "crypto_purchase"),
           cdcLine("2024-02-31 10:00:00", "BTC", "0.2", "200", "crypto_purchase")}, Mode::CDC);
    CHECK(live().getTransactions().size() == 1);
    CHECK(live().getFailedLines() == 1);

    SECTION("flatex: a bank file that only mentions both words is no trade note");
    const std::vector<std::string> bankFile{"Datum;Text;Betrag", "02.01.2025;Überweisung flatexDEGIRO Bank;-100,00",
                                            "03.01.2025;Gebühr Wertpapierabrechnung;-1,00"};
    CHECK(TransactionParser::detectMode(bankFile) != static_cast<int>(Mode::Flatex));
}

void testAppendAfterLoad() {
    SECTION("load: a file imported again after a restart is still known");
    const std::vector<std::string> data{CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "0.1", "100", "crypto_purchase"),
                                        cdcLine("2024-01-02 10:00:00", "BTC", "-0.05", "60", "crypto_viban_exchange")};
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_append").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto tm = buildTmFromCdcLines(data);
    CHECK(tm->saveData(dir));
    TransactionManager loaded;
    CHECK(loaded.loadData(dir));
    TransactionParser again(data);
    again.parseFromCsv(Mode::CDC);
    CHECK(loaded.appendTransactions(again.getTransactions(), Mode::CDC) == 0);
    CHECK_NEAR(held(loaded, "BTC"), 0.05, 1e-12);

    SECTION("load: a coin sale stands under its coin, before and after a restart");
    for (TransactionManager *each: {tm.get(), &loaded}) {
        const int coin = each->getWallets().at("BTC").getWalletId();
        for (const auto &tx: each->getTransactions()) CHECK(tx.getWalletId() == coin);
    }
    std::filesystem::remove_all(dir);
}

void testCardWalletNames() {
    SECTION("card: a profile never takes the name another card wallet shows");
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "EUR", "-5", "-5", "", "SPAR Wien 1010"),
           cdcLine("2024-01-02 10:00:00", "EUR", "-5", "-5", "", "SPAR Wien 1020")}, Mode::Card);
    std::string shown;
    for (auto &[key, wallet]: live().getCardWallets())
        if (key != wallet.getCurrencyType()) shown = wallet.getCurrencyType();
    MappedCsv::Profile p = bank("u-b", "Girokonto");
    CHECK(live().importMapped({"Date;Amount;Text;Ref;Fee", "2025-01-02;-10,00;Miete;r1;"}, p) == 1);
    if (!shown.empty()) CHECK(!live().renameCardWallet("Girokonto", shown));
    CHECK(!shown.empty());
    DataHolder::getInstance().resetForTests();
}

void testMappedForeignRate() {
    SECTION("mapped: a buy booked without a rate is in EUR once the file is read again with one, cash account or not");
    for (const bool cash: {true, false}) {
        MappedCsv::Profile p = coins();
        p.columns["currency"] = "Cur";
        p.bookCash = cash;
        const std::vector<std::string> file{std::string(kCoinHeader) + ";Cur", "2025-01-02;Buy;BTC;1;1000;;USD"};
        TransactionManager tm;
        CHECK(tm.importMapped(file, p) == 1);
        TransactionParser::setFxRates({"USD;2025-01-02;0.5"});
        tm.importMapped(file, p);
        TransactionParser::setFxRates({});
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("BTC").getMoneySpent()), 500.0, 1e-9);
        CHECK_NEAR(held(tm, "BTC"), 1.0, 1e-12);
    }
}

void testExchangeRows() {
    SECTION("BlockPit: a fee in a third fiat is paid once");
    const auto fee = buildTmFromBlockPitLines({blockPitHeader(), bpLine("01.01.2024 10:00:00", "Kraken", "Deposit", "", "", "USD", "100"),
                                               bpLine("02.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "BTC", "0.01", "USD", "5")});
    CHECK_NEAR(held(*fee, "USD"), 95.0, 1e-9);
    CHECK_NEAR(held(*fee, "EUR"), -100.0, 1e-9);
    CHECK_NEAR(static_cast<double>(fee->getWallets().at("BTC").getMoneySpent()), 100.0, 1e-9);

    SECTION("BlockPit: a label the app does not know moves both its sides");
    const auto bridge = buildTmFromBlockPitLines({blockPitHeader(), bpLine("01.01.2024 10:00:00", "Wallet", "Deposit", "", "", "ETH", "2"),
                                                  bpLine("02.01.2024 10:00:00", "Wallet", "Bridge", "ETH", "1", "WETH", "1")});
    CHECK_NEAR(held(*bridge, "ETH"), 1.0, 1e-12);
    CHECK_NEAR(held(*bridge, "WETH"), 1.0, 1e-12);

    SECTION("Kraken: a margin trade is no coin bought, it counts as not read");
    const char *header = "\"txid\",\"ordertxid\",\"pair\",\"time\",\"type\",\"ordertype\",\"price\",\"cost\",\"fee\",\"vol\",\"margin\",\"misc\",\"ledgers\"";
    const auto trade = [](const char *id, const char *pair, const char *margin) {
        return "\"" + std::string(id) + "\",\"O1\",\"" + pair + "\",\"2024-01-02 10:00:00.0000\",\"buy\",\"limit\",20000.0,20000.0,0.0,1.0," + margin + ",\"\",\"L1\"";
    };
    TransactionParser kraken({header, trade("T1", "XXBTZEUR", "0.00000"), trade("T2", "XXBTZEUR", "4000.0")});
    kraken.parseFromCsv(Mode::Kraken);
    CHECK(kraken.getTransactions().size() == 1 && kraken.getFailedLines() == 1);

    SECTION("Kraken: a pair written with a slash");
    CHECK(splitKrakenPair("XBT/EUR") == std::make_pair(std::string("BTC"), std::string("EUR")));
    CHECK(splitKrakenPair("SOL/USDT") == std::make_pair(std::string("SOL"), std::string("USDT")));

    SECTION("card: a Crypto.com card kept in pounds is converted at the day's rate");
    const std::string pounds = "2024-01-02 10:00:00,Tesco,GBP,-10,,,GBP,-10,-12,,";
    start({CDC_HEADER, pounds}, Mode::Card);
    const auto needs = coreQuery("FXNEEDS");
    CHECK(needs.size() == 1 && needs.front() == "GBP;1");
    DataHolder::getInstance().resetForTests();
    TransactionParser::setFxRates({"GBP;2024-01-02;1.2"});
    CHECK(initWithData({CDC_HEADER, pounds}, static_cast<int>(Mode::Card), "tests.log", 0));
    CHECK(coreQuery("FXNEEDS").empty());
    const auto rows = Spending::rowsFrom(live().getCardTransactions());
    CHECK(rows.size() == 1 && std::fabs(rows[0].eur - 12.0) < 1e-9);
    DataHolder::getInstance().resetForTests();
}

void testSeriesAmounts() {
    SECTION("series: coin amounts keep their eight decimals");
    const auto small = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "0.00123449", "50", "crypto_purchase"),
                                            cdcLine("2024-01-02 10:00:00", "ETH", "0.00000031", "0", "crypto_deposit")});
    const auto days = small->getDailyWalletSeries();
    CHECK(std::find(days.begin(), days.end(), "BTC;2024-01-01;0.00123449;0.000000") != days.end());
    CHECK(std::find(days.begin(), days.end(), "ETH;2024-01-02;0.00000031;0.000000") != days.end());

    SECTION("series: a migration mostly of rewards moves only the paid part's value");
    const auto moved = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "MATIC", "1", "0", "crypto_deposit"),
                                            cdcLine("2024-01-02 10:00:00", "MATIC", "99", "0", "crypto_earn_interest_paid"),
                                            cdcLine("2024-01-03 10:00:00", "MATIC", "-100", "500", "crypto_wallet_swap_debited"),
                                            cdcLine("2024-01-03 10:00:00", "POL", "100", "500", "crypto_wallet_swap_credited")});
    const auto legs = moved->getUncostedLegs();
    CHECK(std::find(legs.begin(), legs.end(), "MATIC;2024-01-03;0.000000;-5.000000") != legs.end());
    CHECK(std::find(legs.begin(), legs.end(), "POL;2024-01-03;0.000000;5.000000") != legs.end());
}

double spentOn(const TransactionManager &tm, const std::string &coin) {
    auto &wallets = const_cast<TransactionManager &>(tm).getWallets();
    const auto at = wallets.find(coin);
    return at == wallets.end() ? 0.0 : static_cast<double>(at->second.getMoneySpent());
}

std::vector<std::string> trExport(const std::vector<std::string> &rows) {
    auto csv = loadFixture("tr_transactions.csv");
    csv.resize(1);
    csv.insert(csv.end(), rows.begin(), rows.end());
    return csv;
}

std::string trDeposit(const char *day, const char *time, const char *eur, const char *id) {
    return std::string("\"") + day + "T" + time + ".000Z\",\"" + day +
           "\",\"DEFAULT\",\"CASH\",\"CUSTOMER_INBOUND\",\"\",\"\",\"\",\"\",\"\",\"" + eur +
           "\",\"\",\"\",\"EUR\",\"\",\"\",\"\",\"in\",\"" + id + "\",\"\",\"\",\"\",\"\"";
}

std::string trTrade(const char *type, const char *cls, const char *name, const char *isin, const char *shares, const char *price,
                    const char *amount, const char *id, const char *day = "2025-06-10") {
    return std::string("\"") + day + "T09:00:00.000Z\",\"" + day + "\",\"DEFAULT\",\"TRADING\",\"" + type + "\",\"" + cls + "\",\"" + name +
           "\",\"" + isin + "\",\"" + shares + "\",\"" + price + "\",\"" + amount +
           "\",\"\",\"\",\"EUR\",\"\",\"\",\"\",\"" + name + "\",\"" + id + "\",\"\",\"\",\"\",\"\"";
}

void testTrAssetClass() {
    SECTION("trade republic: the export's asset class decides what an ISIN is, the user's word still beats it");
    const auto csv = trExport({trTrade("BUY", "STOCK", "Linde", "IE000S9YS762", "1", "300", "-300.00", "a"),
                               trTrade("BUY", "FUND", "Core DAX", "DE0005933931", "1", "100", "-100.00", "b"),
                               trTrade("BUY", "PRIVATE_FUND", "Private Equity", "LU3170240538", "1", "100", "-100.00", "c"),
                               trTrade("BUY", "SOMETHING_NEW", "Linde", "IE00BZ12WP82", "1", "300", "-300.00", "d")});
    TransactionManager tm;
    tm.importTradeRepublic(csv);
    const auto check = [](const std::vector<BaseTransaction> &rows) {
        const auto kinds = Tax::assetKinds(rows);
        CHECK(kinds.at("IE000S9YS762") == Tax::AssetKind::Share);
        CHECK(kinds.at("DE0005933931") == Tax::AssetKind::Fund);
        CHECK(kinds.at("LU3170240538") == Tax::AssetKind::Fund);
        // A class this build does not know: the ISIN and the name decide as before.
        CHECK(kinds.at("IE00BZ12WP82") == Tax::AssetKind::Fund);
        CHECK(Tax::assetKinds(rows, {{"IE000S9YS762", Tax::AssetKind::Fund}}).at("IE000S9YS762") == Tax::AssetKind::Fund);
    };
    check(tm.getTransactions());
    // It is part of the row: the app's own export carries it to a new install.
    BalanceSheet sheet;
    TransactionManager back;
    std::string section;
    CHECK(back.restoreOwnExport(TextUtil::splitRaw(CsvExport::buildCsvFile(tm, sheet, SheetSerde::todayWallClock()), '\n'), section) > 0);
    check(back.getTransactions());
}

void testTrLastExportDay() {
    SECTION("trade republic: a booking made after the export, on its last day, is not lost");
    const std::vector<std::string> statement{
            "TRADE REPUBLIC BANK GMBH, BRANCH AUSTRIA", "DATUM 01 Juni 2025 - 30 Juni 2025", "KONTOÜBERSICHT",
            "PRODUKT ANFANGSSALDO ZAHLUNGSEINGANG ZAHLUNGSAUSGANG ENDSALDO", "Cashkonto € 0,00 € 650,00 € 0,00 € 650,00",
            "UMSATZÜBERSICHT", "DATUM TYP BESCHREIBUNG ZAHLUNGSEINGANG ZAHLUNGSAUSGANG SALDO",
            "10", "Juni", "2025", "Überweisung Direct Debit Top up € 100,00 € 100,00",
            "10", "Juni", "2025", "Überweisung Direct Debit Top up € 500,00 € 600,00",
            "11", "Juni", "2025", "Überweisung Direct Debit Top up € 50,00 € 650,00",
            "BARMITTELÜBERSICHT"};
    const auto csv = trExport({trDeposit("2025-06-10", "09:00:00", "100.00", "a")});
    for (const bool exportFirst: {true, false}) {
        TransactionManager tm;
        tm.importTradeRepublic(exportFirst ? csv : statement);
        tm.importTradeRepublic(exportFirst ? statement : csv);
        CHECK_NEAR(held(tm, "EUR"), 650.0, 1e-9);
        CHECK(tm.getTransactions().size() == 3);
    }
    // An export row of that day the statement words differently: the day stays the export's.
    const auto other = trExport({trDeposit("2025-06-10", "09:00:00", "100.50", "a")});
    TransactionManager tm;
    tm.importTradeRepublic(other);
    tm.importTradeRepublic(statement);
    CHECK_NEAR(held(tm, "EUR"), 150.5, 1e-9);
}

void testBlankLines() {
    SECTION("blank lines are no failed lines, whatever the file");
    const std::vector<std::pair<const char *, Mode>> files{{"cdc_crypto.csv", Mode::CDC}, {"cdc_card.csv", Mode::Card},
                                                           {"curve_card.csv", Mode::CurveCard},
                                                           {"kraken_trades.csv", Mode::Kraken}, {"blockpit_export.csv", Mode::BlockPit}};
    for (const auto &[name, mode]: files) {
        auto lines = loadFixture(name);
        TransactionParser plain(lines);
        plain.parseFromCsv(mode);
        lines.emplace_back("");
        lines.emplace_back("  ");
        TransactionParser blank(lines);
        blank.parseFromCsv(mode);
        CHECK(blank.getFailedLines() == plain.getFailedLines());
        CHECK(blank.getTransactions().size() == plain.getTransactions().size());
    }
}

void testKrakenFiatBase() {
    SECTION("kraken: a coin bought or sold through a fiat base (EURUSDT) costs what was paid");
    const std::string head = loadFixture("kraken_trades.csv").at(0);
    const std::string in = R"("T1","O1","EURUSDT","2024-03-01 10:00:00","sell","limit",1.1,1100.0,1.0,1000.0,0.0,"x","L1")";
    const std::string out = R"("T2","O2","EURUSDT","2024-03-05 10:00:00","buy","limit",0.5495,1099.0,0.0,2000.0,0.0,"x","L2")";
    const auto book = [&](const std::vector<std::string> &rows) {
        auto tm = std::make_unique<TransactionManager>();
        TransactionParser parser(rows);
        parser.parseFromCsv(Mode::Kraken);
        CHECK(parser.getFailedLines() == 0);
        tm->setTransactions(parser.getTransactions(), Mode::Kraken);
        tm->processTransactions();
        tm->calculateWalletBalances();
        return tm;
    };
    const auto bought = book({head, in});
    CHECK_NEAR(held(*bought, "USDT"), 1099.0, 1e-9);
    CHECK_NEAR(spentOn(*bought, "USDT"), 1000.0, 1e-9);
    CHECK_NEAR(bought->getTotalMoneySpent(), 1000.0, 1e-9);
    CHECK(held(*bought, "EUR") >= 0.0);
    const auto sold = book({head, in, out});
    CHECK_NEAR(held(*sold, "USDT"), 0.0, 1e-9);
    CHECK_NEAR(sold->getTotalMoneySpent(), -1000.0, 1e-9);
    checkLedgersSurviveLoad(*sold, "kraken_fiat_base");

    SECTION("kraken: the fee of a coin sold through a fiat base is paid in the coin, on top");
    const std::string fee = R"("T3","O3","EURUSDT","2024-03-05 10:00:00","buy","limit",1.1111,1000.0,2.0,900.0,0.0,"x","L3")";
    const auto paid = book({head, in, fee});
    CHECK_NEAR(held(*paid, "USDT"), 97.0, 1e-9);
    const auto &row = paid->getTransactions().back();
    CHECK_NEAR(static_cast<double>(row.getAmount()), -1002.0, 1e-9);
    CHECK(row.getToCurrencyType() == "EUR");
    CHECK_NEAR(static_cast<double>(row.getToAmount()), 900.0, 1e-9);
    // 1002 USDT at 0.9: the fee is no deduction from the proceeds.
    bool sale = false;
    for (const auto &l: Tax::compute(paid->getTaxRows(), "")) {
        if (l.rfind("TD;2024-03-05;USDT;", 0) != 0) continue;
        const auto f = TextUtil::splitRaw(l, ';');
        CHECK_NEAR(std::strtod(f[3].c_str(), nullptr), 1002.0, 1e-6);
        CHECK_NEAR(std::strtod(f[4].c_str(), nullptr), 901.8, 0.01);
        CHECK_NEAR(std::strtod(f[5].c_str(), nullptr), 1000.0 * 1002.0 / 1099.0, 0.01);
        sale = true;
    }
    CHECK(sale);
}

void testMappedCardCurrency() {
    SECTION("mapped card: a payment in another currency counts at the day's rate");
    MappedCsv::Profile p = bank("u-usd", "Visa");
    p.target = MappedCsv::Target::Card;
    p.defaultKind = Kind::Card;
    p.columns["currency"] = "Cur";
    std::vector<std::string> lines{MappedCsv::toLine(p), "Date;Amount;Text;Ref;Fee;Cur", "2025-01-02;-100;Shop;r1;2;USD"};
    start(lines, Mode::Custom);
    CHECK((coreQuery("FXNEEDS") == std::vector<std::string>{"USD;2"}));
    DataHolder::getInstance().resetForTests();   // drops the rates too
    TransactionParser::setFxRates({"USD;2025-01-02;0.9"});
    CHECK(initWithData(lines, static_cast<int>(Mode::Custom), "tests.log", 0));
    TransactionParser::setFxRates({});
    double eur = 0;
    for (const auto &tx: live().getCardTransactions()) eur += static_cast<double>(tx.getNativeAmount());
    CHECK_NEAR(eur, -91.8, 1e-9);
    CHECK(coreQuery("FXNEEDS").empty());
    clearAll();
}

void testMappedCoinQuote() {
    SECTION("mapped: a trade priced in a coin (USDT) is a swap, not a EUR purchase");
    MappedCsv::Profile p = coins();
    p.columns["currency"] = "Cur";
    for (const bool cash: {true, false}) {
        p.bookCash = cash;
        const std::vector<std::string> lines{std::string(kCoinHeader) + ";Cur", "2025-01-02;Buy;USDT;1000;900;;EUR",
                                             "2025-01-03;Buy;BTC;0.02;999;1;USDT"};
        TransactionManager tm;
        tm.importMapped(lines, p);
        tm.calculateWalletBalances();
        CHECK_NEAR(held(tm, "BTC"), 0.02, 1e-12);
        CHECK_NEAR(held(tm, "USDT"), 0.0, 1e-9);
        CHECK_NEAR(spentOn(tm, "BTC"), 900.0, 1e-9);
        CHECK_NEAR(spentOn(tm, "USDT"), 0.0, 1e-9);
        const size_t rows = tm.getTransactions().size();
        tm.importMapped(lines, p);
        CHECK(tm.getTransactions().size() == rows);
        checkLedgersSurviveLoad(tm, "mapped_coin_quote");
        TransactionManager back;
        back.importMapped({std::string(kCoinHeader) + ";Cur", "2025-01-02;Buy;BTC;1;900;;EUR", "2025-01-03;Sell;BTC;1;1000;1;USDT"}, p);
        CHECK_NEAR(held(back, "USDT"), 999.0, 1e-9);
        CHECK_NEAR(held(back, "BTC"), 0.0, 1e-9);
        CHECK_NEAR(spentOn(back, "USDT"), 900.0, 1e-9);
    }
}

void testLostCoinsAreALoss() {
    SECTION("uncosted legs: a lost coin and a coin fee are no money taken out");
    const auto tm = buildTmFromBlockPitLines({blockPitHeader(),
            bpLine("01.02.2026 10:00:00", "Kraken", "Trade", "EUR", "1000", "BTC", "1"),
            bpLine("02.02.2026 10:00:00", "Kraken", "Lost", "BTC", "0.5", "", ""),
            bpLine("03.02.2026 10:00:00", "Kraken", "Fee", "BTC", "0.1", "", ""),
            bpLine("04.02.2026 10:00:00", "Kraken", "Withdrawal", "BTC", "0.2", "", "", "ETH", "0.01")});
    const auto legs = tm->getUncostedLegs();
    for (const auto &leg: legs) CHECK(leg.rfind("BTC;2026-02-04;", 0) == 0);
    CHECK(legs.size() == 1);
}

void testPaidInAndPayouts() {
    SECTION("the money paid in per day without the sales, and what securities paid out");
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "1000", "crypto_purchase"),
           cdcLine("2024-01-01 12:00:00", "BTC", "-1", "990", "crypto_viban_exchange"),
           cdcLine("2024-01-02 12:00:00", "ETH", "1", "50", "crypto_purchase")}, Mode::CDC);
    CHECK((coreQuery("PAIDIN;BTC") == std::vector<std::string>{"2024-01-01;1000.000000"}));
    CHECK(coreQuery("PAYOUTS").empty());
    clearAll();
    start(loadFixture("tr_transactions.csv"), Mode::TradeRepublic);
    double paid = 0;
    const auto rows = coreQuery("PAYOUTS");
    CHECK(!rows.empty());
    for (const auto &row: rows) {
        const auto f = SheetSerde::splitLine(row);
        CHECK(f.size() == 3 && f[0].size() == 10 && f[1].size() == 12);
        if (f.size() == 3) paid += std::stod(f[2]);
    }
    double gross = 0;
    for (const auto &line: coreQuery("INCOME")) {
        const auto f = SheetSerde::splitLine(line);
        if (f[0] == "IS" && f[1].size() == 12) gross += std::stod(f[3]);
    }
    CHECK_NEAR(paid, gross, 0.01);
    CHECK(paid > 0.0);
    clearAll();
}

void testBankFileAfterRestore() {
    SECTION("own export: the bank file imported again brings the account back");
    const auto lines = loadFixture("stmk_umsaetze.csv");
    start(lines, Mode::Custom);
    const auto before = coreQuery("BANK");
    std::vector<std::string> file;
    std::istringstream in(exportCsv());
    for (std::string l; std::getline(in, l);) file.push_back(l);
    start(file, Mode::OwnExport);
    CHECK(appendWithData(lines, static_cast<int>(Mode::Custom), "tests.log", 0));
    live().calculateWalletBalances();
    CHECK(coreQuery("BANK") == before);
    clearAll();
}

//! Own export of the live model, restored, then [lines] imported again.
void restoreAndImport(const std::vector<std::string> &lines, Mode mode = Mode::Custom) {
    std::vector<std::string> file;
    std::istringstream in(exportCsv());
    for (std::string l; std::getline(in, l);) file.push_back(l);
    start(file, Mode::OwnExport);
    CHECK(appendWithData(lines, static_cast<int>(mode), "tests.log", 0));
    live().calculateWalletBalances();
}

//! The live model's figures as lines, without the row ids (a restore numbers the rows anew).
std::vector<std::string> modelFigures() {
    std::vector<std::string> out;
    auto totals = [&](const char *tag, const std::map<std::string, Wallet> &wallets) {
        for (const auto &[key, w]: wallets) {
            char line[256];
            std::snprintf(line, sizeof(line), "%s;%s;%.8f;%.6f;%.8f;%zu", tag, key.c_str(), static_cast<double>(w.getBalance()),
                          static_cast<double>(w.getMoneySpent()), static_cast<double>(w.getBonusBalance()), w.getTransactions().size());
            out.emplace_back(line);
        }
    };
    totals("W", live().getWallets());
    totals("O", live().getOutWallets());
    totals("C", live().getCardWallets());
    out.push_back("ROWS;" + std::to_string(live().getTransactions().size()) + ";" + std::to_string(live().getCardTransactions().size()));
    for (const char *q: {"BANK", "CARDROWS", "FLOWS", "MONTHS", "SPEND;ALL", "SPENDDAYS", "PAYOUTS"})
        for (const auto &line: coreQuery(q)) out.push_back(std::string(q) + ">" + line);
    for (const auto &line: Tax::compute(live().getTaxRows(), "", {}, {}, {}, 2026))
        if (line.rfind("TI;", 0) != 0) out.push_back("TAX>" + line);
    return out;
}

//! The lines the app's readers get, as files both suites hold: a changed format fails here first, and the app's
//! reader test once the file is copied over. NF_WRITE_LINES=1 writes them anew.
void testLineFormats() {
    SECTION("line formats: the files the app's readers are tested with are what the core writes");
    auto check = [](const char *name, const std::vector<std::string> &lines) {
        CHECK(!lines.empty());
        if (std::getenv("NF_WRITE_LINES") != nullptr) {
            std::ofstream out(std::filesystem::path(NF_TX_CORE_TEST_DATA_DIR) / name);
            for (const auto &l: lines) out << l << "\n";
        }
        const auto stored = loadFixture(name);
        CHECK(stored == lines);
        for (size_t i = 0; i < lines.size() && stored != lines; ++i)
            if (i >= stored.size() || stored[i] != lines[i]) {
                printf("  %s line %zu: %s\n", name, i + 1, lines[i].c_str());
                break;
            }
    };
    // The row ids count on through the process: a figure's rows are read by their own rule, not by a field count.
    auto withoutIds = [](std::vector<std::string> lines) {
        std::erase_if(lines, [](const std::string &l) { return l.rfind("TI;", 0) == 0 || l.rfind("II;", 0) == 0; });
        return lines;
    };
    auto rows = afterTrSwitch(loadFixture("tr_transactions.csv"));
    start(rows, Mode::TradeRepublic);
    CHECK(appendWithData(loadFixture("blockpit_export.csv"), static_cast<int>(Mode::BlockPit), "tests.log", 0));
    const auto tax = Tax::compute(live().getTaxRows(), "", {{{2025, "IE00B4L5Y983"}, 12.0}}, {}, {}, 2026);
    check("lines_tax.txt", withoutIds(tax));
    check("lines_e1kv.txt", E1kv::compute(tax, {{2025, 5.0}}));
    check("lines_income.txt", withoutIds(Income::compute(Tax::income(live().getTaxRows(), ""), DateUtil::epochDay(2026, 1, 10))));
    check("lines_wrapup.txt", coreQuery("WRAPUP;2025-07"));
    clearAll();

    // A link and an unmatched transfer name their rows: numbered here by their order.
    start(loadFixture("stmk_umsaetze.csv"), Mode::Custom);
    CHECK(appendWithData(loadFixture("tr_linked.csv"), static_cast<int>(Mode::TradeRepublic), "tests.log", 0));
    auto flows = coreQuery("FLOWS");
    std::map<std::string, size_t> ids;
    for (auto &line: flows) {
        const bool link = line.rfind("FK;", 0) == 0;
        if (!link && line.rfind("FU;", 0) != 0) continue;
        auto f = SheetSerde::splitLine(line);
        std::string out = f[0];
        for (size_t i = 1; i < f.size(); ++i) {
            const bool id = (i == 1 || (link && i == 7)) && f[i] != "-";
            if (id) f[i] = std::to_string(ids.emplace(f[i], ids.size() + 1).first->second);
            out += ";" + (id ? f[i] : SheetSerde::escapeField(f[i]));
        }
        line = out;
    }
    check("lines_flows.txt", flows);
    clearAll();
}

void testEveryFixtureAfterRestore() {
    auto mapped = [](const char *name) {
        auto lines = loadFixture(name);
        const auto *profile = MappedCsv::matchBuiltin(lines);
        CHECK(profile != nullptr);
        if (profile != nullptr) lines.insert(lines.begin(), MappedCsv::toLine(*profile));
        return lines;
    };
    // Equal rows, a fee cell, a tax cell and a row in another currency: what a refresh has missed before.
    MappedCsv::Profile giro = bank("u-giro", "Giro");
    giro.columns.erase("id");
    const std::vector<std::string> twins{MappedCsv::toLine(giro), "Date;Amount;Text;Fee", "2025-01-02;1000.00;Gehalt;",
                                         "2025-01-03;-3.50;Baeckerei;", "2025-01-03;-3.50;Baeckerei;", "2025-01-04;-100.00;Abroad;12.50",
                                         "2025-01-04;-100.00;Abroad;12.50"};
    const struct {
        const char *name;
        std::vector<std::string> lines;
        Mode mode;
    } files[] = {{"cdc_crypto", loadFixture("cdc_crypto.csv"), Mode::CDC},
                 {"cdc_card", loadFixture("cdc_card.csv"), Mode::Card},
                 {"curve_card", loadFixture("curve_card.csv"), Mode::CurveCard},
                 {"blockpit_export", loadFixture("blockpit_export.csv"), Mode::BlockPit},
                 {"bitpanda_export", loadFixture("bitpanda_export.csv"), Mode::BitpandaCsv},
                 {"kraken_trades", loadFixture("kraken_trades.csv"), Mode::Kraken},
                 {"kraken_ledger", loadFixture("kraken_ledger.csv"), Mode::Kraken},
                 {"tr_transactions", loadFixture("tr_transactions.csv"), Mode::TradeRepublic},
                 {"tr_linked", loadFixture("tr_linked.csv"), Mode::TradeRepublic},
                 {"tr_statement", loadFixture("tr_statement.txt"), Mode::TradeRepublic},
                 {"flatex_buy", loadFixture("flatex_buy.txt"), Mode::Flatex},
                 {"onchain_btc", mapped("onchain_btc.csv"), Mode::Custom},
                 {"stmk_umsaetze", mapped("stmk_umsaetze.csv"), Mode::Custom},
                 {"equal bank rows with a fee", twins, Mode::Custom}};
    for (const auto &file: files) {
        const std::string title = std::string("own export: restored, then imported again = live: ") + file.name;
        SECTION(title.c_str());
        start(file.lines, file.mode);
        const auto before = modelFigures();
        restoreAndImport(file.lines, file.mode);
        const auto after = modelFigures();
        CHECK(before == after);
        if (before != after) {
            for (const auto &l: before) if (std::find(after.begin(), after.end(), l) == after.end()) printf("  live only: %s\n", l.c_str());
            for (const auto &l: after) if (std::find(before.begin(), before.end(), l) == before.end()) printf("  restored only: %s\n", l.c_str());
        }
        clearAll();
    }
}

void testEqualRowsAfterRestore() {
    SECTION("own export: two equal bank rows both return to the account");
    MappedCsv::Profile p = bank("u-giro", "Giro");
    p.columns.erase("id");
    const std::vector<std::string> twins{MappedCsv::toLine(p), "Date;Amount;Text;Fee", "2025-01-02;1000.00;Gehalt;",
                                         "2025-01-03;-3.50;Baeckerei;", "2025-01-03;-3.50;Baeckerei;"};
    start(twins, Mode::Custom);
    const auto before = coreQuery("BANK");
    const auto cards = coreQuery("CARDROWS");
    CHECK(!before.empty() && before[0].rfind("BANK;Giro;993;", 0) == 0);
    restoreAndImport(twins);
    CHECK(coreQuery("BANK") == before);
    CHECK(coreQuery("CARDROWS") == cards);
    CHECK(live().getCardTransactions().size() == 3);
    clearAll();

    SECTION("own export: the fee of a bank row returns with its row");
    const std::vector<std::string> fee{MappedCsv::toLine(p), "Date;Amount;Text;Fee", "2025-01-02;1000.00;Gehalt;",
                                       "2025-01-03;-100.00;Abroad;12.50"};
    start(fee, Mode::Custom);
    const auto withFee = coreQuery("BANK");
    CHECK(!withFee.empty() && withFee[0].rfind("BANK;Giro;887.5;", 0) == 0);
    restoreAndImport(fee);
    CHECK(coreQuery("BANK") == withFee);
    CHECK(coreQuery("CARDROWS") == cards);
    CHECK(live().getCardTransactions().size() == 3);
    clearAll();
}

void testMappedCoinsAreMoneyPutIn() {
    SECTION("mapped: coins that arrive from outside are money put in, also after a load");
    const std::vector<std::string> chain{"chain_time,direction,asset,quantity,txid,note",
                                         "2024-02-01 09:00:00,in,BTC,0.5,aa,receive", "2024-02-05 09:00:00,out,BTC,0.1,bb,send"};
    const MappedCsv::Profile *profile = MappedCsv::matchBuiltin(chain);
    CHECK(profile != nullptr);
    if (profile == nullptr) return;
    TransactionManager tm;
    CHECK(tm.importMapped(chain, *profile) == 2);
    const std::vector<std::string> legs{"BTC;2024-02-01;0.500000;0.000000", "BTC;2024-02-05;-0.100000;0.000000"};
    CHECK(tm.getUncostedLegs() == legs);
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_mapped_legs").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm.saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(loaded.getUncostedLegs() == legs);

    SECTION("a coin exchanged for its successor moves no money: both sides are listed");
    const auto swap = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "LUNA", "2", "10", "crypto_deposit"),
                                           cdcLine("2024-02-01 10:00:00", "LUNA", "-2", "12", "crypto_wallet_swap_debited"),
                                           cdcLine("2024-02-01 10:00:00", "LUNC", "2", "12", "crypto_wallet_swap_credited")})->getUncostedLegs();
    CHECK(swap == std::vector<std::string>({"LUNA;2024-01-01;0.000000;10.000000", "LUNA;2024-02-01;0.000000;-12.000000",
                                            "LUNC;2024-02-01;0.000000;12.000000"}));
}

void testKrakenQuotes() {
    SECTION("Kraken: pairs in the newer euro and dollar coins, and names that only look like them");
    const std::vector<std::array<const char *, 3>> table{
            {"SOLEURC", "SOL", "EURC"}, {"XBTEURC", "BTC", "EURC"}, {"ETHEURCV", "ETH", "EURCV"}, {"XBTEUROP", "BTC", "EUROP"},
            {"XBTPYUSD", "BTC", "PYUSD"}, {"ETHPYUSD", "ETH", "PYUSD"}, {"XRPRLUSD", "XRP", "RLUSD"}, {"XBTAUSD", "BTC", "AUSD"},
            {"SOLUSD1", "SOL", "USD1"}, {"TRXUSDD", "TRX", "USDD"}, {"XBTUSDQ", "BTC", "USDQ"}, {"XBTUSDR", "BTC", "USDR"},
            {"USDAED", "USD", "AED"}, {"JITOSOLSOL", "JITOSOL", "SOL"}, {"LSSOLSOL", "LSSOL", "SOL"}, {"ETHFIDD", "ETH", "FIDD"},
            {"SOLSOFID", "SOL", "SOFID"},
            {"MERLUSD", "MERL", "USD"}, {"PEARLUSD", "PEARL", "USD"}, {"XTZEUR", "XTZ", "EUR"}, {"USDTZEUR", "USDT", "EUR"},
            {"SOLUSD", "SOL", "USD"}, {"EURCEUR", "EURC", "EUR"}, {"PYUSDUSD", "PYUSD", "USD"}, {"RLUSDUSD", "RLUSD", "USD"},
    };
    for (const auto &[pair, base, quote]: table)
        CHECK(splitKrakenPair(pair) == std::make_pair(std::string(base), std::string(quote)));
}

void testRenamedBankBalance() {
    SECTION("mapped: a renamed bank profile keeps its known balance");
    std::vector<std::string> data = {MappedCsv::toLine(bank("u-giro", "Giro A")), "Date;Amount;Text;Ref;Fee",
                                     "2025-01-02;100;in;r1;", "2025-01-05;-30;out;r2;"};
    start(data, Mode::Custom);
    CHECK(sheetSet(MappedCsv::toLine(bank("u-giro", "Giro A"))));
    CHECK(sheetSet("BK;bk-1;Giro A;2025-01-03;500.00"));
    const auto cents = [] {
        const auto rows = coreQuery("BANK");
        return rows.empty() || rows[0].size() < 12 ? std::string() : rows[0].substr(12);
    };
    const std::string before = cents();
    CHECK(before.rfind("470;", 0) == 0);
    CHECK(sheetSet(MappedCsv::toLine(bank("u-giro", "Giro B"))));
    CHECK(!coreQuery("BANK").empty() && coreQuery("BANK")[0].rfind("BANK;Giro B;", 0) == 0);
    CHECK(cents() == before);
    clearAll();
}

void testRestoredRowsBesideManual() {
    SECTION("restored rows stay when the sheet holds a manual entry");
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "0.1", "100", "crypto_purchase"),
           cdcLine("2024-01-02 10:00:00", "BTC", "0.1", "100", "crypto_purchase")}, Mode::CDC);
    const auto rows = getTransactionsAsStrings();
    CHECK(rows.size() == 2);
    CHECK(sheetSet("T;m-1;2024-02-01T12:00:00;BUY;ETH;1;50;-"));
    clearAll();
    setTransactionData(rows);
    setWalletData({walletDataXml(1, "BTC", 0.2)});
    calculateBalances();
    CHECK(live().getTransactions().size() == 3);
    clearAll();
}

void testLowerCaseCoins() {
    SECTION("tax price and gift mark: a coin code may hold lower-case letters");
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "stETH", "0.1", "100", "crypto_purchase")}, Mode::CDC);
    CHECK(sheetSet("TP;tp-1;PX;stETH;2024-01-03;2000"));
    CHECK(sheetSet("GI;g-1;stETH;2024-01-01 10:00;0.1;INCOME;-;-"));
    CHECK(!sheetSet("TP;tp-2;PX;st ETH;2024-01-03;2000"));
    CHECK(!sheetSet("W;w-1;steth"));
    clearAll();
}

void testDamagedSaveStaysUnusable() {
    SECTION("load: manual entries never pass a damaged save off as the model");
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_damaged").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "0.1", "100", "crypto_purchase")}, Mode::CDC);
    CHECK(sheetSet("T;m-1;2024-02-01T12:00:00;BUY;ETH;1;50;-"));
    CHECK(save(dir));
    std::filesystem::resize_file(dir + "wallets", std::filesystem::file_size(dir + "wallets") / 2);
    DataHolder::getInstance().resetForTests();
    CHECK(!init("tests.log", dir));
    CHECK(!init("tests.log", dir));
    DataHolder::getInstance().resetForTests();
}

void testAmountTextSurvivesLoad() {
    SECTION("a row's shown amount is the same before and after a save");
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_amount").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto shown = [] {
        std::vector<std::string> amounts;
        for (const auto &row: getTransactionsAsStrings()) {
            const size_t at = row.find("<amount>");
            amounts.push_back(row.substr(at, row.find("</amount>") - at));
        }
        return amounts;
    };
    start({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "0.0019685", "100", "crypto_deposit"),
           cdcLine("2024-01-02 10:00:00", "BTC", "0.0012345", "100", "crypto_deposit"),
           cdcLine("2024-01-03 10:00:00", "BTC", "0.0200005", "100", "crypto_deposit")}, Mode::CDC);
    const auto before = shown();
    CHECK(save(dir));
    DataHolder::getInstance().resetForTests();
    CHECK(init("tests.log", dir));
    CHECK(shown() == before);
    DataHolder::getInstance().resetForTests();
}

} // namespace

void testImportRules() {
    testTrAssetClass();
    testTrLastExportDay();
    testBlankLines();
    testKrakenFiatBase();
    testMappedCardCurrency();
    testMappedCoinQuote();
    testLostCoinsAreALoss();
    testPaidInAndPayouts();
    testBankFileAfterRestore();
    testEqualRowsAfterRestore();
    testLineFormats();
    testEveryFixtureAfterRestore();
    testMappedCoinsAreMoneyPutIn();
    testKrakenQuotes();
    testRenamedBankBalance();
    testRestoredRowsBesideManual();
    testLowerCaseCoins();
    testDamagedSaveStaysUnusable();
    testAmountTextSurvivesLoad();
    testBrokenBrokerRows();
    testAppendAfterLoad();
    testCardWalletNames();
    testMappedForeignRate();
    testExchangeRows();
    testSeriesAmounts();
    testLooseCells();
    testNumbers();
    testDates();
    testReversal();
    testFees();
    testTwoAccounts();
    testExchanges();
}
