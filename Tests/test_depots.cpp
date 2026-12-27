// Depots: the place a row's money or asset sits, and what each place holds.
#include "test_util.h"

#include <cmath>
#include <map>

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

void testDepots() {
    testDepotBuys();
    testDepotNames();
    testDepotBalances();
}
