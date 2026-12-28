// The tax pass and the E1kv against the letter of the law: when a broker
// withholds, what a fee may do, which asset goes where on the form, and when
// "nothing to declare" may be said.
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

bool has(const Lines &lines, const std::string &line) { return std::find(lines.begin(), lines.end(), line) != lines.end(); }

//! The [field]-th field of the first line that starts with [prefix].
double fieldOf(const Lines &lines, const std::string &prefix, size_t field) {
    for (const auto &l: lines) {
        if (l.rfind(prefix, 0) != 0) continue;
        const auto f = TextUtil::splitRaw(l, ';');
        return field < f.size() ? std::strtod(f[field].c_str(), nullptr) : -1e18;
    }
    return -1e18;
}

//! A Trade Republic row ([hash] "trs:" = the statement, "trc:x" = the export).
BaseTransaction trRow(int id, const char *when, const std::string &currency, double amount, double native, const char *kind,
                      const std::string &hash, const std::string &description = "") {
    TransactionStruct s;
    s.transactionId = id;
    s.transactionDate = TimestampConverter::stringToTm(when);
    s.currencyType = currency;
    s.amount = amount;
    s.nativeAmount = native;
    if (std::string(kind) == "crypto_viban_exchange") {
        s.toCurrencyType = "EUR";
        s.toAmount = std::fabs(native);
    }
    s.transactionTypeString = kind;
    s.transactionType = ttConverter(kind);
    s.transactionHash = hash;
    s.notes = "EUR";
    s.description = description;
    BaseTransaction tx;
    tx.setTransactionData(s);
    return tx;
}

MappedCsv::Profile securities() {
    MappedCsv::Profile p;
    p.id = "u-law";
    p.name = "Depot";
    p.delimiter = ';';
    p.columns = {{"date", "Date"}, {"kind", "Type"}, {"isin", "ISIN"}, {"quantity", "Quantity"}, {"amount", "Amount"},
                 {"name", "Name"}};
    p.kinds = {{"Buy", MappedCsv::Kind::Buy}, {"Sell", MappedCsv::Kind::Sell}};
    p.dateFormat = "auto";
    p.target = MappedCsv::Target::Securities;
    p.bookCash = true;
    return p;
}

std::vector<BaseTransaction> depotRows(Lines rows) {
    rows.insert(rows.begin(), "Date;Type;ISIN;Quantity;Amount;Name");
    TransactionManager tm;
    CHECK(tm.importMapped(rows, securities()) == rows.size() - 1);
    return tm.getTransactions();
}

void testBrokerSwitchDay() {
    SECTION("tax law: Trade Republic withholds from 24 April 2025, not from January");
    const std::string fund = "IE00B4L5Y983";
    const std::vector<BaseTransaction> rows{
            trRow(1, "2025-01-02 10:00:00", fund, 10, 1000, "crypto_purchase", "trc:a"),
            trRow(2, "2025-01-16 10:00:00", fund, -5, -508, "crypto_viban_exchange", "trc:b"),
            trRow(3, "2025-02-01 10:00:00", "EUR", 4, 0, "Trade Republic Zinsen (brutto)", "trc:c"),
            trRow(4, "2025-04-23 10:00:00", "EUR", 7.5, 0, "Trade Republic Zinsen", "trs:"),
            trRow(5, "2025-04-24 10:00:00", "EUR", 7.5, 0, "Trade Republic Zinsen", "trs:"),
            trRow(6, "2025-07-16 10:00:00", fund, -5, -520, "crypto_viban_exchange", "trc:d"),
            trRow(7, "2025-07-16 10:00:00", "EUR", -5.5, -5.5, "Trade Republic Steuern", "trc:d")};
    const auto form = E1kv::compute(Tax::compute(rows, "", {}, {}, {}, 2026));
    CHECK(has(form, "KZ;2025;994;8.00;SSELL:2025"));
    CHECK(has(form, "KZ;2025;861;11.50;INT:2025"));   // 4 + 7.50, nothing withheld yet
    CHECK(has(form, "KZ;2025;981;20.00;SSELL:2025"));
    CHECK(has(form, "KZ;2025;860;10.00;INT:2025"));   // 7.50 net of 25 %
    CHECK(has(form, "KZ;2025;899;8.00;TAXPAID:2025"));
}

void testNothingToDeclare() {
    SECTION("e1kv law: nothing to declare only when the year is known in full and no loss could bring tax back");
    CHECK(!any(E1kv::compute({"TK;2024;F;5;0;0;0;0;0;0", "TW;DEEMED;2024;0"}), "KN;2024;FREIGRENZE"));
    CHECK(!any(E1kv::compute({"TY;2024;5;0;0;5;1.375;1;0", "TW;INCOMPLETE;2024;2"}), "KN;2024;FREIGRENZE"));
    CHECK(!any(E1kv::compute({"TY;2024;5;0;0;5;1.375;1;0", "TW;UNPAIREDIN;2024;1"}), "KN;2024;FREIGRENZE"));
    // 22 EUR is the limit of all capital income, the withheld part included.
    CHECK(!any(E1kv::compute({"TK;2025;F;5;0;0;0;0;0;0", "TK;2025;D;100;0;0;0;0;0;27.5"}), "KN;2025;FREIGRENZE"));
    CHECK(has(E1kv::compute({"TK;2025;F;5;0;0;0;0;0;0", "TK;2025;D;10;0;0;0;0;0;2.75"}), "KN;2025;FREIGRENZE;15.00"));
    const auto loss = E1kv::compute({"TK;2025;F;0;500;0;0;0;0;0", "TK;2025;D;1000;0;0;0;0;0;275"});
    CHECK(!any(loss, "KN;2025;FREIGRENZE"));
    CHECK(has(loss, "KN;2025;LOSS_OFFSET;500.00"));
    CHECK(!any(E1kv::compute({"TK;2025;F;0;500;0;0;0;0;0"}), "KN;2025;LOSS_OFFSET"));

    SECTION("e1kv law: the KESt on bank interest is named, a loss offset leaves it out");
    CHECK(has(E1kv::compute({"TK;2025;D;80;0;0;0;10;0;24.5"}), "KN;2025;WITHHELD;2.50"));
    CHECK(has(E1kv::compute({"TK;2025;D;80;0;0;0;0;0;22"}), "KN;2025;WITHHELD;-"));
}

void testForeignCredit() {
    SECTION("e1kv law: no credit of foreign tax on income a loss used up");
    CHECK(!any(E1kv::compute({"TK;2024;F;0;1000;100;0;0;0;0"}, {{2024, 15.0}}), "KZ;2024;998"));
    // 100 of dividends, 60 of losses left after the gains: 40 stay taxed.
    const auto part = E1kv::compute({"TK;2024;F;20;80;100;0;0;0;0"}, {{2024, 15.0}});
    CHECK(has(part, "KZ;2024;998;6.00;-"));
    CHECK(has(part, "KN;2024;WHT_LOSS;15.00"));
    SECTION("e1kv law: the foreign tax of a fund that pays nothing out is creditable too");
    CHECK(has(E1kv::compute({"TK;2024;F;0;0;0;0;0;100;0"}, {{2024, 3.0}}), "KZ;2024;998;3.00;-"));
}

void testLimitCountsEveryIncome() {
    SECTION("e1kv law: each kind of income counts toward the 22 EUR, just below and just above");
    const auto free = [](const std::string &line) { return any(E1kv::compute({line}), "KN;2024;FREIGRENZE"); };
    // TK;<year>;F;gains;losses;dividends;funds;interest;deemed;withheld
    for (const std::string fields: {"X;0;0;0;0;0", "0;0;X;0;0;0", "0;0;0;X;0;0", "0;0;0;0;X;0", "0;0;0;0;0;X"}) {
        const auto with = [&](const std::string &eur) {
            std::string line = "TK;2024;F;" + fields + ";0";
            return line.replace(line.find('X'), 1, eur);
        };
        CHECK(free(with("21.90")));
        CHECK(!free(with("22.10")));
    }
    CHECK(free("TY;2024;21.9;0;0;21.9;6.02;1;0"));
    CHECK(!free("TY;2024;22.1;0;0;22.1;6.08;1;0"));

    SECTION("e1kv law: the credit inside withheld dividends stops at 15 % of them");
    const auto capped = E1kv::compute({"TK;2025;D;0;0;100;0;0;0;27.5;0;0;100"}, {{2025, 40.0}});
    CHECK(has(capped, "KZ;2025;984;15.00;-"));
    CHECK(has(capped, "KZ;2025;899;12.50;TAXPAID:2025"));
}

void testLotsAcrossOwnWallets() {
    SECTION("tax law: a coin moved to an own wallet takes its cost along");
    // Each integration is its own wallet; neither withholds.
    const auto row = [](const char *ts, const char *where, const char *label, const char *out, const char *outQty, const char *in,
                        const char *inQty) {
        return bpLine(ts, where, label, out, outQty, in, inQty, "", "", "", "", "API", where);
    };
    const auto compute = [](const Lines &rows) {
        Lines data{blockPitHeader()};
        data.insert(data.end(), rows.begin(), rows.end());
        return Tax::compute(buildTmFromBlockPitLines(data)->getTaxRows(), "");
    };
    const Lines moved{
            row("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "2"),
            row("02.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "1", "", ""),
            row("02.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "1"),
            row("01.06.2024 10:00:00", "Ledger", "Trade", "ETH", "1", "EUR", "80"),
            row("02.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "120")};
    const auto lines = compute(moved);
    CHECK(has(lines, "TD;2024-06-01;ETH;1;80;50;30;NEU"));
    CHECK(has(lines, "TD;2024-06-02;ETH;1;120;50;70;NEU"));
    CHECK(!any(lines, "TW;UNCOVERED"));

    SECTION("tax law: a partly moved old coin splits its cost, both halves stay tax-free");
    const auto old = compute({
            row("01.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "2"),
            row("02.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "0.5", "", ""),
            row("02.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "0.5"),
            row("01.06.2024 10:00:00", "Ledger", "Trade", "ETH", "0.5", "EUR", "80"),
            row("02.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1.5", "EUR", "120")});
    CHECK(has(old, "TD;2024-06-01;ETH;0.5;80;25;55;ALT"));
    CHECK(has(old, "TD;2024-06-02;ETH;1.5;120;75;45;ALT"));

    SECTION("tax law: a speculation sale of another quantity than one keeps the whole gain");
    const auto spec = compute({
            row("01.03.2021 10:00:00", "Kraken", "Trade", "EUR", "300", "ETH", "3"),
            row("01.06.2021 10:00:00", "Kraken", "Trade", "ETH", "2", "EUR", "500")});
    CHECK_NEAR(fieldOf(spec, "TY;2021;", 9), 300.0, 1e-6);
}

//! A lot row of one exchange account or wallet ([where] is its own pool).
std::string lotRow(const char *ts, const char *where, const char *label, const char *out, const char *outQty, const char *in,
                   const char *inQty) {
    return bpLine(ts, where, label, out, outQty, in, inQty, "", "", "", "", "API", where);
}

Lines lotTax(const Lines &rows, const std::string &prices = "", const std::set<int> &neuFirst = {}) {
    Lines data{blockPitHeader()};
    data.insert(data.end(), rows.begin(), rows.end());
    return Tax::compute(buildTmFromBlockPitLines(data)->getTaxRows(), prices, {}, {}, {}, 0, neuFirst);
}

void testLotsOfSeveralWallets() {
    SECTION("tax law: a sale larger than its wallet takes old coins and their cost from the other one");
    const auto old = lotTax({lotRow("01.06.2020 10:00:00", "Kraken", "Trade", "EUR", "50", "ETH", "1"),
                             lotRow("02.06.2020 10:00:00", "Ledger", "Trade", "EUR", "30", "ETH", "1"),
                             lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "2", "EUR", "200")});
    CHECK(has(old, "TD;2024-06-01;ETH;2;200;80;120;ALT"));
    CHECK(!any(old, "TW;UNCOVERED"));

    SECTION("tax law: the same for coins held at most a year under the old rule");
    const auto spec = lotTax({lotRow("01.02.2021 10:00:00", "Kraken", "Trade", "EUR", "50", "ETH", "1"),
                              lotRow("02.02.2021 10:00:00", "Ledger", "Trade", "EUR", "30", "ETH", "1"),
                              lotRow("01.06.2021 10:00:00", "Kraken", "Trade", "ETH", "2", "EUR", "200")});
    CHECK(has(spec, "TD;2021-06-01;ETH;2;200;80;120;SPEC"));

    SECTION("tax law: a missing purchase rate marks the year of the sale, wherever the coin lay");
    const std::string sale = lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "2", "EUR", "200");
    const Lines two{lotRow("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "50", "ETH", "1"),
                    lotRow("02.06.2023 10:00:00", "Ledger", "Trade", "USD", "30", "ETH", "1"), sale};
    CHECK(has(lotTax(two), "TW;INCOMPLETE;2024;1"));
    CHECK(!any(lotTax(two, "FX;USD;2023-06-02;0.9"), "TW;INCOMPLETE"));
    // Moved before the sale: the mark travels with the coin.
    const auto moved = lotTax({lotRow("01.06.2022 10:00:00", "Kraken", "Trade", "USD", "50", "ETH", "1"),
                               lotRow("02.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "1", "", ""),
                               lotRow("02.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "1"),
                               lotRow("01.06.2024 10:00:00", "Ledger", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(has(moved, "TW;INCOMPLETE;2024;1"));
    // Everything sold: a later purchase starts without the mark.
    const auto again = lotTax({lotRow("01.06.2022 10:00:00", "Kraken", "Trade", "USD", "50", "ETH", "1"),
                               lotRow("01.09.2022 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "60"),
                               lotRow("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "70", "ETH", "1"),
                               lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(has(again, "TW;INCOMPLETE;2022;1"));
    CHECK(!has(again, "TW;INCOMPLETE;2024;1"));
    CHECK(has(again, "TD;2024-06-01;ETH;1;200;70;130;NEU"));
    // The same when the last coins were moved away.
    const auto left = lotTax({lotRow("01.06.2022 10:00:00", "Kraken", "Trade", "USD", "50", "ETH", "1"),
                              lotRow("02.06.2022 10:00:00", "Kraken", "Withdrawal", "ETH", "1", "", ""),
                              lotRow("02.06.2022 10:05:00", "Ledger", "Deposit", "", "", "ETH", "1"),
                              lotRow("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "70", "ETH", "1"),
                              lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(!has(left, "TW;INCOMPLETE;2024;1"));
    // A coin held at most a year under the old rule carries its mark too.
    const auto specUnpriced = lotTax({lotRow("01.12.2020 10:00:00", "Kraken", "Trade", "USD", "50", "ETH", "1"),
                                      lotRow("01.06.2021 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(has(specUnpriced, "TW;INCOMPLETE;2021;1"));
}

void testLotsOfSeveralPurchases() {
    SECTION("tax law: a move over several old purchases takes the oldest first and splits the last");
    const auto old = lotTax({lotRow("01.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                             lotRow("01.07.2020 10:00:00", "Kraken", "Trade", "EUR", "300", "ETH", "1"),
                             lotRow("02.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "1.5", "", ""),
                             lotRow("02.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "1.5"),
                             lotRow("01.06.2024 10:00:00", "Ledger", "Trade", "ETH", "1.5", "EUR", "600"),
                             lotRow("02.06.2024 10:00:00", "Kraken", "Trade", "ETH", "0.5", "EUR", "200")});
    CHECK(has(old, "TD;2024-06-01;ETH;1.5;600;250;350;ALT"));
    CHECK(has(old, "TD;2024-06-02;ETH;0.5;200;150;50;ALT"));

    SECTION("tax law: a partly moved new coin takes its share of the average cost");
    const auto neu = lotTax({lotRow("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "2"),
                             lotRow("02.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "0.5", "", ""),
                             lotRow("02.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "0.5"),
                             lotRow("01.06.2024 10:00:00", "Ledger", "Trade", "ETH", "0.5", "EUR", "80"),
                             lotRow("02.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1.5", "EUR", "120")});
    CHECK(has(neu, "TD;2024-06-01;ETH;0.5;80;25;55;NEU"));
    CHECK(has(neu, "TD;2024-06-02;ETH;1.5;120;75;45;NEU"));

    SECTION("tax law: a move stops at its quantity, the rest of the last purchase stays behind");
    // Kraken 2 for 400, Ledger 1 for 800. 1.5 moved: Kraken keeps 0.5 for 100, Ledger holds 2.5 for 1100.
    const auto rest = lotTax({lotRow("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                              lotRow("02.06.2023 10:00:00", "Kraken", "Trade", "EUR", "300", "ETH", "1"),
                              lotRow("03.06.2023 10:00:00", "Ledger", "Trade", "EUR", "800", "ETH", "1"),
                              lotRow("04.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "1.5", "", ""),
                              lotRow("04.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "1.5"),
                              lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "0.5", "EUR", "300"),
                              lotRow("02.06.2024 10:00:00", "Ledger", "Trade", "ETH", "2.5", "EUR", "1500")});
    CHECK(has(rest, "TD;2024-06-01;ETH;0.5;300;100;200;NEU"));
    CHECK(has(rest, "TD;2024-06-02;ETH;2.5;1500;1100;400;NEU"));

    SECTION("tax law: two purchases of one day leave in the order they came");
    const auto day = lotTax({lotRow("01.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                             lotRow("01.06.2020 12:00:00", "Kraken", "Trade", "EUR", "300", "ETH", "1"),
                             lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "400")});
    CHECK(has(day, "TD;2024-06-01;ETH;1;400;100;300;ALT"));

    SECTION("tax law: new coins first, then the old ones when the new do not reach");
    const auto first = lotTax({lotRow("01.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                               lotRow("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "300", "ETH", "1"),
                               lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1.5", "EUR", "600")}, "", {2024});
    CHECK(has(first, "TD;2024-06-01;ETH;1;400;300;100;NEU"));
    CHECK(has(first, "TD;2024-06-01;ETH;0.5;200;50;150;ALT"));
}

void testLotBoundaryDays() {
    SECTION("tax law: a coin bought on 1 March 2021 is new, one of 28 February old");
    const auto lines = lotTax({lotRow("28.02.2021 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                               lotRow("01.03.2021 10:00:00", "Ledger", "Trade", "EUR", "100", "ETH", "1"),
                               lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200"),
                               lotRow("02.06.2024 10:00:00", "Ledger", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(has(lines, "TD;2024-06-01;ETH;1;200;100;100;ALT"));
    CHECK(has(lines, "TD;2024-06-02;ETH;1;200;100;100;NEU"));

    SECTION("tax law: the old rule taxes a sale up to one year after the purchase, a day later it is free");
    const auto year = lotTax({lotRow("10.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                              lotRow("10.06.2021 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(has(year, "TD;2021-06-10;ETH;1;200;100;100;SPEC"));
    const auto later = lotTax({lotRow("09.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                               lotRow("10.06.2021 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200")});
    CHECK(has(later, "TD;2021-06-10;ETH;1;200;100;100;ALT"));
}

void testAssetKinds() {
    SECTION("tax law: an Irish share is no fund, a German fund is one, a certificate is a derivative");
    const auto share = Tax::compute(depotRows({"2023-01-10;Buy;IE000S9YS762;1;300.00;Linde plc"}), "", {}, {}, {}, 2025);
    CHECK(!any(share, "TW;DEEMED") && !any(share, "TDF;"));
    const auto fund = Tax::compute(depotRows({"2023-01-10;Buy;DE0005933931;1;100.00;iShares Core DAX UCITS ETF (DE)"}), "",
                                   {}, {}, {}, 2025);
    CHECK(has(fund, "TDF;2023;DE0005933931;-"));
    const auto warrant = E1kv::compute(Tax::compute(
            depotRows({"2024-01-10;Buy;DE000HD0AB12;10;100.00;Turbo Long DAX", "2024-02-10;Sell;DE000HD0AB12;5;80.00;Turbo Long DAX",
                       "2024-03-10;Sell;DE000HD0AB12;5;40.00;Turbo Long DAX"}), ""));
    CHECK(has(warrant, "KZ;2024;995;30.00;SSELL:2024"));
    CHECK(has(warrant, "KZ;2024;896;10.00;SSELL:2024"));
    CHECK(!any(warrant, "KZ;2024;994") && !any(warrant, "KZ;2024;892"));

    SECTION("tax law: an ETF named by its Irish umbrella company is a fund, the company itself a share");
    const auto kindOf = [](const std::string &isin, const std::string &name) {
        return Tax::assetKinds(depotRows({"2023-01-10;Buy;" + isin + ";1;100.00;" + name})).at(isin);
    };
    CHECK(kindOf("IE00B4L5Y983", "iShares III PLC - Core MSCI World") == Tax::AssetKind::Fund);
    CHECK(kindOf("IE00B4L5Y983", "Vanguard Funds PLC - FTSE All-World") == Tax::AssetKind::Fund);
    CHECK(kindOf("IE00B4L5Y983", "Xtrackers S&P 500 A") == Tax::AssetKind::Fund);
    CHECK(kindOf("IE00B4L5Y983", "Index S&P 500 Class A") == Tax::AssetKind::Fund);
    CHECK(kindOf("IE000S9YS762", "Linde plc") == Tax::AssetKind::Share);
    CHECK(kindOf("LU0088087324", "SES S.A.") == Tax::AssetKind::Share);
    CHECK(kindOf("LU0088087324", "SES S. A.") == Tax::AssetKind::Share);
    // A share whose company carries a fund house's name.
    CHECK(kindOf("FR0004125920", "Amundi SA") == Tax::AssetKind::Share);

    SECTION("tax law: shares bought before 2011 are sold first and tax-free");
    const auto old = Tax::compute(depotRows({"2009-01-10;Buy;US0378331005;10;100.00;Apple", "2020-01-10;Buy;US0378331005;10;500.00;Apple",
                                             "2024-01-10;Sell;US0378331005;15;1500.00;Apple"}), "");
    // 10 old ones free; of the 5 new ones 500 of proceeds against 250.
    CHECK_NEAR(fieldOf(old, "TS;2024;", 2), 250.0, 1e-9);
    CHECK(has(old, "TSD;2024-01-10;US0378331005;10;1000;100;900;ALT"));
    CHECK(has(old, "TSD;2024-01-10;US0378331005;5;500;250;250;994"));
    CHECK(!any(old, "TW;UNCOVERED"));
}

void testSaleKennzahl() {
    SECTION("tax law: a security sale names the Kennzahl its gain or loss goes into");
    const Lines rows{"2024-01-10;Buy;US0378331005;10;1000.00;Apple", "2024-02-10;Sell;US0378331005;4;500.00;Apple",
                     "2024-03-10;Sell;US0378331005;4;300.00;Apple", "2024-01-10;Buy;DE000HD0AB12;2;100.00;Knock-Out",
                     "2024-02-11;Sell;DE000HD0AB12;1;80.00;Knock-Out", "2024-03-11;Sell;DE000HD0AB12;1;20.00;Knock-Out"};
    const std::map<std::string, Tax::AssetKind> kinds{{"DE000HD0AB12", Tax::AssetKind::Derivative}};
    const auto own = Tax::compute(depotRows(rows), "", {}, {}, {}, 2025, {}, kinds);
    CHECK(has(own, "TSD;2024-02-10;US0378331005;4;500;400;100;994"));
    CHECK(has(own, "TSD;2024-03-10;US0378331005;4;300;400;-100;892"));
    CHECK(has(own, "TSD;2024-02-11;DE000HD0AB12;1;80;50;30;995"));
    CHECK(has(own, "TSD;2024-03-11;DE000HD0AB12;1;20;50;-30;896"));
    // The rows of a Kennzahl add up to it.
    const auto kv = E1kv::compute(own);
    CHECK(any(kv, "KZ;2024;994;100.00;") && any(kv, "KZ;2024;892;100.00;"));
    CHECK(any(kv, "KZ;2024;995;30.00;") && any(kv, "KZ;2024;896;30.00;"));
    CHECK(E1kv::securitySaleKennzahl(2025, true, false, 1.0) == 981 && E1kv::securitySaleKennzahl(2025, true, false, -1.0) == 891);
    CHECK(E1kv::securitySaleKennzahl(2025, true, true, 1.0) == 982 && E1kv::securitySaleKennzahl(2025, true, true, -1.0) == 895);
    // Before the first checked form there is no number to name.
    CHECK(E1kv::securitySaleKennzahl(2020, false, false, 1.0) == 0);
}

void testCryptoFees() {
    SECTION("tax law: a fee does not lower the gain of a coin sale (§ 20 Abs 2 EStG)");
    auto gainOf = [](const Lines &rows) {
        Lines data{blockPitHeader()};
        data.insert(data.end(), rows.begin(), rows.end());
        return fieldOf(Tax::compute(buildTmFromBlockPitLines(data)->getTaxRows(), ""), "TY;2024;", 2);
    };
    const std::string buy = bpLine("01.06.2023 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1", "EUR", "2");
    CHECK_NEAR(gainOf({buy, bpLine("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200", "EUR", "5")}), 98.0, 1e-6);
    // Paid in the coin sold: 0.8 sold for 160, 0.2 (worth 40) paid the fee.
    CHECK_NEAR(gainOf({buy, bpLine("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "0.8", "EUR", "160", "ETH", "0.2")}), 98.0, 1e-6);

    BaseTransaction bought, sold, inverse;
    bought.parseKraken("\"A\",\"B\",\"XETHZEUR\",\"2023-06-19 13:34:05\",\"buy\",\"limit\",100,100,2,1,0,\"\",\"L\"");
    sold.parseKraken("\"C\",\"D\",\"XETHZEUR\",\"2024-06-19 13:34:05\",\"sell\",\"limit\",200,200,5,1,0,\"\",\"L\"");
    CHECK_NEAR(fieldOf(Tax::compute({bought, sold}, ""), "TY;2024;", 2), 98.0, 1e-6);
    CHECK_NEAR(static_cast<double>(sold.getTransactionData().toAmount), 195.0, 1e-9);   // the cash that arrived
}

void testPlatformRewards() {
    SECTION("tax law: a reward on a coin nobody can stake is lending income, whatever its name");
    BaseTransaction::KrakenLedgerColumns c;
    CHECK(BaseTransaction::KrakenLedgerColumns::fromHeader(
            "\"txid\",\"refid\",\"time\",\"type\",\"subtype\",\"aclass\",\"asset\",\"amount\",\"fee\",\"balance\"", c));
    auto reward = [&](const char *asset) {
        BaseTransaction tx;
        CHECK(tx.parseKrakenLedger(std::string("\"T\",\"R\",\"2024-02-01 10:00:00\",\"earn\",\"reward\",\"currency\",\"") + asset +
                                           "\",0.5,0,0.5", c));
        return tx;
    };
    CHECK_NEAR(fieldOf(Tax::compute({reward("XBT.M")}, "PX;BTC;2024-02-01;40000"), "TY;2024;", 11), 20000.0, 1e-6);
    CHECK_NEAR(fieldOf(Tax::compute({reward("SOL.M")}, "PX;SOL;2024-02-01;100"), "TY;2024;", 11), 50.0, 1e-6);
    CHECK_NEAR(fieldOf(Tax::compute({reward("SOL.S")}, "PX;SOL;2024-02-01;100"), "TY;2024;", 11), 0.0, 1e-9);

    SECTION("tax law: coins earned for leaving CRO in the Supercharger are income on receipt");
    auto tm = buildTmFromCdcLines({"Timestamp (UTC),Transaction Description,Currency,Amount,To Currency,To Amount,Native Currency,"
                                   "Native Amount,Native Amount (in USD),Transaction Kind,Transaction Hash",
                                   "2023-02-01 10:00:00,Supercharger Reward,ETH,0.01,,,EUR,15.0,16.0,supercharger_reward_to_app_credited,"});
    CHECK_NEAR(fieldOf(Tax::compute(tm->getTransactions(), ""), "TY;2023;", 11), 15.0, 1e-9);
}

void testDeemedDay() {
    SECTION("tax law: a fund's deemed distribution counts on the day it was reported, for the units held then");
    const std::string fund = "IE00B4L5Y983";
    const auto rows = depotRows({"2023-01-10;Buy;" + fund + ";10;1000.00;World ETF", "2023-11-10;Sell;" + fund + ";10;1200.00;World ETF"});
    // Nothing entered: the year is flagged though the fund was sold before its end.
    const auto open = Tax::compute(rows, "", {}, {}, {}, 2025);
    CHECK(has(open, "TDF;2023;" + fund + ";-") && has(open, "TW;DEEMED;2023;0"));
    CHECK(!any(open, "TDF;2024"));
    // Reported in May: 50 of income, and 50 less gain in November.
    const auto held = Tax::compute(rows, "", {{{2023, fund}, Tax::Deemed(50.0, "2023-05-02")}}, {}, {}, 2025);
    CHECK(has(held, "TDF;2023;" + fund + ";50;2023-05-02"));
    CHECK(!any(held, "TW;DEEMED;2023"));
    CHECK_NEAR(fieldOf(held, "TS;2023;", 2), 150.0, 1e-9);
    CHECK_NEAR(fieldOf(held, "TS;2023;", 11), 50.0, 1e-9);
    // Reported in December, or 31 December without a day: no units, no income, said so.
    const auto late = Tax::compute(rows, "", {{{2023, fund}, Tax::Deemed(50.0, "2023-12-02")}}, {}, {}, 2025);
    CHECK(has(late, "TDF;2023;" + fund + ";50;2023-12-02;NOTHELD"));
    CHECK_NEAR(fieldOf(late, "TS;2023;", 2), 200.0, 1e-9);
    CHECK(has(Tax::compute(rows, "", {{{2023, fund}, 50.0}}, {}, {}, 2025), "TDF;2023;" + fund + ";50;-;NOTHELD"));
    // The day after the last trade, in the open year, still counts.
    const auto kept = depotRows({"2024-01-10;Buy;" + fund + ";10;1000.00;World ETF"});
    CHECK_NEAR(fieldOf(Tax::compute(kept, "", {{{2024, fund}, Tax::Deemed(30.0, "2024-06-03")}}, {}, {}, 2024), "TS;2024;", 11), 30.0, 1e-9);

    SECTION("tax law: a day the broker booked its own row for counts once");
    const std::vector<BaseTransaction> tr{
            trRow(1, "2025-06-01 10:00:00", fund, 10, 1000, "crypto_purchase", "trc:a", "World ETF"),
            trRow(2, "2025-08-01 10:00:00", "EUR", -2.75, 0, "Trade Republic Ertrag", "trc:b", "Dividend equivalent for ISIN " + fund)};
    const auto once = Tax::compute(tr, "", {{{2025, fund}, Tax::Deemed(10.0, "2025-08-01")}}, {}, {}, 2026);
    CHECK(has(once, "TDC;2025;" + fund + ";10"));
    CHECK_NEAR(fieldOf(once, "TS;2025;", 11), 10.0, 1e-9);
    CHECK(!any(once, "TW;DEEMED;2025"));   // bought after the switch: the broker withholds
}

void testDeemedAroundTheSwitch() {
    const std::string fund = "IE00B4L5Y983";
    const std::string text = "Dividend equivalent for ISIN " + fund;
    const auto bought = trRow(1, "2024-06-03 10:00:00", fund, 10, 1000, "crypto_purchase", "trc:a", "World ETF");
    const auto interest = trRow(2, "2025-02-01 10:00:00", "EUR", 0.13, 0, "Trade Republic Zinsen", "trc:b", "");

    SECTION("tax law: next year's broker row does not answer for a fund held before the broker withheld");
    const auto next = trRow(3, "2026-03-10 10:00:00", "EUR", -2.75, 0, "Trade Republic Ertrag", "trc:c", text);
    const auto open = Tax::compute({bought, interest, next}, "", {}, {}, {}, 2026);
    CHECK(has(open, "TDF;2025;" + fund + ";-") && has(open, "TW;DEEMED;2025;0"));
    CHECK(!any(E1kv::compute(open, {}), "KN;2025;FREIGRENZE"));
    const auto entered = Tax::compute({bought, interest, next}, "", {{{2025, fund}, 10.0}}, {}, {}, 2026);
    CHECK(has(entered, "TDF;2025;" + fund + ";10") && !any(entered, "TDC;2025"));
    CHECK_NEAR(fieldOf(entered, "TS;2025;", 11), 10.0, 1e-9);

    SECTION("tax law: the broker's row of the year itself answers, an entry without a day does not count beside it");
    const auto same = trRow(3, "2025-07-10 10:00:00", "EUR", -2.75, 0, "Trade Republic Ertrag", "trc:c", text);
    const auto sold = trRow(4, "2025-09-10 10:00:00", fund, -10, -1100, "crypto_viban_exchange", "trc:d", "World ETF");
    for (const auto &rows: {std::vector<BaseTransaction>{bought, same}, std::vector<BaseTransaction>{bought, same, sold}}) {
        const auto booked = Tax::compute(rows, "", {}, {}, {}, 2026);
        CHECK(!has(booked, "TDF;2025;" + fund + ";-") && !any(booked, "TW;DEEMED;2025"));
        const auto twice = Tax::compute(rows, "", {{{2025, fund}, 10.0}}, {}, {}, 2026);
        CHECK(has(twice, "TDC;2025;" + fund + ";10") && !any(twice, "TDF;2025"));
        CHECK_NEAR(fieldOf(twice, "TS;2025;", 11), 10.0, 1e-9);
    }

    SECTION("tax law: a dated entry of a security set to share does not count");
    const auto rows = depotRows({"2024-01-10;Buy;LU1778762911;1;100.00;Spotify", "2024-08-10;Sell;LU1778762911;1;150.00;Spotify"});
    const std::map<std::string, Tax::AssetKind> share{{"LU1778762911", Tax::AssetKind::Share}};
    const Tax::DeemedEntries dated{{{2024, "LU1778762911"}, Tax::Deemed(50.0, "2024-05-02")}};
    CHECK(Tax::compute(rows, "", dated, {}, {}, 2025, {}, share) == Tax::compute(rows, "", {}, {}, {}, 2025, {}, share));
}

void testDeemedTable() {
    SECTION("tax law: deemed distributions, every state of the holding, the broker's row and the entry");
    const std::string fund = "IE00B4L5Y983";
    const std::string text = "Dividend equivalent for ISIN " + fund;
    // The broker's row is worth 10 EUR, the entry 20. MISSING = the year is flagged, COUNTED = the entry counts,
    // COVERED = the broker's row answers for it, NOTHELD = no units on its day (31 December without one).
    // Held "before" the broker withheld (and "sold" in September), only its row of the year itself answers; bought "after",
    // an entry without a day is the business year's, which the broker books a year later.
    const struct {
        const char *held, *row, *entry, *state;
        double deemed;
    } cells[] = {{"before", "same", "none", "", 10},         {"before", "same", "undated", "COVERED", 10},
                 {"before", "same", "dated", "COVERED", 10}, {"before", "next", "none", "MISSING", 0},
                 {"before", "next", "undated", "COUNTED", 20}, {"before", "next", "dated", "COUNTED", 20},
                 {"before", "none", "none", "MISSING", 0},   {"before", "none", "undated", "COUNTED", 20},
                 {"before", "none", "dated", "COUNTED", 20}, {"after", "same", "none", "", 10},
                 {"after", "same", "undated", "COUNTED", 30}, {"after", "same", "dated", "COVERED", 10},
                 {"after", "next", "none", "", 0},           {"after", "next", "undated", "COVERED", 0},
                 {"after", "next", "dated", "COUNTED", 20},  {"after", "none", "none", "", 0},
                 {"after", "none", "undated", "COUNTED", 20}, {"after", "none", "dated", "COUNTED", 20},
                 {"sold", "same", "none", "", 10},           {"sold", "same", "undated", "COVERED", 10},
                 {"sold", "same", "dated", "COVERED", 10},   {"sold", "next", "none", "MISSING", 0},
                 {"sold", "next", "undated", "NOTHELD", 0},  {"sold", "next", "dated", "COUNTED", 20},
                 {"sold", "none", "none", "MISSING", 0},     {"sold", "none", "undated", "NOTHELD", 0},
                 {"sold", "none", "dated", "COUNTED", 20}};
    for (const auto &c: cells) {
        const std::string held = c.held, row = c.row, entry = c.entry;
        std::vector<BaseTransaction> rows{trRow(1, held == "after" ? "2025-06-02 10:00:00" : "2024-06-03 10:00:00", fund, 10, 1000,
                                                "crypto_purchase", "trc:a", "World ETF")};
        if (row != "none")
            rows.push_back(trRow(2, row == "same" ? "2025-07-10 10:00:00" : "2026-03-10 10:00:00", "EUR", -2.75, 0, "Trade Republic Ertrag",
                                 "trc:b", text));
        if (held == "sold")
            rows.push_back(trRow(3, "2025-09-10 10:00:00", fund, -10, -1100, "crypto_viban_exchange", "trc:c", "World ETF"));
        Tax::DeemedEntries entered;
        if (entry == "undated") entered[{2025, fund}] = 20.0;
        if (entry == "dated") entered[{2025, fund}] = Tax::Deemed(20.0, "2025-08-01");
        const auto lines = Tax::compute(rows, "", entered, {}, {}, 2026);
        std::string state;
        if (any(lines, "TDC;2025;")) state += "COVERED";
        if (has(lines, "TDF;2025;" + fund + ";-") && has(lines, "TW;DEEMED;2025;0")) state += "MISSING";
        if (any(lines, "TDF;2025;" + fund + ";20")) state += any(lines, "TDF;2025;" + fund + ";20;-;NOTHELD") ? "NOTHELD" : "COUNTED";
        const double deemed = any(lines, "TS;2025;") ? fieldOf(lines, "TS;2025;", 11) : 0.0;
        CHECK(state == c.state);
        CHECK_NEAR(deemed, c.deemed, 1e-9);
        if (state != c.state) printf("  %s / %s / %s: %s\n", c.held, c.row, c.entry, state.c_str());
    }
}

void testForeignTaxOnNetDividends() {
    SECTION("tax law: a dividend shown after foreign tax is declared before it");
    const auto owed = [](const std::map<int, double> &wht) {
        return Tax::compute({trRow(1, "2024-06-03 10:00:00", "EUR", 85, 0, "Trade Republic Ertrag", "trs:", "US0378331005 Apple")}, "",
                            {}, {}, {}, 0, {}, {}, wht);
    };
    const auto form = E1kv::compute(owed({{2024, 15.0}}), {{2024, 15.0}});
    CHECK(has(form, "KZ;2024;863;100.00;DIV:2024"));
    CHECK(has(form, "KZ;2024;998;15.00;-"));
    CHECK(has(E1kv::compute(owed({})), "KN;2024;FOREIGN_WHT;-"));

    SECTION("tax law: an entry that a gross withheld dividend cannot place is named, not dropped");
    const auto gross = E1kv::compute({"TK;2025;D;0;0;100;0;0;0;12.5;0;0;0"}, {{2025, 15.0}});
    CHECK(has(gross, "KZ;2025;862;100.00;DIV:2025"));
    CHECK(has(gross, "KN;2025;WHT_GROSS;15.00"));
    CHECK(!any(E1kv::compute({"TK;2025;D;0;0;100;0;0;0;12.5;0;0;0"}), "KN;2025;WHT_GROSS"));

    SECTION("tax law: foreign tax inside a withheld dividend is no KESt");
    const auto paid = Tax::compute({trRow(1, "2025-06-03 10:00:00", "EUR", 72.5, 0, "Trade Republic Ertrag", "trs:", "US0378331005 Apple")},
                                   "", {}, {}, {}, 0, {}, {}, {{2025, 15.0}});
    const auto held = E1kv::compute(paid, {{2025, 15.0}});
    CHECK(has(held, "KZ;2025;862;100.00;DIV:2025"));
    CHECK(has(held, "KZ;2025;984;15.00;-"));
    CHECK(has(held, "KZ;2025;899;12.50;TAXPAID:2025"));
    CHECK(!any(held, "KN;2025;WHT_GROSS"));
    CHECK(!any(held, "KN;2025;WHT_CAPPED"));
}

void testEnteredKind() {
    SECTION("tax law: the user's word on an ISIN beats its name");
    const auto rows = depotRows({"2024-01-10;Buy;LU1778762911;1;100.00;Spotify", "2024-02-10;Sell;LU1778762911;1;150.00;Spotify"});
    CHECK(has(Tax::compute(rows, ""), "TSK;LU1778762911;FUND;AUTO"));
    const auto set = Tax::compute(rows, "", {}, {}, {}, 2025, {}, {{"LU1778762911", Tax::AssetKind::Share}});
    CHECK(has(set, "TSK;LU1778762911;SHARE;SET") && !any(set, "TDF;"));
    BalanceSheet sheet;
    CHECK(sheet.setLine("AK;LU1778762911;LU1778762911;SHARE"));
    CHECK(!sheet.setLine("AK;x;LU1778762911;BOND") && !sheet.setLine("AK;x;BTC;SHARE"));
    CHECK(sheet.setLine("DD;2023-a;2023;IE00B4L5Y983;50;2023-05-02"));
    CHECK(!sheet.setLine("DD;2023-b;2023;IE00B4L5Y983;50;2024-05-02"));
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(copy.listLines("AK", SheetSerde::todayWallClock()) == Lines{"AK;LU1778762911;LU1778762911;SHARE"});
    CHECK(copy.listLines("DD", SheetSerde::todayWallClock()) == Lines{"DD;2023-a;2023;IE00B4L5Y983;50;2023-05-02"});
    CHECK(copy.deleteEntry("AKLU1778762911") && copy.listLines("AK", SheetSerde::todayWallClock()).empty());
}

} // namespace

void testE1kvColumns() {
    SECTION("e1kv law: income the KESt was withheld on fills its own boxes, derivatives beside shares");
    // Gains 300 (80 of them derivatives), losses 120 (50 derivatives), dividends 40, fund 30, interest 20, deemed 10.
    const Lines held{"TK;2025;D;300;120;40;30;20;10;77.5;80;50;0"};
    const auto withheld = E1kv::compute(held);
    CHECK(has(withheld, "KZ;2025;981;220.00;SSELL:2025"));
    CHECK(has(withheld, "KZ;2025;891;70.00;SSELL:2025"));
    CHECK(has(withheld, "KZ;2025;982;80.00;SSELL:2025"));
    CHECK(has(withheld, "KZ;2025;895;50.00;SSELL:2025"));
    CHECK(has(withheld, "KZ;2025;862;40.00;DIV:2025"));
    CHECK(has(withheld, "KZ;2025;897;30.00;DIV:2025"));
    CHECK(has(withheld, "KZ;2025;936;10.00;-"));
    CHECK(has(withheld, "KZ;2025;860;20.00;INT:2025"));
    CHECK(has(withheld, "KZ;2025;899;77.50;TAXPAID:2025"));
    CHECK(has(withheld, "KN;2025;WITHHELD;5.00"));
    const auto own = E1kv::compute({"TK;2025;F;300;120;40;30;20;10;0;80;50;0"});
    CHECK(has(own, "KZ;2025;994;220.00;SSELL:2025"));
    CHECK(has(own, "KZ;2025;892;70.00;SSELL:2025"));
    CHECK(has(own, "KZ;2025;995;80.00;SSELL:2025"));
    CHECK(has(own, "KZ;2025;896;50.00;SSELL:2025"));

    SECTION("e1kv law: an entered foreign tax is split by the dividends of both columns");
    // 60 of 100 dividends were withheld on, 40 of those shown net: 10 entered = 6 there (4 inside the KESt, 2 in no box) and 4 here.
    const auto split = E1kv::compute({"TK;2025;D;0;0;60;0;0;0;16.5;0;0;40", "TK;2025;F;0;0;40;0;0;0;0"}, {{2025, 10.0}});
    CHECK(has(split, "KZ;2025;984;4.00;-"));
    CHECK(has(split, "KN;2025;WHT_GROSS;2.00"));
    CHECK(has(split, "KZ;2025;899;12.50;TAXPAID:2025"));
    CHECK(has(split, "KZ;2025;998;4.00;-"));

    SECTION("e1kv law: the limits hold up to the cent");
    CHECK(has(E1kv::compute({"TK;2025;F;22;0;0;0;0;0;0"}), "KN;2025;FREIGRENZE;22.00"));
    CHECK(!any(E1kv::compute({"TK;2025;F;22.01;0;0;0;0;0;0"}), "KN;2025;FREIGRENZE"));
    const auto spec = [](const char *gain) { return E1kv::compute({std::string("TY;2022;0;0;0;0;0;1;0;") + gain + ";0;0"}); };
    CHECK(has(spec("440"), "KN;2022;SPEC_FREI;440.00"));
    CHECK(!any(spec("440.01"), "KN;2022;SPEC_FREI") && has(spec("440.01"), "KZ;2022;801;440.01;SELL:2022"));
    // Gains and losses that cancel out: neither a loss nor a tax-free gain.
    const auto even = E1kv::compute({"TY;2022;0;0;0;0;0;2;0;50;50;0"});
    CHECK(has(even, "KN;2022;SPEC;-") && !any(even, "KN;2022;SPEC_FREI") && !any(even, "KN;2022;SPEC_LOSS"));

    SECTION("e1kv law: crypto declares nothing in the 2021 form, and before 2021 there is none");
    CHECK(!any(E1kv::compute({"TY;2021;5;0;0;5;1.38;1;0;0;0;0"}), "KN;2021;FREIGRENZE"));
    CHECK(has(E1kv::compute({"TY;2022;5;0;0;5;1.38;1;0;0;0;0"}), "KN;2022;FREIGRENZE;5.00"));
    CHECK(E1kv::securitySaleKennzahl(2020, false, false, 1) == 0 && E1kv::securitySaleKennzahl(2021, false, false, 1) == 994);
    CHECK(E1kv::securitySaleKennzahl(2025, true, true, 0) == 982 && E1kv::securitySaleKennzahl(2025, true, true, -1) == 895);

    SECTION("e1kv law: what a year does not know keeps it from \"nothing to declare\", one by one");
    for (const char *code: {"LEFTOUT", "INCOMPLETE", "DEEMED", "NETSALE"})
        CHECK(!any(E1kv::compute({"TK;2024;F;5;0;0;0;0;0;0", std::string("TW;") + code + ";2024;1"}), "KN;2024;FREIGRENZE"));
    // Another year's warning, and one that changes no figure of the year.
    CHECK(any(E1kv::compute({"TK;2024;F;5;0;0;0;0;0;0", "TW;INCOMPLETE;2023;1"}), "KN;2024;FREIGRENZE"));
    CHECK(any(E1kv::compute({"TK;2024;F;5;0;0;0;0;0;0", "TW;OLDREWARD;2024;1"}), "KN;2024;FREIGRENZE"));
}

void testSwapsOfOldAndNewCoins() {
    // 1 old coin for 100, 1 new one for 300; 1.5 of them swapped while ETH stands at 2000: the old one first, half of the new one.
    const auto swapped = [](const char *when, const std::string &price, const std::set<int> &options) {
        Lines data{blockPitHeader(), lotRow("01.06.2020 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                   lotRow("01.06.2021 10:00:00", "Kraken", "Trade", "EUR", "300", "ETH", "1"),
                   lotRow(when, "Kraken", "Trade", "ETH", "1.5", "BTC", "0.1"),
                   lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "BTC", "0.1", "EUR", "5000")};
        return Tax::compute(buildTmFromBlockPitLines(data)->getTaxRows(), price, {}, options);
    };
    SECTION("tax law: a swap sells its old coins at the market value and carries the cost of the new ones");
    const auto today = swapped("01.02.2023 10:00:00", "PX;ETH;2023-02-01;2000", {});
    CHECK(has(today, "TD;2023-02-01;ETH;1;2000;100;1900;ALT"));
    CHECK(!any(today, "TD;2023-02-01;ETH;0.5"));
    CHECK(has(today, "TD;2024-06-01;BTC;0.1;5000;2150;2850;NEU"));   // 2000 of the old coin + half of 300

    SECTION("tax law: the same under the 2022 option");
    const auto option = swapped("01.02.2022 10:00:00", "PX;ETH;2022-02-01;2000", {2022});
    CHECK(has(option, "TD;2022-02-01;ETH;1;2000;100;1900;ALT"));
    CHECK(!any(option, "TD;2022-02-01;ETH;0.5"));
    CHECK(has(option, "TD;2024-06-01;BTC;0.1;5000;2150;2850;NEU"));

    SECTION("tax law: before the reform the whole swap is a sale, the new coin costs its value");
    const auto before = swapped("01.02.2022 10:00:00", "PX;ETH;2022-02-01;2000", {});
    CHECK(has(before, "TD;2022-02-01;ETH;1;2000;100;1900;ALT"));
    CHECK(fieldOf(before, "TY;2022;", 9) == 850.0);                  // 0.5 for 1000, cost 150, held less than a year
    CHECK(has(before, "TD;2024-06-01;BTC;0.1;5000;3000;2000;NEU"));

    SECTION("tax law: a swap of more than is known names the rest");
    const auto more = lotTax({lotRow("01.06.2022 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                              lotRow("01.02.2023 10:00:00", "Kraken", "Trade", "ETH", "1.5", "BTC", "0.1")});
    CHECK(has(more, "TW;UNCOVERED;ETH;0.5"));
}

void testGiftDay() {
    SECTION("tax law: a gift keeps the donor's day and cost, on either side of 1 March 2021");
    const auto sold = [](const char *acquired) {
        Lines data{blockPitHeader(), lotRow("01.06.2023 10:00:00", "Kraken", "Deposit", "", "", "ETH", "1"),
                   lotRow("01.06.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "EUR", "200")};
        Tax::Received gift;
        gift.coin = "ETH";
        gift.minute = "2023-06-01 10:00";
        gift.amount = 1;
        gift.gift = true;
        gift.basisEur = 50;
        gift.acqDay = acquired;
        return Tax::compute(buildTmFromBlockPitLines(data)->getTaxRows(), "", {}, {}, {gift});
    };
    CHECK(has(sold("2021-02-28"), "TD;2024-06-01;ETH;1;200;50;150;ALT"));
    CHECK(has(sold("2021-03-01"), "TD;2024-06-01;ETH;1;200;50;150;NEU"));
    CHECK(has(sold("2020-12-31"), "TD;2024-06-01;ETH;1;200;50;150;ALT"));
}

void testMoveBeyondItsWallet() {
    SECTION("tax law: a move of more than its wallet holds takes the rest, with its cost, from another one");
    // Kraken 1 for 100, Bitpanda 1 for 300; 1.5 leave Kraken: 100 + half of 300 go along.
    const auto lines = lotTax({lotRow("01.01.2023 10:00:00", "Kraken", "Trade", "EUR", "100", "ETH", "1"),
                               lotRow("02.01.2023 10:00:00", "Bitpanda", "Trade", "EUR", "300", "ETH", "1"),
                               lotRow("01.06.2023 10:00:00", "Kraken", "Withdrawal", "ETH", "1.5", "", ""),
                               lotRow("01.06.2023 10:05:00", "Ledger", "Deposit", "", "", "ETH", "1.5"),
                               lotRow("01.06.2024 10:00:00", "Ledger", "Trade", "ETH", "1.5", "EUR", "900"),
                               lotRow("02.06.2024 10:00:00", "Bitpanda", "Trade", "ETH", "0.5", "EUR", "300")});
    CHECK(any(lines, "TD;2024-06-01;ETH;1.5;900;250;650;NEU"));
    CHECK(any(lines, "TD;2024-06-02;ETH;0.5;300;150;150;NEU"));
    CHECK(!any(lines, "TW;UNCOVERED"));
}

void testSharesSoldInParts() {
    SECTION("tax law: old shares leave first, each part with its share of their cost");
    // 4 of 2010 for 400, 4 of 2020 for 800.
    const std::string apple = ";US0378331005;";
    const auto lines = Tax::compute(depotRows({"2010-01-10;Buy" + apple + "4;400.00;Apple", "2020-01-10;Buy" + apple + "4;800.00;Apple",
                                               "2024-01-10;Sell" + apple + "1;150.00;Apple", "2024-02-10;Sell" + apple + "5;1000.00;Apple",
                                               "2024-03-10;Sell" + apple + "3;900.00;Apple"}), "");
    CHECK(any(lines, "TSD;2024-01-10;US0378331005;1;150;100;50;ALT"));
    CHECK(any(lines, "TSD;2024-02-10;US0378331005;3;600;300;300;ALT"));
    CHECK(any(lines, "TSD;2024-02-10;US0378331005;2;400;400;0;"));
    // Two are left for 400; the third was never bought.
    CHECK(any(lines, "TSD;2024-03-10;US0378331005;3;900;400;500;"));
    CHECK(has(lines, "TW;UNCOVERED;US0378331005;1"));
}

void testTaxLaw() {
    testSwapsOfOldAndNewCoins();
    testGiftDay();
    testMoveBeyondItsWallet();
    testSharesSoldInParts();
    testE1kvColumns();
    testDeemedDay();
    testDeemedAroundTheSwitch();
    testDeemedTable();
    testForeignTaxOnNetDividends();
    testEnteredKind();
    testBrokerSwitchDay();
    testNothingToDeclare();
    testForeignCredit();
    testLimitCountsEveryIncome();
    testLotsAcrossOwnWallets();
    testLotsOfSeveralWallets();
    testLotsOfSeveralPurchases();
    testLotBoundaryDays();
    testAssetKinds();
    testSaleKennzahl();
    testCryptoFees();
    testPlatformRewards();
}
