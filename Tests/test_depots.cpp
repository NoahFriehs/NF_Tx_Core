// Depots: the place a row's money or asset sits, and what each place holds.
#include "test_util.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>

#include "../BalanceSheet.h"
#include "../Bank.h"
#include "../Depot.h"

namespace {

const char *kBlockPitHeader =
        "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;Incoming Amount;"
        "Fee Asset (optional);Fee Amount (optional);Comment (optional);Trx. ID (optional);Source Type;Source Name";

TransactionData row(const std::string &source, const std::string &description, const std::string &hash = "") {
    TransactionData d;
    d.source = source;
    d.description = description;
    d.transactionHash = hash;
    return d;
}

std::vector<std::string> blockPit() {
    return {
            kBlockPitHeader,
            bpLine("01.01.2025 08:00:00", "Kraken _", "Deposit", "", "", "EUR", "500", "", "", "", "a1"),
            bpLine("02.01.2025 08:00:00", "Kraken _", "Trade", "EUR", "400", "BTC", "0.01", "", "", "", "a2"),
            bpLine("03.01.2025 08:00:00", "Kraken _", "Withdrawal", "BTC", "0.004", "", "", "BTC", "0.001", "", "a3"),
            bpLine("03.01.2025 08:30:00", "Bitcoin Cold", "Deposit", "", "", "BTC", "0.004", "", "", "", "a4"),
            bpLine("04.01.2025 08:00:00", "Bitpanda Depot - Main", "Deposit", "", "", "ETH", "2", "", "", "", "a5"),
            bpLine("05.01.2025 08:00:00", "Bitpanda Depot - Main", "Trade", "ETH", "0.5", "SOL", "10", "", "", "", "a6"),
            bpLine("06.01.2025 08:00:00", "Bitpanda Depot - Staking", "Staking", "", "", "SOL", "0.25", "", "", "", "a7"),
            bpLine("07.01.2025 08:00:00", "Binance Depot", "Deposit", "", "", "FUN", "100", "", "", "", "a8"),
            bpLine("08.01.2025 08:00:00", "Binance Depot", "Withdrawal", "FUN", "100", "", "", "", "", "", "a9"),
    };
}

//! The sum over the places = the wallet, for every coin the model holds.
void checkSums(const std::vector<std::string> &lines, const std::map<std::string, Wallet> &wallets) {
    std::map<std::string, double> sums;
    for (const auto &line: lines) {
        const auto f = SheetSerde::splitLine(line);
        CHECK(f.size() == 7);
        if (f.size() == 7) sums[f[2]] += std::stod(f[3]);
    }
    for (const auto &[coin, wallet]: wallets)
        CHECK(std::fabs(sums[coin] - static_cast<double>(wallet.getBalance())) < 1e-6);
}

} // namespace

static void testDepotNames() {
    SECTION("depots: a row's place, not its file");
    CHECK(Depot::keyOf(row("blockpit", "Kraken _")) == "kraken");
    CHECK(Depot::keyOf(row("kraken", "buy")) == "kraken");
    CHECK(Depot::keyOf(row("blockpit", "Crypto.com App Depot")) == "cdc");
    CHECK(Depot::keyOf(row("blockpit", "Bitpanda Depot - Main")) == "bitpanda");
    // The owner lists the staked coins apart.
    CHECK(Depot::keyOf(row("blockpit", "Bitpanda Depot - Staking")) == "Bitpanda Staking");
    CHECK(Depot::keyOf(row("blockpit", "Binance Depot")) == "Binance");
    CHECK(Depot::keyOf(row("blockpit", "Crypto com Exchange ")) == "Crypto com Exchange");
    // "Depot" inside a name is part of it.
    CHECK(Depot::keyOf(row("blockpit", "Bitcoin Depot FTX")) == "Bitcoin Depot FTX");
    CHECK(Depot::keyOf(row("blockpit", "")) == "blockpit");
    CHECK(Depot::keyOf(row("blockpit", "Depot")) == "Depot");
    CHECK(Depot::keyOf(row("tr", "Sparplan")) == "tr");
    CHECK(Depot::keyOf(row("manual", "x", "manual:1")) == "manual");
    CHECK(Depot::keyOf(row("mapped", "x", "mp:scalable:BUY:7")) == "mapped:scalable");
    CHECK(Depot::keyOf(row("mapped", "x", "mpd:dadat:BUY")) == "mapped:dadat");
    CHECK(Depot::keyOf(row("mapped", "Cold one receive", "mp:onchain:DEPOSIT:t1")) == "Cold one");
    CHECK(Depot::keyOf(row("mapped", "Cold one send incl. fee", "mp:onchain:WITHDRAWAL:t2")) == "Cold one");
    CHECK(Depot::keyOf(row("mapped", "", "mp:onchain:DEPOSIT:t3")) == "mapped:onchain");
}

static void testDepotBalances() {
    SECTION("depots: what each place holds adds up to the holding");
    const auto tm = buildTmFromBlockPitLines(blockPit());
    const auto lines = Depot::lines(tm->getWallets());
    auto has = [&](const std::string &line) { return std::find(lines.begin(), lines.end(), line) != lines.end(); };
    // The fee left with the coins; what arrived sits in the other place.
    CHECK(has("DEP;kraken;BTC;0.005;2;2025-01-02;2025-01-03"));
    CHECK(has("DEP;Bitcoin Cold;BTC;0.004;1;2025-01-03;2025-01-03"));
    // A swap takes the coin given from the same place.
    CHECK(has("DEP;bitpanda;ETH;1.5;2;2025-01-04;2025-01-05"));
    CHECK(has("DEP;bitpanda;SOL;10;1;2025-01-05;2025-01-05"));
    CHECK(has("DEP;Bitpanda Staking;SOL;0.25;1;2025-01-06;2025-01-06"));
    // A place that was left keeps its line.
    CHECK(has("DEP;Binance;FUN;0;2;2025-01-07;2025-01-08"));
    checkSums(lines, tm->getWallets());

    SECTION("depots: the query, before and after a save");
    CHECK(initWithData(blockPit(), Mode::BlockPit, "tests.log", 0));
    CHECK(coreQuery("DEPOTS") == lines);
    // The app's rows name their place; the name is not part of the row.
    const auto rows = getTransactionsAsStrings();
    CHECK(rows.size() == 9);
    CHECK(!rows.empty() && rows.front().find("<depot>kraken</depot>") != std::string::npos);
    CHECK(!rows.empty() && rows.back().find("<depot>Binance</depot>") != std::string::npos);
    clearAll();
}

//! A trade between two places: money (or a coin) leaves one, the other side arrives at another.
static void testDepotTradeBetweenPlaces() {
    SECTION("depots: what leaves in a trade leaves the place that paid");
    const std::vector<std::string> lines = {
            kBlockPitHeader,
            bpLine("23.09.2023 22:00:00", "Bar", "Non-Taxable In", "", "", "EUR", "1120", "", "", "", "c1"),
            bpLine("24.09.2023 14:18:57", "Cold", "Deposit", "", "", "BTC", "0.045", "", "", "", "c2"),
            bpLine("24.09.2023 14:18:57", "Bar", "Withdrawal", "EUR", "1120", "", "", "", "", "", "c3"),
            // The other way round: the coin leaves the wallet, the money arrives elsewhere.
            bpLine("25.09.2023 10:00:00", "Bar", "Deposit", "", "", "EUR", "600", "", "", "", "c4"),
            bpLine("25.09.2023 10:00:00", "Cold", "Withdrawal", "BTC", "0.02", "", "", "", "", "", "c5"),
            // A coin against a coin, at one place: as before.
            bpLine("26.09.2023 10:00:00", "Cold", "Deposit", "", "", "LTC", "3", "", "", "", "c6"),
            bpLine("26.09.2023 10:00:00", "Cold", "Withdrawal", "BTC", "0.005", "", "", "", "", "", "c7"),
    };
    CHECK(initWithData(lines, Mode::BlockPit, "tests.log", 0));
    const std::vector<std::string> expected = {
            "DEP;Cold;BTC;0.02;3;2023-09-24;2023-09-26", "DEP;Bar;EUR;600;3;2023-09-23;2023-09-25",
            "DEP;Cold;LTC;3;1;2023-09-26;2023-09-26"};
    CHECK(coreQuery("DEPOTS") == expected);
    // The money at the bar bought it; the row itself stands where the coin is.
    CHECK((coreQuery("FLOWBUYS;2023-09;2023-09;Bar") == std::vector<std::string>{"FB;BTC;1120;600;1;1"}));
    CHECK(coreQuery("FLOWBUYS;2023-09;2023-09;Cold").empty());
    // It survives a save, and the same file again is no news.
    const auto dir = (std::filesystem::temp_directory_path() / "nf_depot_payer").string() + "/";
    CHECK(save(dir));
    loadData(dir);
    CHECK(coreQuery("DEPOTS") == expected);
    const size_t rows = DataHolder::getInstance().getTransactionManager()->getTransactions().size();
    appendWithData(lines, Mode::BlockPit, "tests.log", 0);
    CHECK(DataHolder::getInstance().getTransactionManager()->getTransactions().size() == rows);
    clearAll();
    std::filesystem::remove_all(dir);

    SECTION("depots: a coin sold from one place takes that place's cost");
    CHECK(initWithData({kBlockPitHeader,
                        bpLine("01.01.2024 08:00:00", "Kraken _", "Trade", "EUR", "100", "ETH", "1", "", "", "", "e1"),
                        bpLine("01.01.2024 09:00:00", "Cold", "Trade", "EUR", "300", "ETH", "1", "", "", "", "e2"),
                        bpLine("02.01.2024 09:00:00", "Kraken _", "Deposit", "", "", "EUR", "250", "", "", "", "e3"),
                        bpLine("02.01.2024 09:00:00", "Cold", "Withdrawal", "ETH", "1", "", "", "", "", "", "e4")},
                       Mode::BlockPit, "tests.log", 0));
    const auto tax = coreQuery("TAX;");
    CHECK(std::any_of(tax.begin(), tax.end(), [](const std::string &l) { return l.rfind("TY;2024;0;50;", 0) == 0; }));
    clearAll();
}

static void testDepotBuys() {
    SECTION("depots: what a period's money bought at one place");
    CHECK(initWithData({kBlockPitHeader,
                        bpLine("01.01.2025 08:00:00", "Kraken _", "Deposit", "", "", "EUR", "500", "", "", "", "b1"),
                        bpLine("02.01.2025 08:00:00", "Kraken _", "Trade", "EUR", "300", "BTC", "0.01", "", "", "", "b2"),
                        bpLine("03.01.2025 08:00:00", "Kraken _", "Trade", "EUR", "50", "BTC", "0.002", "", "", "", "b3"),
                        bpLine("04.01.2025 08:00:00", "Kraken _", "Trade", "EUR", "60", "ETH", "0.02", "", "", "", "b4"),
                        // A sale is money back, a coin swap moves no money.
                        bpLine("05.01.2025 08:00:00", "Kraken _", "Trade", "ETH", "0.01", "EUR", "35.5", "", "", "", "b5"),
                        bpLine("06.01.2025 08:00:00", "Kraken _", "Trade", "ETH", "0.005", "SOL", "1", "", "", "", "b6"),
                        bpLine("06.01.2025 09:00:00", "Kraken _", "Staking", "", "", "SOL", "0.1", "", "", "", "b7"),
                        // Another place, another month.
                        bpLine("07.01.2025 08:00:00", "Binance Depot", "Trade", "EUR", "99", "BTC", "0.003", "", "", "", "b8"),
                        bpLine("07.02.2025 08:00:00", "Kraken _", "Trade", "EUR", "10", "ADA", "20", "", "", "", "b9")},
                       Mode::BlockPit, "tests.log", 0));
    CHECK((coreQuery("FLOWBUYS;2025-01;2025-01;kraken") == std::vector<std::string>{"FB;BTC;350;0;2;0", "FB;ETH;60;35.5;1;1"}));
    CHECK((coreQuery("FLOWBUYS;2025-01;2025-12;kraken").size() == 3));
    CHECK((coreQuery("FLOWBUYS;2025-01;2025-01;Binance") == std::vector<std::string>{"FB;BTC;99;0;1;0"}));
    CHECK(coreQuery("FLOWBUYS;2025-01;2025-01;nowhere").empty());
    CHECK(coreQuery("FLOWBUYS;2025-13;2025-01;kraken").empty());
    CHECK(coreQuery("FLOWBUYS;kraken").empty());
    clearAll();
}

//! The rows and the money behind one coin at one place.
static void testDepotRows() {
    SECTION("depots: the rows of one coin at one place add up to what lies there");
    CHECK(initWithData(blockPit(), Mode::BlockPit, "tests.log", 0));
    std::map<std::string, std::string> byHash;
    for (const auto &tx: DataHolder::getInstance().getTransactionManager()->getTransactions())
        byHash[tx.getTransactionData().transactionHash] = std::to_string(tx.getTransactionId());
    const auto idOf = [&byHash](const std::string &end) {
        for (const auto &[hash, id]: byHash)
            if (hash.size() >= end.size() && hash.compare(hash.size() - end.size(), end.size(), end) == 0) return "DR;" + id;
        return std::string("none ") + end;
    };
    // Bought for 400, then a part sent away: the profit there is not known.
    CHECK((coreQuery("DEPOTROWS;BTC;kraken") == std::vector<std::string>{"DS;0.005;400;0;1", idOf("a2"), idOf("a3")}));
    CHECK((coreQuery("DEPOTROWS;BTC;Bitcoin Cold") == std::vector<std::string>{"DS;0.004;0;0;1", idOf("a4")}));
    // A place that was left keeps its rows.
    CHECK(coreQuery("DEPOTROWS;FUN;Binance").size() == 3);
    CHECK(coreQuery("DEPOTROWS;BTC;Binance").empty() && coreQuery("DEPOTROWS;NOPE;kraken").empty() && coreQuery("DEPOTROWS;BTC").empty());
    // Every line of DEPOTS has its rows and its balance here.
    for (const auto &line: coreQuery("DEPOTS")) {
        const auto f = SheetSerde::splitLine(line);
        const auto part = coreQuery("DEPOTROWS;" + SheetSerde::escapeField(f[2]) + ";" + SheetSerde::escapeField(f[1]));
        CHECK(std::to_string(part.size() - 1) == f[4]);
        CHECK(!part.empty() && part.front().rfind("DS;" + f[3] + ";", 0) == 0);
    }
    // A joined depot is one place.
    CHECK(sheetSet("DP;dp-1;Bitcoin Cold;kraken"));
    CHECK(coreQuery("DEPOTROWS;BTC;kraken").front() == "DS;0.009;400;0;1");
    DataHolder::getInstance().resetForTests();

    SECTION("depots: only buys and sales there: the money is the whole story");
    CHECK(initWithData({kBlockPitHeader,
                        bpLine("01.01.2025 08:00:00", "Kraken _", "Trade", "EUR", "300", "BTC", "0.01", "", "", "", "d1"),
                        bpLine("02.01.2025 08:00:00", "Kraken _", "Trade", "BTC", "0.004", "EUR", "150", "", "", "", "d2"),
                        bpLine("03.01.2025 08:00:00", "Binance Depot", "Trade", "EUR", "99", "BTC", "0.003", "", "", "", "d3"),
                        bpLine("04.01.2025 08:00:00", "Binance Depot", "Staking", "", "", "BTC", "0.001", "", "", "", "d4")},
                       Mode::BlockPit, "tests.log", 0));
    CHECK(coreQuery("DEPOTROWS;BTC;kraken").front() == "DS;0.006;300;150;0");
    CHECK(coreQuery("DEPOTROWS;BTC;Binance").front() == "DS;0.004;99;0;1");
    // Cash is no trade.
    CHECK(coreQuery("DEPOTROWS;EUR;kraken").front() == "DS;-150;0;0;1");
    clearAll();

    SECTION("depots: a trade between two places stands where its coin or its money left");
    CHECK(initWithData({kBlockPitHeader,
                        bpLine("23.09.2023 22:00:00", "Bar", "Non-Taxable In", "", "", "EUR", "1120", "", "", "", "c1"),
                        bpLine("24.09.2023 14:18:57", "Cold", "Deposit", "", "", "BTC", "0.045", "", "", "", "c2"),
                        bpLine("24.09.2023 14:18:57", "Bar", "Withdrawal", "EUR", "1120", "", "", "", "", "", "c3")},
                       Mode::BlockPit, "tests.log", 0));
    CHECK(coreQuery("DEPOTROWS;EUR;Bar").size() == 3 && coreQuery("DEPOTROWS;EUR;Bar").front() == "DS;0;0;0;1");
    CHECK(coreQuery("DEPOTROWS;BTC;Cold").front() == "DS;0.045;1120;0;0");
    DataHolder::getInstance().resetForTests();
}

//! The cash at a broker as the user knows it: counted where no file books it.
static void testDepotCash() {
    SECTION("depot cash: counted at a place whose cash no file books");
    const std::vector<std::string> buysOnly = {
            kBlockPitHeader,
            bpLine("02.01.2025 08:00:00", "Paper Depot", "Deposit", "", "", "BTC", "0.01", "", "", "", "k1"),
            bpLine("01.01.2025 08:00:00", "Kraken _", "Deposit", "", "", "EUR", "500", "", "", "", "k2"),
            bpLine("03.01.2025 08:00:00", "Kraken _", "Trade", "EUR", "300", "BTC", "0.01", "", "", "", "k3"),
            bpLine("05.03.2025 08:00:00", "Kraken _", "Deposit", "", "", "EUR", "40", "", "", "", "k4")};
    CHECK(initWithData(buysOnly, Mode::BlockPit, "tests.log", 0));
    const auto snapshot = sheetSnapshot();
    const auto bank = coreQuery("BANK");
    const auto series = coreQuery("BANKSERIES");
    // Kraken's cash is booked: the entry corrects the diagram, no euro counts twice.
    CHECK(sheetSet("BK;bk-k;depot:kraken;2025-01-31;150"));
    CHECK(sheetSnapshot() == snapshot && coreQuery("BANK") == bank && coreQuery("BANKSERIES") == series);
    CHECK((coreQuery("DEPOTCASH;2025-01;kraken") == std::vector<std::string>{"DC;bk-k;depot:kraken;2025-01-31;150;150;0"}));
    // The booked deposit of March moves it on; a period before its day has none.
    CHECK((coreQuery("DEPOTCASH;2025-03;kraken") == std::vector<std::string>{"DC;bk-k;depot:kraken;2025-01-31;150;190;0"}));
    CHECK((coreQuery("DEPOTCASH;2024-12;kraken") == std::vector<std::string>{"DC;bk-k;depot:kraken;2025-01-31;150;-;0"}));
    CHECK(coreQuery("DEPOTCASH;2025-01;Paper").empty() && coreQuery("DEPOTCASH;2025-13;kraken").empty() && coreQuery("DEPOTCASH;kraken").empty());
    // A renamed depot keeps its entry.
    CHECK(sheetSet("DP;dp-1;kraken;My exchange"));
    CHECK(coreQuery("DEPOTCASH;2025-01;My exchange").size() == 1 && coreQuery("DEPOTCASH;2025-01;kraken").empty());
    CHECK(sheetDelete("BKbk-k"));
    CHECK(coreQuery("DEPOTCASH;2025-01;My exchange").empty());
    DataHolder::getInstance().resetForTests();

    SECTION("depot cash: a broker of notes only");
    Bank::DepotCash cash{"depot:flatex", "2025-02-01", 372, {{"2025-01-10", -9828.0L}, {"2025-02-01", 5.0L}, {"2025-02-10", 100.0L}, {"2025-02-20", -600.0L}, {"2025-03-01", 700.0L}}};
    CHECK(Bank::depotOf("depot:flatex") == "flatex" && Bank::depotOf("Giro").empty() && Bank::depotOf("depot:").empty());
    CHECK(!Bank::cashAt(cash, "2025-01-31"));
    CHECK(Bank::cashAt(cash, "2025-02-01").value_or(-1) == 372);   // the end of that day: its own rows are in it
    CHECK(Bank::cashAt(cash, "2025-02-10").value_or(-1) == 472);
    CHECK(Bank::cashAt(cash, "2025-02-28").value_or(-1) == 0);     // spent more than was seen arriving: no debt
    CHECK(Bank::cashAt(cash).value_or(-1) == 572);
    const auto accounts = Bank::accounts({}, {}, {}, {cash});
    CHECK((Bank::lines(accounts) == std::vector<std::string>{"BANK;depot:flatex;572;0;800;600;1;2025-02-01"}));
    CHECK((Bank::series({}, {}, {cash}) == std::vector<std::string>{"BD;2025-02-01;372", "BD;2025-02-10;472", "BD;2025-02-20;0", "BD;2025-03-01;572"}));
    // An account the user entered below zero stays below zero.
    cash.eur = -50;
    cash.moves.clear();
    CHECK(Bank::cashAt(cash).value_or(0) == -50);
}

static void testDepotNamesOfTheUser() {
    SECTION("depots: the user renames and joins them");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData(blockPit(), Mode::BlockPit, "tests.log", 0));
    const auto before = coreQuery("DEPOTS");
    const auto tax = coreQuery("TAX;");
    CHECK(coreQuery("DEPOTNAMES").size() == 5);
    CHECK(sheetSet("DP;dp-1;Bitcoin Cold;Safe"));
    const auto has = [](const std::vector<std::string> &lines, const std::string &line) {
        return std::find(lines.begin(), lines.end(), line) != lines.end();
    };
    CHECK(has(coreQuery("DEPOTS"), "DEP;Safe;BTC;0.004;1;2025-01-03;2025-01-03"));
    CHECK(has(coreQuery("DEPOTNAMES"), "DN;Bitcoin Cold;Safe"));
    // Joined with a place the app knows: one line, both balances.
    CHECK(sheetSet("DP;dp-1;Bitcoin Cold;kraken"));
    CHECK(has(coreQuery("DEPOTS"), "DEP;kraken;BTC;0.009;3;2025-01-02;2025-01-03"));
    CHECK(coreQuery("DEPOTS").size() == before.size() - 1);
    // Kraken renamed later takes the joined one along, also in the rows and in what was bought.
    CHECK(sheetSet("DP;dp-2;kraken;My exchange"));
    CHECK(has(coreQuery("DEPOTS"), "DEP;My exchange;BTC;0.009;3;2025-01-02;2025-01-03"));
    CHECK(getTransactionsAsStrings().front().find("<depot>My exchange</depot>") != std::string::npos);
    CHECK((coreQuery("FLOWBUYS;2025-01;2025-01;My exchange") == std::vector<std::string>{"FB;BTC;400;0;1;0"}));
    // One name per depot; two named after each other end somewhere.
    CHECK(sheetSet("DP;dp-3;kraken;Bitcoin Cold"));
    CHECK(sheetList("DP").size() == 2);
    CHECK(coreQuery("DEPOTS").size() <= before.size());
    // A name is no tax rule: the pools stay per place.
    CHECK(coreQuery("TAX;") == tax);
    CHECK(!sheetSet("DP;dp-4;kraken;kraken") && !sheetSet("DP;dp-4;kraken; ") && !sheetSet("DP;dp-4;;X") && !sheetSet("DP;dp-4;kraken"));
    // Kept with the save, gone when taken back.
    BalanceSheet sheet;
    CHECK(sheet.setLine("DP;dp-1;Bitcoin Cold;Safe"));
    BalanceSheet loaded;
    CHECK(loaded.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0 && loaded.depotNameMap() == sheet.depotNameMap());
    CHECK(sheetDelete("DPdp-1") && sheetDelete("DPdp-3"));
    CHECK(coreQuery("DEPOTS") == before);
    DataHolder::getInstance().resetForTests();
}

static void testMoneyOfTradesAtADepot() {
    SECTION("depots: what trades did to a place's cash, day by day; without a EUR rate they are named, not guessed");
    const auto trade = [](int id, const char *when, const char *type, TransactionType kind, double amount, double native, const char *currency) {
        TransactionStruct s;
        s.transactionId = id;
        s.transactionDate = TimestampConverter::stringToTm(when);
        s.currencyType = "BTC";
        s.amount = amount;
        s.nativeAmount = native;
        s.transactionType = kind;
        s.transactionTypeString = type;
        s.source = RowSourceTag::kKraken;
        if (std::string(currency) != "EUR") s.notes = currency;
        BaseTransaction tx;
        tx.fromTransactionStruct(s);
        return tx;
    };
    const std::vector<BaseTransaction> ledger{trade(1, "2025-03-01 10:00:00", "crypto_purchase", crypto_purchase, 1, 100, "EUR"),
                                              trade(2, "2025-03-01 12:00:00", "crypto_viban_exchange", crypto_viban_exchange, -0.5, -80, "EUR"),
                                              trade(3, "2025-03-02 10:00:00", "crypto_viban_exchange", crypto_viban_exchange, -0.1, -20.55, "EUR"),
                                              trade(4, "2025-03-03 10:00:00", "crypto_purchase", crypto_purchase, 1, 0, "EUR"),
                                              trade(5, "2025-03-04 10:00:00", "crypto_purchase", crypto_purchase, 1, 70, "USD")};
    const auto days = Depot::tradedByDay(ledger, "kraken");
    CHECK((days == std::map<std::string, long long>{{"2025-03-01", -2000}, {"2025-03-02", 2055}}));
    CHECK(Depot::tradedByDay(ledger, "bitpanda").empty());
    const int march = 2025 * 12 + 2;
    CHECK((Depot::buys(ledger, "kraken", march, march) == std::vector<std::string>{"FB;BTC;100;100.55;1;2", "FB;-;1"}));

    SECTION("depots: the staking account belongs to its exchange, an unknown name to nobody");
    CHECK(Depot::exchangeOf("Bitpanda Staking") == Depot::exchangeOf("bitpanda") && Depot::exchangeOf("Bitcoin Cold").empty());
}

void testDepots() {
    testMoneyOfTradesAtADepot();
    testDepotNamesOfTheUser();
    testDepotRows();
    testDepotCash();
    testDepotBuys();
    testDepotTradeBetweenPlaces();
    testDepotNames();
    testDepotBalances();
}
