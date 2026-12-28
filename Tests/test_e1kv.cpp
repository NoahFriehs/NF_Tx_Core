// Core unit tests: the E1kv Kennzahlen (the tax overview placed on the form).

#include "test_util.h"
#include <algorithm>
#include "../E1kv.h"
#include "../MappedCsv.h"

static bool has(const std::vector<std::string> &lines, const std::string &line) {
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

static size_t countPrefix(const std::vector<std::string> &lines, const std::string &prefix) {
    return std::count_if(lines.begin(), lines.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
}

static void testE1kvTable() {
    SECTION("e1kv: the tax lines placed on the form, hand-computed");
    const std::vector<std::string> tax = {
            "TY;2020;50;0;0;50;13.75;1;0",
            "TY;2023;10;0;0;10;2.75;1;0",
            "TY;2024;100;30;5;70;19.25;3;2",
            "TK;2024;F;200;50;40;60;10;12;0",
            "TK;2025;D;80;0;30;0;5;0;31.5",
            "TY;2026;40;0;0;40;11;1;0",
            "TY;2027;40;0;0;40;11;1;0",
            "TW;INCOMPLETE;2024;2",
            "TW;UNCOVERED;BTC;0.1",
    };
    const auto out = E1kv::compute(tax, {{2024, 20.0}});
    // Before the first checked form: no numbers.
    CHECK(has(out, "KN;2020;NOFORM;2021"));
    CHECK(countPrefix(out, "KZ;2020;") == 0);
    // Below the 22 EUR limit: a note, the figure still shown.
    CHECK(has(out, "KZ;2023;174;10.00;SELL:2023"));
    CHECK(has(out, "KN;2023;FREIGRENZE;10.00"));
    // Crypto, foreign securities, the capped foreign tax.
    CHECK(has(out, "KZ;2024;174;100.00;SELL:2024"));
    CHECK(has(out, "KZ;2024;176;30.00;SELL:2024"));
    CHECK(has(out, "KZ;2024;994;200.00;SSELL:2024"));
    CHECK(has(out, "KZ;2024;892;50.00;SSELL:2024"));
    CHECK(has(out, "KZ;2024;863;40.00;DIV:2024"));
    CHECK(has(out, "KZ;2024;898;60.00;DIV:2024"));
    CHECK(has(out, "KZ;2024;937;12.00;-"));
    CHECK(has(out, "KZ;2024;861;10.00;INT:2024"));
    CHECK(has(out, "KZ;2024;998;16.80;-"));          // 15 % of 40 + 60 + 12
    CHECK(has(out, "KN;2024;WHT_CAPPED;20.00"));
    CHECK(has(out, "KN;2024;CRYPTO_INCOME;2"));
    CHECK(has(out, "KN;2024;INCOMPLETE;2"));
    CHECK(!has(out, "KN;2024;FOREIGN_WHT;-"));
    CHECK(!has(out, "KN;2024;WITHHELD;-"));
    CHECK(countPrefix(out, "KZ;2024;") == 9);
    // Withheld at source: the "mit KESt-Abzug" column and the KESt in 899.
    CHECK(has(out, "KZ;2025;981;80.00;SSELL:2025"));
    CHECK(has(out, "KZ;2025;862;30.00;DIV:2025"));
    CHECK(has(out, "KZ;2025;860;5.00;INT:2025"));
    CHECK(has(out, "KZ;2025;899;31.50;TAXPAID:2025"));
    CHECK(has(out, "KN;2025;WITHHELD;1.25"));        // 25 % of the 5 of bank interest
    CHECK(!has(out, "KN;2025;FOREIGN_WHT;-"));
    // Past the newest checked form: placed per that form, said so.
    CHECK(countPrefix(out, "KN;2026;FORM") == 0);
    CHECK(has(out, "KN;2027;FORM;2026"));
    CHECK(has(out, "KZ;2026;174;40.00;SELL:2026"));
    // Coin warnings carry no year: the overview shows them.
    CHECK(countPrefix(out, "KN;2024;UNCOVERED") == 0);
}

static void testE1kvMappedForeign() {
    SECTION("e1kv: a foreign mapped broker file - gain, fund distribution, interest, its tax rows");
    const auto lines = loadFixture("mapped_broker.csv");
    if (lines.empty()) return;
    MappedCsv::Profile p;
    CHECK(MappedCsv::fromLine(
            "MP;u-broker;Broker;d=%3B|dc=,|df=%25d.%25m.%25Y|hr=0|c.amount=Betrag|c.currency=W\xC3\xA4hrung|"
            "c.date=Datum|c.fee=Geb\xC3\xBChr|c.id=Referenz|c.isin=ISIN|c.kind=Typ|c.name=Bezeichnung|"
            "c.price=Kurs|c.quantity=St\xC3\xBC" "ck|c.tax=Steuer|k.Einzahlung=DEPOSIT|k.Kauf=BUY|k.Verkauf=SELL|"
            "k.Aussch\xC3\xBCttung=DIVIDEND|k.Zinsen=INTEREST|k.Steuer=TAX|k.Geb\xC3\xBChr=FEE|kd=IGNORE|sg=bykind|"
            "cu=EUR|t=securities|cl=1",
            p));
    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 7);
    const auto tax = Tax::compute(tm.getTransactions(), "");
    // Bought 10 for 800 (the fee is no cost), sold 4 for 360 before the fee
    // and the 10 of tax: basis 320, gain 40, and the 10 count as paid. The
    // distribution names an Irish fund.
    CHECK(has(tax, "TK;2025;F;40;0;0;12.5;2;0;13.99;0;0;0"));
    const auto out = E1kv::compute(tax);
    CHECK(has(out, "KZ;2025;994;40.00;SSELL:2025"));
    CHECK(has(out, "KZ;2025;898;12.50;DIV:2025"));
    CHECK(has(out, "KZ;2025;861;2.00;INT:2025"));
    CHECK(has(out, "KN;2025;FOREIGN_WHT;-"));
    CHECK(countPrefix(out, "KZ;2025;") == 3);
    // The entered foreign tax: within 15 % of the 12.50 distribution.
    const auto credited = E1kv::compute(tax, {{2025, 1.5}});
    CHECK(has(credited, "KZ;2025;998;1.50;-"));
    CHECK(!has(credited, "KN;2025;FOREIGN_WHT;-"));
}

static void testE1kvDomesticAndSheet() {
    SECTION("e1kv: a domestic profile (flatex.at) lands in the withheld column; the QW entry");
    const MappedCsv::Profile *flatex = &MappedCsv::flatexDepot();
    CHECK(flatex != nullptr && flatex->domestic);
    CHECK(flatex != nullptr && MappedCsv::toLine(*flatex).find("|dm=1") != std::string::npos);
    MappedCsv::Profile back;
    CHECK(flatex != nullptr && MappedCsv::fromLine(MappedCsv::toLine(*flatex), back) && back.domestic);

    auto lines = loadFixture("flatex_depot.csv");
    if (lines.empty()) return;
    lines.insert(lines.begin(), MappedCsv::toLine(*flatex));
    CHECK(initWithData(lines, Mode::Custom, "tests.log", 0));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    for (const auto &tx: tm->getTransactions()) CHECK(tx.getTransactionHash().rfind("mpd:flatex-depot:", 0) == 0);
    // 5 sold at 12.00 against an average of 10.50: 7.50.
    auto out = coreQuery("E1KV;");
    CHECK(has(out, "KZ;2025;981;7.50;SSELL:2025"));
    CHECK(has(out, "KN;2025;WITHHELD;-"));
    CHECK(countPrefix(out, "KZ;2025;994") == 0);

    // The foreign tax entry: stored, listed, saved with the sheet, read by the query.
    CHECK(sheetSet("QW;q1;2025;3.5"));
    CHECK(!sheetSet("QW;q2;1800;1"));
    CHECK(!sheetSet("QW;q2;2025;-1"));
    CHECK(sheetList("QW") == std::vector<std::string>{"QW;q1;2025;3.5"});
    out = coreQuery("E1KV;");
    // No foreign dividends: nothing to credit, the entry shown as capped.
    CHECK(has(out, "KN;2025;WHT_CAPPED;3.50"));
    CHECK(countPrefix(out, "KZ;2025;998") == 0);
    BalanceSheet sheet;
    CHECK(sheet.setLine("QW;q1;2025;3.5"));
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(copy.getForeignTax().size() == 1 && copy.getForeignTax()[0].year == 2025);
    CHECK(sheetDelete("QWq1"));
    CHECK(sheetList("QW").empty());
    clearAll();
}

static void testE1kvOldRegime() {
    SECTION("e1kv: 2021 / 2022 - E1 KZ 801 for speculation income, no crypto point in 2021, the notes");
    const std::vector<std::string> tax = {
            "TY;2021;0;0;40000;0;0;3;1;300;0",
            "TY;2022;5000;0;0;5000;1375;2;0;0;1500",
            "TW;OPT2022;2022;1",
            "TW;OLDREWARD;2021;1",
            "TY;2019;0;0;0;0;0;1;0;900;0",
    };
    const auto out = E1kv::compute(tax);
    CHECK(has(out, "KZ;2021;801;300.00;SELL:2021"));
    CHECK(has(out, "KN;2021;SPEC;-"));
    CHECK(has(out, "KN;2021;SPEC_FREI;300.00"));
    CHECK(has(out, "KN;2021;OLDREWARD;1"));
    CHECK(countPrefix(out, "KZ;2021;17") == 0);
    CHECK(!has(out, "KN;2021;CRYPTO_INCOME;1"));
    CHECK(countPrefix(out, "KN;2021;FREIGRENZE") == 0);
    // 2022: the crypto point, a net speculation loss shown, no 801 amount.
    CHECK(has(out, "KZ;2022;174;5000.00;SELL:2022"));
    CHECK(countPrefix(out, "KZ;2022;801") == 0);
    CHECK(has(out, "KN;2022;SPEC_LOSS;1500.00"));
    CHECK(has(out, "KN;2022;OPT2022;1"));
    CHECK(has(out, "KN;2019;NOFORM;2021"));
    CHECK(countPrefix(out, "KZ;2019;") == 0);

    SECTION("e1kv: the TO sheet entry turns the 2022 option on for the queries");
    CHECK(initWithData({CDC_HEADER,
                        "2021-06-01 10:00:00,Buy,ETH,10,,,EUR,20000,22000,crypto_purchase,",
                        "2022-02-10 10:00:00,ETH -> EUR,ETH,-5,EUR,13000,EUR,13000,13100,crypto_viban_exchange,"},
                       Mode::CDC, "tests.log", 0));
    auto lines = coreQuery("E1KV;");
    CHECK(has(lines, "KZ;2022;801;3000.00;SELL:2022"));
    CHECK(has(lines, "KN;2022;OPT2022;1"));
    // Nothing on the E1kv, but KZ 801 is due: no "nothing to declare" note.
    CHECK(countPrefix(lines, "KN;2022;FREIGRENZE") == 0);
    CHECK(sheetSet("TO;o2022;2022"));
    CHECK(!sheetSet("TO;o1;1800"));
    CHECK(!sheetSet("TO;o1;2022;x"));
    CHECK(sheetList("TO") == std::vector<std::string>{"TO;o2022;2022"});
    lines = coreQuery("E1KV;");
    CHECK(has(lines, "KZ;2022;174;3000.00;SELL:2022"));
    CHECK(countPrefix(lines, "KZ;2022;801") == 0);
    CHECK(has(lines, "KN;2022;OPT2022ON;1"));
    BalanceSheet sheet;
    CHECK(sheet.setLine("TO;o2022;2022"));
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(copy.getTaxOptions().size() == 1 && copy.getTaxOptions()[0].year == 2022);
    CHECK(sheetDelete("TOo2022"));
    CHECK(sheetList("TO").empty());
    clearAll();
}

static void testE1kvTradeRepublic() {
    SECTION("e1kv: the Trade Republic export - after the switch the broker withholds");
    const auto lines = afterTrSwitch(loadFixture("tr_transactions.csv"));
    if (lines.empty()) return;
    TransactionManager tm;
    tm.importTradeRepublic(lines);
    const auto tax = Tax::compute(tm.getTransactions(), "");
    // Every figure is in the withheld scope.
    CHECK(has(tax, "TS;2025;105;0;4;2;121;33.225;34.05;WITHHELD;2;10"));
    CHECK(countPrefix(tax, "TK;2025;F;") == 0);
    CHECK(countPrefix(tax, "TK;2025;D;105;0;") == 1);
    const auto out = E1kv::compute(tax);
    CHECK(has(out, "KZ;2025;981;105.00;SSELL:2025"));
    CHECK(has(out, "KZ;2025;899;34.05;TAXPAID:2025"));
    CHECK(has(out, "KN;2025;WITHHELD;0.50"));

    // The same rows as they stand, February to April: all of it is to be declared.
    TransactionManager early;
    early.importTradeRepublic(loadFixture("tr_transactions.csv"));
    const auto owed = Tax::compute(early.getTransactions(), "");
    CHECK(countPrefix(owed, "TK;2025;D;") == 0);
    CHECK(has(E1kv::compute(owed), "KZ;2025;994;110.00;SSELL:2025"));
}

static void testE1kvRawFields() {
    SECTION("e1kv: only fixed-token lines are read; a ';' in a coin name stays in its own line");
    // The read lines (TY, TK, TW per year) carry no names, so a plain ';'
    // split is enough; a named line never feeds a figure.
    const std::vector<std::string> tax = {"TY;2025;100;0;0;100;27.5;0;0", "TW;UNCOVERED;A;B;0.5",
                                          "TW;SKIPPED;x;y;1", "TW;NETSALE;2025;x;2"};
    const auto out = E1kv::compute(tax);
    CHECK(has(out, "KZ;2025;174;100.00;SELL:2025"));
    CHECK(countPrefix(out, "KZ;2025;") == 1);
}

void testE1kv() {
    testE1kvRawFields();
    testE1kvTable();
    testE1kvMappedForeign();
    testE1kvDomesticAndSheet();
    testE1kvTradeRepublic();
    testE1kvOldRegime();
}
