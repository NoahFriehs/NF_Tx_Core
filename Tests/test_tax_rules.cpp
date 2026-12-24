// Tax rules on rows that used to count wrong without a word: marks on incoming
// coins, own moves among other transfers, shares that came for free.
#include "test_util.h"
#include "../E1kv.h"
#include "../MappedCsv.h"

namespace {

using Lines = std::vector<std::string>;

bool any(const Lines &lines, const std::string &prefix) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
}

std::string lineOf(const Lines &lines, const std::string &prefix) {
    for (const auto &l: lines)
        if (l.rfind(prefix, 0) == 0) return l;
    return "";
}

//! The [field]-th field of the first line that starts with [prefix].
double fieldOf(const Lines &lines, const std::string &prefix, size_t field) {
    const auto f = TextUtil::splitRaw(lineOf(lines, prefix), ';');
    return field < f.size() ? std::strtod(f[field].c_str(), nullptr) : -1e18;
}

std::vector<BaseTransaction> rowsOf(const Lines &blockPit) {
    Lines data{blockPitHeader()};
    data.insert(data.end(), blockPit.begin(), blockPit.end());
    return buildTmFromBlockPitLines(data)->getTransactions();
}

void testMarks() {
    SECTION("tax: a gifted coin older than 2021 asks for the price of its swap");
    const auto gifted = rowsOf({bpLine("01.02.2024 10:00:00", "Wallet", "Deposit", "", "", "BTC", "1"),
                                bpLine("01.03.2024 10:00:00", "Wallet", "Trade", "BTC", "1", "ETH", "20")});
    const std::vector<Tax::Received> gift{{"BTC", "2024-02-01 10:00", 1.0, true, 300.0, "2020-06-01"}};
    const auto needs = Tax::needs(gifted, 0, gift);
    CHECK(std::find(needs.begin(), needs.end(), "PX;BTC;2024-03-01") != needs.end());

    SECTION("tax: a deposit marked as a payment is income, whatever left the wallet the same day");
    const auto paid = rowsOf({bpLine("01.01.2024 10:00:00", "Wallet", "Trade", "EUR", "1000", "ETH", "2"),
                              bpLine("01.02.2024 10:00:00", "Wallet", "Withdrawal", "ETH", "1", "", ""),
                              bpLine("01.02.2024 12:00:00", "Wallet", "Deposit", "", "", "ETH", "1")});
    const std::vector<Tax::Received> payment{{"ETH", "2024-02-01 12:00", 1.0, false, -1, ""}};
    const auto lines = Tax::compute(paid, "PX;ETH;2024-02-01;2100", {}, {}, payment);
    CHECK_NEAR(fieldOf(lines, "TOI;2024", 2), 2100.0, 1e-9);
}

void testNearestMove() {
    SECTION("tax: an own move takes the withdrawal next to it, not an earlier one");
    // Monday's 10 ETH went to someone else; Tuesday's moved Kraken -> Crypto.com within minutes.
    const auto rows = rowsOf({bpLine("01.06.2019 10:00:00", "Kraken", "Trade", "EUR", "1000", "ETH", "10"),
                              bpLine("01.06.2022 10:00:00", "CDC", "Trade", "EUR", "18000", "ETH", "10"),
                              bpLine("05.02.2024 11:00:00", "CDC", "Withdrawal", "ETH", "10", "", ""),
                              bpLine("06.02.2024 10:00:00", "Kraken", "Withdrawal", "ETH", "10", "", ""),
                              bpLine("06.02.2024 10:05:00", "CDC", "Deposit", "", "", "ETH", "10"),
                              bpLine("01.03.2024 10:00:00", "CDC", "Trade", "ETH", "10", "EUR", "20000")});
    const auto lines = Tax::compute(rows, "");
    const std::string sale = lineOf(lines, "TD;2024-03-01");
    // The coins of 2019 were sold: tax-free.
    if (sale.find(";ALT") == std::string::npos) std::printf("sale: %s\n", sale.c_str());
    CHECK(sale.find(";ALT") != std::string::npos && !any(lines, "TW;UNCOVERED"));
}

MappedCsv::Profile depot() {
    MappedCsv::Profile p;
    p.id = "u-d";
    p.name = "Depot";
    p.delimiter = ';';
    p.columns = {{"date", "Date"}, {"kind", "Type"}, {"isin", "ISIN"}, {"quantity", "Quantity"}, {"amount", "Amount"}};
    p.kinds = {{"Buy", MappedCsv::Kind::Buy}, {"Sell", MappedCsv::Kind::Sell}, {"Bonus", MappedCsv::Kind::Reward},
               {"In", MappedCsv::Kind::TransferIn}};
    p.dateFormat = "auto";
    p.target = MappedCsv::Target::Securities;
    p.bookCash = true;
    return p;
}

void testFreeShares() {
    SECTION("tax: shares that came for free lower the average cost; shares moved in without a cost are named");
    TransactionManager tm;
    CHECK(tm.importMapped({"Date;Type;ISIN;Quantity;Amount", "2024-01-02;Buy;US0378331005;10;1000.00",
                           "2024-02-02;Bonus;US0378331005;10;", "2024-03-02;Sell;US0378331005;10;1000.00"}, depot()) > 0);
    const auto lines = Tax::compute(tm.getTransactions(), "");
    CHECK_NEAR(fieldOf(lines, "TSD;2024-03-02", 6), 500.0, 1e-9);

    TransactionManager moved;
    CHECK(moved.importMapped({"Date;Type;ISIN;Quantity;Amount", "2024-01-02;Buy;US0378331005;10;1000.00",
                              "2024-02-02;In;US0378331005;10;"}, depot()) > 0);
    CHECK(any(Tax::compute(moved.getTransactions(), ""), "TW;SKIPPED"));
}

void testDomesticFund() {
    SECTION("tax: a fund at an Austrian bank needs no deemed distribution from the user");
    MappedCsv::Profile austrian = depot();
    austrian.domestic = true;
    TransactionManager tm;
    const Lines file{"Date;Type;ISIN;Quantity;Amount", "2023-02-02;Buy;IE00BK5BQT80;10;1000.00"};
    CHECK(tm.importMapped(file, austrian) > 0);
    const auto lines = Tax::compute(tm.getTransactions(), "", {}, {}, {}, 2025);
    CHECK(!any(lines, "TW;DEEMED") && !any(lines, "TDF;2023"));
    // Entered anyway: the bank withheld its tax, nothing is left to declare.
    const auto entered = Tax::compute(tm.getTransactions(), "", {{{2023, "IE00BK5BQT80"}, 1000.0}}, {}, {}, 2025);
    const auto kz = E1kv::compute(entered, {});
    CHECK(!any(kz, "KZ;2023;937"));

    TransactionManager foreign;
    CHECK(foreign.importMapped(file, depot()) > 0);
    CHECK(any(Tax::compute(foreign.getTransactions(), "", {}, {}, {}, 2025), "TDF;2023"));
}

} // namespace

void testTaxRules() {
    testMarks();
    testNearestMove();
    testFreeShares();
    testDomesticFund();
}
