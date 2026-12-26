// Tax rules on rows that used to count wrong without a word: marks on incoming
// coins, own moves among other transfers, shares that came for free.
#include "test_util.h"
#include "../E1kv.h"
#include "../MappedCsv.h"
#include "../RowSource.h"
#include "../Util/Date.h"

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

void testThirdCoinFee() {
    SECTION("tax: a fee paid in a third coin leaves that coin's lots, also after a load");
    // 1 BNB for 100, half of it spent on a fee, 1 BNB for 300: 1.5 BNB cost 350, sold for 600.
    // With the fee forgotten, 2 BNB cost 400 and the 1.5 sold ones 300: a gain of 300.
    const Lines data{blockPitHeader(),
                     bpLine("01.06.2024 10:00:00", "Binance", "Trade", "EUR", "100", "BNB", "1"),
                     bpLine("02.06.2024 10:00:00", "Binance", "Trade", "EUR", "1000", "ETH", "1", "BNB", "0.5"),
                     bpLine("03.06.2024 10:00:00", "Binance", "Trade", "EUR", "300", "BNB", "1"),
                     bpLine("04.06.2024 10:00:00", "Binance", "Trade", "BNB", "1.5", "EUR", "600")};
    auto tm = buildTmFromBlockPitLines(data);
    CHECK_NEAR(fieldOf(Tax::compute(tm->getTaxRows(), ""), "TY;2024;", 2), 250.0, 1e-6);
    CHECK(tm->getTaxRows().size() == 5);
    CHECK(tm->getTransactions().size() == 4);

    SECTION("tax: a reward or a deposit without a third-coin fee adds no row");
    auto plain = buildTmFromBlockPitLines({blockPitHeader(),
                                           bpLine("01.06.2024 10:00:00", "Binance", "Deposit", "", "", "ADA", "100"),
                                           bpLine("02.06.2024 10:00:00", "Binance", "Staking", "", "", "ADA", "1"),
                                           bpLine("03.06.2024 10:00:00", "Binance", "Trade", "ADA", "10", "BTC", "0.001", "ADA", "1")});
    CHECK(plain->getTaxRows().size() == 3);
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

void testSmallRules() {
    SECTION("tax: with the 2022 option a swap of coins bought since 2021-03 needs no price and is no sale");
    const auto swap = rowsOf({bpLine("01.06.2021 10:00:00", "Wallet", "Trade", "EUR", "100", "SOL", "1"),
                              bpLine("01.02.2022 10:00:00", "Wallet", "Trade", "SOL", "1", "ADA", "50")});
    Lines lines = Tax::compute(swap, "", {}, {2022});
    CHECK(!any(lines, "TW;NOPRICE;SOL;"));
    CHECK(!any(lines, "TW;INCOMPLETE;2022;"));
    CHECK(!any(lines, "TI;SELL:2022;"));
    CHECK(any(lines, "TW;OPT2022ON;2022;1"));
    // Without it the swap is a sale and needs its price.
    lines = Tax::compute(swap, "");
    CHECK(any(lines, "TW;NOPRICE;SOL;2022-02-01"));
    CHECK(any(lines, "TI;SELL:2022;"));
    // Alt coins in it are still sold at the market value.
    const auto alt = rowsOf({bpLine("01.01.2021 10:00:00", "Wallet", "Trade", "EUR", "100", "SOL", "1"),
                             bpLine("01.02.2022 10:00:00", "Wallet", "Trade", "SOL", "1", "ADA", "50")});
    CHECK(any(Tax::compute(alt, "", {}, {2022}), "TW;NOPRICE;SOL;2022-02-01"));

    SECTION("tax: a missing exchange rate names the row behind it");
    const auto usd = rowsOf({bpLine("01.05.2021 10:00:00", "Wallet", "Trade", "USD", "100", "SOL", "1")});
    lines = Tax::compute(usd, "");
    CHECK(any(lines, "TW;NOPRICE;USD;2021-05-01"));
    CHECK(any(lines, "TI;NOPRICE;" + std::to_string(usd.front().getTransactionId())));

    SECTION("tax: a sale beyond the known buys is noted on the year's filing amounts");
    const auto beyond = rowsOf({bpLine("01.06.2024 10:00:00", "Wallet", "Trade", "EUR", "100", "ETH", "1"),
                                bpLine("01.07.2024 10:00:00", "Wallet", "Trade", "ETH", "2", "EUR", "400")});
    lines = Tax::compute(beyond, "");
    CHECK(any(lines, "TW;UNCOVEREDIN;2024;1"));
    CHECK(any(E1kv::compute(lines), "KN;2024;UNCOVERED;1"));

    SECTION("tax: a year's missing prices name their own rows, also the ones behind a later gain");
    const auto two = rowsOf({bpLine("01.05.2021 10:00:00", "Wallet", "Deposit", "", "", "SOL", "1"),
                             bpLine("01.05.2023 10:00:00", "Wallet", "Deposit", "", "", "ADA", "1"),
                             bpLine("01.06.2024 10:00:00", "Wallet", "Trade", "SOL", "1", "EUR", "50")});
    lines = Tax::compute(two, "");
    const std::string first = std::to_string(two[0].getTransactionId()), second = std::to_string(two[1].getTransactionId());
    CHECK(lineOf(lines, "TI;NOPRICE:2021;") == "TI;NOPRICE:2021;" + first);
    CHECK(lineOf(lines, "TI;NOPRICE:2023;") == "TI;NOPRICE:2023;" + second);
    CHECK(lineOf(lines, "TI;NOPRICE:2024;") == "TI;NOPRICE:2024;" + first);

    SECTION("income: shares sold beyond the known buys do not eat a later buy");
    const std::string isin = "IE00B4L5Y983";
    auto share = [&](int year, long double qty) {
        TransactionStruct s = usd.front().getTransactionData().getTransactionStruct();
        s.transactionId = year;
        s.transactionDate.tm_year = year - 1900;
        s.currencyType = isin;
        s.toCurrencyType = "";
        s.toAmount = 0;
        s.amount = qty;
        s.nativeAmount = qty * 10;
        s.transactionType = crypto_purchase;
        s.transactionHash = "tr:" + std::to_string(year);
        s.source = RowSourceTag::kTradeRepublic;
        BaseTransaction tx;
        tx.setTransactionData(s);
        return tx;
    };
    const auto held = Tax::income({share(2024, -10), share(2025, 10)}, "").held;
    CHECK(held.count(isin) == 1 && std::fabs(held.at(isin) - 10) < 1e-9);
}

} // namespace

void testAustrianDay() {
    SECTION("tax: Vienna's clock, both changes of the hour");
    const auto vienna = [](const char *utc) {
        const std::tm t = DateUtil::viennaFromUtc(TimestampConverter::stringToTm(utc));
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s %02d:%02d", DateUtil::isoDay(DateUtil::epochDay(t)).c_str(), t.tm_hour, t.tm_min);
        return std::string(buf);
    };
    CHECK(vienna("2024-12-31 23:30:00") == "2025-01-01 00:30");
    CHECK(vienna("2024-12-31 22:59:00") == "2024-12-31 23:59");
    CHECK(vienna("2024-03-31 00:59:00") == "2024-03-31 01:59");
    CHECK(vienna("2024-03-31 01:00:00") == "2024-03-31 03:00");
    CHECK(vienna("2024-10-27 00:59:00") == "2024-10-27 02:59");
    CHECK(vienna("2024-10-27 01:00:00") == "2024-10-27 02:00");
    CHECK(vienna("2024-02-28 23:30:00") == "2024-02-29 00:30");
    CHECK(vienna("2022-05-29 22:00:00") == "2022-05-30 00:00");

    SECTION("tax: a sale half an hour into the Austrian new year belongs to the new year");
    const auto late = rowsOf({bpLine("01.06.2024 10:00:00", "Wallet", "Trade", "EUR", "1000", "ETH", "1"),
                              bpLine("31.12.2024 23:30:00", "Wallet", "Trade", "ETH", "1", "EUR", "3000")});
    auto lines = Tax::compute(late, "");
    CHECK(any(lines, "TY;2025;"));
    CHECK(!any(lines, "TY;2024;"));
    CHECK(any(lines, "TD;2025-01-01;ETH;"));

    SECTION("tax: the new rules start at midnight in Vienna");
    // Bought 2021-06, sold 1.3.2022 00:30 in Vienna: taxed at 27.5 %, no speculation income.
    const auto cut = rowsOf({bpLine("01.06.2021 10:00:00", "Wallet", "Trade", "EUR", "1000", "ETH", "1"),
                             bpLine("28.02.2022 23:30:00", "Wallet", "Trade", "ETH", "1", "EUR", "3000")});
    lines = Tax::compute(cut, "");
    CHECK_NEAR(fieldOf(lines, "TY;2022;", 2), 2000.0, 1e-9);

    SECTION("tax: prices stay on the UTC day the price sources close, their gap counts in the tax year");
    const auto swap = rowsOf({bpLine("01.06.2024 10:00:00", "Wallet", "Deposit", "", "", "BTC", "1"),
                              bpLine("31.12.2024 23:30:00", "Wallet", "Deposit", "", "", "ETH", "1")});
    const auto needs = Tax::needs(swap);
    CHECK(std::find(needs.begin(), needs.end(), "PX;ETH;2024-12-31") != needs.end());
    lines = Tax::compute(swap, "PX;BTC;2024-06-01;60000");
    CHECK(any(lines, "TW;NOPRICE;ETH;2024-12-31"));
    CHECK(any(lines, "TW;INCOMPLETE;2025;1"));
    CHECK(!any(lines, "TW;INCOMPLETE;2024;"));

    SECTION("tax: a mark still finds its row by the time the row shows");
    const std::vector<Tax::Received> payment{{"ETH", "2024-12-31 23:30", 1.0, false, -1, ""}};
    lines = Tax::compute(swap, "PX;BTC;2024-06-01;60000|PX;ETH;2024-12-31;3000", {}, {}, payment);
    CHECK_NEAR(fieldOf(lines, "TOI;2025;", 2), 3000.0, 1e-9);

    SECTION("tax: a row the user typed keeps its day");
    TransactionStruct typed = late[1].getTransactionData().getTransactionStruct();
    typed.transactionHash = "manual:1";
    typed.source = RowSourceTag::kManual;
    BaseTransaction manual;
    manual.setTransactionData(typed);
    lines = Tax::compute({manual}, "");
    CHECK(any(lines, "TD;2024-12-31;ETH;"));
}

void testSelfSwap() {
    SECTION("tax: a coin swapped into itself (Kraken's staked ETH2.S) keeps its days and cost, no sale");
    TransactionParser kraken({loadFixture("kraken_trades.csv").front(),
                              R"("T1","O1","XETHZEUR","2020-03-01 10:00:00","buy","limit",200.0,400.0,0.0,2.0,0.0,"x","L1")",
                              R"("T2","O2","ETH2.SETH","2024-03-02 10:00:00","sell","limit",1.0,2.0,0.0,2.0,0.0,"x","L2")",
                              R"("T3","O3","XETHZEUR","2024-04-02 10:00:00","sell","limit",3000.0,6000.0,0.0,2.0,0.0,"x","L3")"});
    kraken.parseFromCsv(Mode::Kraken);
    CHECK(kraken.getFailedLines() == 0);
    const auto old = kraken.getTransactions();
    CHECK(old.size() == 3);
    CHECK(Tax::needs(old).empty());
    Lines lines = Tax::compute(old, "PX;ETH;2024-03-02;2500");
    CHECK(!any(lines, "TD;2024-03-02"));
    // The coins of 2020 were sold: tax-free proceeds.
    CHECK(lineOf(lines, "TD;2024-04-02").find(";ALT") != std::string::npos);
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 0.0, 1e-9);
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 4), 6000.0, 1e-9);

    SECTION("tax: a coin swapped into itself in the old regime is no sale either");
    const auto before = rowsOf({bpLine("01.06.2021 10:00:00", "Kraken", "Trade", "EUR", "1000", "ETH", "1"),
                                bpLine("01.09.2021 10:00:00", "Kraken", "Trade", "ETH", "1", "ETH", "1")});
    CHECK(Tax::needs(before).empty());
    CHECK(!any(Tax::compute(before, "PX;ETH;2021-09-01;3000"), "TD;2021"));

    SECTION("tax: what a swap into itself lost was its fee, what it gained came for free");
    const auto fee = rowsOf({bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "1000", "ETH", "10"),
                             bpLine("01.07.2023 10:00:00", "Kraken", "Trade", "ETH", "10", "ETH", "9"),
                             bpLine("01.03.2024 10:00:00", "Kraken", "Trade", "ETH", "9", "EUR", "2000")});
    lines = Tax::compute(fee, "");
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 1100.0, 1e-9);
    CHECK(!any(lines, "TW;UNCOVERED"));
    const auto more = rowsOf({bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "1000", "ETH", "10"),
                              bpLine("01.07.2023 10:00:00", "Kraken", "Trade", "ETH", "10", "ETH", "11"),
                              bpLine("01.03.2024 10:00:00", "Kraken", "Trade", "ETH", "11", "EUR", "2000")});
    lines = Tax::compute(more, "");
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 1000.0, 1e-9);
    CHECK(!any(lines, "TW;UNCOVERED"));
}

//! A BlockPit merger as Bitpanda books it: the deposit first, both legs in one second.
Lines mergerOf(const char *date, const char *from, const char *out, const char *to, const char *in,
               const char *account = "Bitpanda") {
    return {bpLine(date, account, "Deposit", "", "", to, in, "", "", "Merger Crypto"),
            bpLine(date, account, "Withdrawal", from, out, "", "", "", "", "Merger Crypto")};
}

void testSelfMerger() {
    const auto with = [](Lines rows, const std::vector<Lines> &more) {
        for (const auto &lines: more) rows.insert(rows.end(), lines.begin(), lines.end());
        return rows;
    };
    const Lines bought{bpLine("01.03.2020 10:00:00", "Bitpanda", "Trade", "EUR", "400", "ETH", "2")};
    const Lines sold{bpLine("02.04.2024 10:00:00", "Bitpanda", "Trade", "ETH", "2", "EUR", "6000")};

    SECTION("tax: a merger of a coin into itself keeps its days and cost, no sale");
    const Lines data = with(bought, {mergerOf("02.03.2024 10:00:00", "ETH", "2", "ETH", "2"), sold});
    const auto old = rowsOf(data);
    CHECK(old.size() == 4);
    CHECK(Tax::needs(old).empty());
    Lines lines = Tax::compute(old, "PX;ETH;2024-03-02;2500");
    CHECK(!any(lines, "TD;2024-03-02"));
    CHECK(lineOf(lines, "TD;2024-04-02").find(";ALT") != std::string::npos);
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 0.0, 1e-9);
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 4), 6000.0, 1e-9);
    CHECK(any(lines, "TI;MOVE:2024;"));

    SECTION("money spent: a merger of a coin into itself moves no cost");
    Lines held{blockPitHeader()};
    held.insert(held.end(), data.begin(), data.end() - 1);
    const auto tm = buildTmFromBlockPitLines(held);
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("ETH").getMoneySpent()), 400.0, 1e-9);
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("ETH").getBalance()), 2.0, 1e-9);

    SECTION("tax: a merger of a coin into itself in the old regime is no sale either");
    const auto before = rowsOf(with({bpLine("01.06.2021 10:00:00", "Bitpanda", "Trade", "EUR", "1000", "ETH", "1")},
                                    {mergerOf("01.09.2021 10:00:00", "ETH", "1", "ETH", "1")}));
    CHECK(Tax::needs(before).empty());
    CHECK(!any(Tax::compute(before, "PX;ETH;2021-09-01;3000"), "TD;2021"));

    SECTION("tax: what such a merger lost was its fee, what it gained came for free");
    const Lines ten{bpLine("01.06.2023 10:00:00", "Bitpanda", "Trade", "EUR", "1000", "ETH", "10")};
    lines = Tax::compute(rowsOf(with(ten, {mergerOf("01.07.2023 10:00:00", "ETH", "10", "ETH", "9"),
                                           {bpLine("01.03.2024 10:00:00", "Bitpanda", "Trade", "ETH", "9", "EUR", "2000")}})),
                         "");
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 1100.0, 1e-9);
    CHECK(!any(lines, "TW;UNCOVERED"));
    lines = Tax::compute(rowsOf(with(ten, {mergerOf("01.07.2023 10:00:00", "ETH", "10", "ETH", "11"),
                                           {bpLine("01.03.2024 10:00:00", "Bitpanda", "Trade", "ETH", "11", "EUR", "2000")}})),
                         "");
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 1000.0, 1e-9);
    CHECK(!any(lines, "TW;UNCOVERED"));

    SECTION("tax: a real merger of the same second keeps its own cost beside one into itself");
    lines = Tax::compute(rowsOf(with(ten, {{bpLine("01.06.2023 11:00:00", "Bitpanda", "Trade", "EUR", "100", "OBT", "10")},
                                           mergerOf("01.07.2023 10:00:00", "ETH", "10", "ETH", "9"),
                                           mergerOf("01.07.2023 10:00:00", "OBT", "10", "OOB", "50"),
                                           {bpLine("01.03.2024 10:00:00", "Bitpanda", "Trade", "OOB", "50", "EUR", "300")}})),
                         "");
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 200.0, 1e-9);

    SECTION("tax: a merger that turns only a part into another coin stays a swap");
    lines = Tax::compute(rowsOf(with(ten, {mergerOf("01.07.2023 10:00:00", "ETH", "10", "ETH", "5"),
                                           {bpLine("01.07.2023 10:00:00", "Bitpanda", "Deposit", "", "", "OOB", "50", "", "",
                                                   "Merger Crypto"),
                                            bpLine("01.03.2024 10:00:00", "Bitpanda", "Trade", "OOB", "50", "EUR", "800")}})),
                         "");
    CHECK_NEAR(fieldOf(lines, "TY;2024;", 2), 300.0, 1e-9);
}

void testTaxRules() {
    testSmallRules();
    testAustrianDay();
    testThirdCoinFee();
    testMarks();
    testNearestMove();
    testSelfSwap();
    testSelfMerger();
    testFreeShares();
    testDomesticFund();
}
