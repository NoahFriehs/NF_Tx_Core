// Cash flows (FlowAnalysis): classification, links, the settlement guard,
// the taught-link overlay and the monthly series.
#include "test_util.h"

#include "../BalanceSheet.h"
#include "../FlatexNote.h"
#include "../FlowAnalysis.h"
#include "../TradeRepublic.h"
#include <algorithm>
#include "../MappedCsv.h"

namespace {

const char *kStmkHeader =
        "\"Buchungsdatum\";\"Partnername\";\"Partner IBAN\";\"BIC/SWIFT\";\"Partner Kontonummer\";"
        "\"Bankleitzahl\";\"Betrag\";\"Währung\";\"Buchungs-Details\";\"Buchungsreferenz\";\"Notiz\";"
        "\"Valutadatum\";\"Virtuelle Kartennummer\";\"Bezahlt mit\";\"App\";\"Zahlungsreferenz\";"
        "\"Mandats ID\";\"Creditor ID\";\"Eigener Kontoname\";\"Eigene IBAN\";\"Empfänger-Überprüfung\";"
        "\"Diese IBAN ist registriert auf\"";

const char *kOwnIban = "AT000000000000000001";
const char *kTrIban = "DE000000000000000022";

//! One synthetic statement row (22 columns; empty cells for the rest).
std::string bankRow(const std::string &day, const std::string &name, const std::string &iban,
                    const std::string &amount, const std::string &details, const std::string &ref,
                    const std::string &currency = "EUR", const std::string &mandate = "",
                    const std::string &creditor = "") {
    auto q = [](const std::string &s) { return "\"" + s + "\""; };
    return q(day) + ";" + q(name) + ";" + q(iban) + ";\"\";\"\";\"\";" + q(amount) + ";" + q(currency) + ";" +
           q(details) + ";" + q(ref) + ";\"\";" + q(day) + ";\"\";\"\";\"\";\"\";" + q(mandate) + ";" +
           q(creditor) + ";\"Girokonto\";" + q(kOwnIban) + ";\"\";\"\"";
}

std::vector<std::string> bankLines() {
    return {
            kStmkHeader,
            bankRow("02.01.2025", "Employer GmbH", "AT000000000000000011", "3.000,00", "Gehalt", "B01"),
            bankRow("05.01.2025", "Trade Republic", kTrIban, "-500,00", "Sparplan", "B02"),
            bankRow("08.01.2025", "Supermarkt", "", "-60,00", "", "B03"),
            bankRow("12.01.2025", "Me Savings", "AT000000000000000055", "-1.000,00", "Sparen", "B04"),
            bankRow("13.01.2025", "", "", "-42,50", "CRV*Bistro", "B05"),
            bankRow("15.01.2025", "", "", "-100,00", "Geldautomat Hauptplatz", "B06"),
            bankRow("15.01.2025", "Streaming AG", "DE000000000000000044", "-9,99", "Abo", "B07", "EUR", "MD1", "CR1"),
            bankRow("20.01.2025", "Broker Zwei", "DE000000000000000033", "-250,00", "Einzahlung", "B08"),
            bankRow("22.01.2025", "Supermarkt", "", "15,00", "", "B09"),
            bankRow("31.01.2025", "", "", "-4,90", "Kontoführung", "B10"),
            bankRow("03.02.2025", "Employer GmbH", "AT000000000000000011", "3.000,00", "Gehalt", "B11"),
            bankRow("05.02.2025", "Trade Republic", kTrIban, "-500,00", "Sparplan", "B12"),
            bankRow("15.02.2025", "Streaming AG", "DE000000000000000044", "-9,99", "Abo", "B13", "EUR", "MD1", "CR1"),
            bankRow("03.03.2025", "Employer GmbH", "AT000000000000000011", "3.000,00", "Gehalt", "B14"),
            bankRow("05.03.2025", "Trade Republic", kTrIban, "-500,00", "Sparplan", "B15"),
            bankRow("11.03.2025", "Trade Republic", kTrIban, "100,00", "Auszahlung", "B16"),
            bankRow("15.03.2025", "Streaming AG", "DE000000000000000044", "-9,99", "Abo", "B17", "EUR", "MD1", "CR1"),
            bankRow("20.03.2025", "Shop US", "", "-20,00", "Online", "B18", "USD"),
            bankRow("02.04.2025", "Employer GmbH", "AT000000000000000011", "3.150,00", "Gehalt", "B19"),
            bankRow("15.04.2025", "Streaming AG", "DE000000000000000044", "-12,99", "Abo", "B20", "EUR", "MD1", "CR1"),
            bankRow("02.05.2025", "Employer GmbH", "AT000000000000000011", "3.150,00", "Gehalt", "B21"),
            // A refunded fee is no negative fee; a few cents of monthly interest no salary.
            bankRow("06.05.2025", "Bank", "", "4,90", "Kontoführung Rückerstattung", "B22"),
            bankRow("31.01.2025", "Bank", "AT000000000000000077", "0,12", "Habenzinsen", "B23"),
            bankRow("28.02.2025", "Bank", "AT000000000000000077", "0,11", "Habenzinsen", "B24"),
            bankRow("31.03.2025", "Bank", "AT000000000000000077", "0,13", "Habenzinsen", "B25"),
            bankRow("01.04.2025", "Gym", "", "-30,00", "", "B26", "EUR", "MD2", ""),
    };
}

std::string trRow(const std::string &day, const std::string &type, const std::string &amount,
                  const std::string &id) {
    return "\"" + day + "T09:00:00.000Z\",\"" + day + "\",\"DEFAULT\",\"CASH\",\"" + type +
           "\",\"\",\"\",\"\",\"\",\"\",\"" + amount + "\",\"\",\"\",\"EUR\",\"\",\"\",\"\",\"Transfer\",\"" + id +
           "\",\"\",\"\",\"\",\"\"";
}

std::vector<std::string> trLines() {
    return {
            "\"datetime\",\"date\",\"account_type\",\"category\",\"type\",\"asset_class\",\"name\",\"symbol\","
            "\"shares\",\"price\",\"amount\",\"fee\",\"tax\",\"currency\",\"original_amount\",\"original_currency\","
            "\"fx_rate\",\"description\",\"transaction_id\",\"counterparty_name\",\"counterparty_iban\","
            "\"payment_reference\",\"mcc_code\"",
            trRow("2025-03-10", "CUSTOMER_OUTBOUND_REQUEST", "-100.000000", "f04"),
            trRow("2025-02-06", "CUSTOMER_INPAYMENT", "500.000000", "f03"),
            trRow("2025-01-21", "CUSTOMER_INPAYMENT", "249.000000", "f02"),
            trRow("2025-01-07", "CUSTOMER_INPAYMENT", "500.000000", "f01"),
    };
}

std::vector<std::string> curveLines() {
    return {
            "Date (YYYY-MM-DD as UTC),Merchant,Txn Amount (Funding Card),Txn Currency (Funding Card),"
            "Txn Amount (Foreign Spend),Txn Currency (Foreign Spend),Card Name,Card Last 4 Digits,Type,Category,Notes",
            "2025-01-11 12:00:00,Bistro,42.50,EUR,42.50,EUR,Curve Blue,1111,Approved,Dining,",
            "2025-02-14 20:00:00,Kino,12.00,EUR,12.00,EUR,Curve Blue,1111,Approved,Entertainment,",
    };
}

//! The lines of [out] starting with [prefix].
std::vector<std::string> withPrefix(const std::vector<std::string> &out, const std::string &prefix) {
    std::vector<std::string> picked;
    for (const auto &l: out)
        if (l.rfind(prefix, 0) == 0) picked.push_back(l);
    return picked;
}

//! The FM line of [month] ("" when missing).
std::string monthLine(const std::vector<std::string> &out, const std::string &month) {
    for (const auto &l: out)
        if (l.rfind("FM;" + month + ";", 0) == 0) return l;
    return "";
}

//! The FK / FU line whose day + amount fields match (fields 4/5 resp. 2/3).
std::string rowLine(const std::vector<std::string> &out, const std::string &prefix, const std::string &day,
                    const std::string &eur) {
    for (const auto &l: withPrefix(out, prefix)) {
        const auto f = SheetSerde::splitLine(l);
        const size_t d = prefix == "FK;" ? 4 : 2;
        if (f.size() > d + 1 && f[d] == day && f[d + 1] == eur) return l;
    }
    return "";
}

std::string field(const std::string &line, size_t i) {
    const auto f = SheetSerde::splitLine(line);
    return i < f.size() ? f[i] : "";
}

void loadModel() {
    CHECK(initWithData(bankLines(), Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(trLines(), Mode::TradeRepublic, "tests.log", 0));
    CHECK(appendWithData(curveLines(), Mode::CurveCard, "tests.log", 0));
}

} // namespace

static void testFlowClassification() {
    SECTION("flows: classification, links, settlement guard, monthly series");
    loadModel();
    const auto out = coreQuery("FLOWS");

    // The partner's name rides the row's party next to the IBAN.
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    bool named = false;
    for (const auto &tx: tm->getCardTransactions())
        if (MappedCsv::partyValue(tx.getParty(), "name") == "Employer GmbH") named = true;
    CHECK(named);

    // January: salary in; spend = supermarket + savings transfer (no
    // registry) + subscription + the Curve payment (its bank settlement left
    // out) - the refund; the TR transfer links exact, Broker Zwei by cover.
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;3000.12;1097.49;4.9;100;750;0;1047.73;1");
    CHECK(monthLine(out, "2025-02") == "FM;2025-02;3000.11;21.99;0;0;500;0;2478.12;1");
    // March: the TR transfer without a TR row links through its partner; the
    // payout back from TR is a negative investment.
    CHECK(monthLine(out, "2025-03") == "FM;2025-03;3000.13;9.99;0;0;400;0;2590.14;1");
    CHECK(monthLine(out, "2025-05") == "FM;2025-05;3154.9;0;0;0;0;0;3154.9;1");
    CHECK(withPrefix(out, "FM;").size() == 5);

    const std::string exact = rowLine(out, "FK;", "2025-01-05", "-500");
    CHECK(field(exact, 2) == "INVEST" && field(exact, 3) == "EXACT" && field(exact, 9) == "500" &&
          field(exact, 8) == "2025-01-07" && field(exact, 10) == "tr" && field(exact, 11) == "-");
    const std::string cover = rowLine(out, "FK;", "2025-01-20", "-250");
    CHECK(field(cover, 2) == "INVEST" && field(cover, 3) == "COVER" && field(cover, 9) == "249");
    const std::string partner = rowLine(out, "FK;", "2025-03-05", "-500");
    CHECK(field(partner, 2) == "INVEST" && field(partner, 3) == "PARTNER");
    const std::string payout = rowLine(out, "FK;", "2025-03-11", "100");
    CHECK(field(payout, 2) == "INVEST" && field(payout, 3) == "EXACT" && field(payout, 9) == "-100");
    const std::string settled = rowLine(out, "FK;", "2025-01-13", "-42.5");
    CHECK(field(settled, 2) == "SPEND" && field(settled, 3) == "SETTLED" && field(settled, 8) == "2025-01-11");

    // The plain-spend outflows a user may teach, largest first.
    const auto unmatched = withPrefix(out, "FU;");
    CHECK(!unmatched.empty() && field(unmatched.front(), 3) == "-1000" && field(unmatched.front(), 4) == "Me Savings");
    CHECK(rowLine(out, "FU;", "2025-01-15", "-100").empty());   // cash, not spend
    CHECK(rowLine(out, "FU;", "2025-01-31", "-4.9").empty());   // a fee
    CHECK(rowLine(out, "FU;", "2025-01-15", "-9.99").empty());   // a subscription by its name: nothing to explain

    CHECK((withPrefix(out, "FD;INVEST;") == std::vector<std::string>{
            "FD;INVEST;tr;1650;5;2025-01-05;2025-03-11"}));
    CHECK((withPrefix(out, "FD;INCOME;") == std::vector<std::string>{
            "FD;INCOME;Employer GmbH;15300;5;2025-01-02;2025-05-02", "FD;INCOME;Bank;5.26;4;2025-01-31;2025-05-06"}));
    CHECK((withPrefix(out, "FA;") == std::vector<std::string>{
            "FA;CR1;MD1;Streaming AG;4;12.99;9.99;2025-01-15;2025-04-15;1",
            "FA;-;MD2;Gym;1;30;30;2025-04-01;2025-04-01;0"}));
    CHECK((withPrefix(out, "FP;") == std::vector<std::string>{
            "FP;AT000000000000000011;Employer GmbH;5;15300;3150;2025-05-02"}));
    CHECK((withPrefix(out, "FJ;") == std::vector<std::string>{"FJ;AT000000000000000011;2025-04-02;3000;3150"}));
    CHECK((withPrefix(out, "FE;") == std::vector<std::string>{"FE;2025;4.9;1"}));
    CHECK((withPrefix(out, "FW;") == std::vector<std::string>{"FW;FOREIGN;1"}));
    CHECK(withPrefix(out, "FR;").empty());   // five bank months: nothing measured yet
    const auto fresh = withPrefix(out, "FF;");
    CHECK((fresh == std::vector<std::string>{"FF;bank;2025-05-06;26", "FF;curve;2025-02-14;2", "FF;tr;2025-03-10;4"}));

    // Stable: the same model gives the same lines.
    CHECK(coreQuery("FLOWS") == out);

    // An own IBAN from the registry: the savings transfer is internal.
    const auto own = coreQuery("FLOWS;AT000000000000000055");
    CHECK(monthLine(own, "2025-01") == "FM;2025-01;3000.12;97.49;4.9;100;750;1000;2047.73;1");
    CHECK((withPrefix(own, "FD;INTERNAL;") == std::vector<std::string>{
            "FD;INTERNAL;Me Savings;1000;1;2025-01-12;2025-01-12"}));
    // The same from the registry in the sheet (spaces and case normalized).
    CHECK(sheetSet("OA;oa-1;at00 0000 0000 0000 0055;Savings"));
    CHECK(sheetList("OA") == std::vector<std::string>{"OA;oa-1;AT000000000000000055;Savings"});
    CHECK(monthLine(coreQuery("FLOWS"), "2025-01") == monthLine(own, "2025-01"));
    CHECK(!sheetSet("OA;oa-2;AT12;-"));
    CHECK(!sheetSet("OA;oa-2;12000000000000000055;-"));
    CHECK(!sheetSet("OA;oa-2;AT00-0000000000000055;-"));
    CHECK(sheetSet("OA;oa-2;DE000000000000000099;-"));
    CHECK(sheetList("OA").back() == "OA;oa-2;DE000000000000000099;-");
    CHECK(sheetDelete("OAoa-1") && sheetDelete("OAoa-2") && !sheetDelete("OAoa-2"));
    CHECK(monthLine(coreQuery("FLOWS"), "2025-01") == monthLine(out, "2025-01"));
    clearAll();
}

static void testFlowTaught() {
    SECTION("flows: taught links, re-tags and rejections overlay the derived ones");
    loadModel();
    auto out = coreQuery("FLOWS");
    const std::string savingsKey = field(rowLine(out, "FU;", "2025-01-12", "-1000"), 1);
    const std::string exactKey = field(rowLine(out, "FK;", "2025-01-05", "-500"), 1);
    const std::string coverLine = rowLine(out, "FK;", "2025-01-20", "-250");
    const std::string coverKey = field(coverLine, 1);
    CHECK(!savingsKey.empty() && !exactKey.empty() && !coverKey.empty());

    // The candidates of a row: the TR deposit within 14 days, closest first.
    const auto cand = coreQuery("FLOWCAND;" + SheetSerde::escapeField(coverKey));
    CHECK(!cand.empty() && field(cand.front(), 0) == "FO" && field(cand.front(), 3) == "249" &&
          field(cand.front(), 4) == "tr");

    // A re-tag, a rejection, a taught link.
    CHECK(sheetSet("FL;t1;" + SheetSerde::escapeField(savingsKey) + ";-;INTERNAL"));
    CHECK(sheetSet("FL;t2;" + SheetSerde::escapeField(exactKey) + ";-;NONE"));
    CHECK(sheetSet("FL;t3;" + SheetSerde::escapeField(coverKey) + ";" +
                   SheetSerde::escapeField(cand.empty() ? "x" : field(cand.front(), 1)) + ";INVEST"));
    CHECK(!sheetSet("FL;t4;" + SheetSerde::escapeField(savingsKey) + ";-;BOGUS"));
    CHECK(!sheetSet("FL;t4;;-;INVEST"));
    out = coreQuery("FLOWS");
    // January: the savings transfer internal; the rejected TR transfer is
    // spend (no partner link either); Broker Zwei stays invested.
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;3000.12;597.49;4.9;100;250;1000;2047.73;1");
    const std::string taught = rowLine(out, "FK;", "2025-01-20", "-250");
    CHECK(field(taught, 3) == "TAUGHT" && field(taught, 11) == "t3");
    CHECK(field(rowLine(out, "FK;", "2025-01-12", "-1000"), 2) == "INTERNAL");
    CHECK(field(rowLine(out, "FK;", "2025-01-05", "-500"), 3) == "TAUGHT");
    CHECK(field(rowLine(out, "FK;", "2025-01-05", "-500"), 2) == "SPEND");

    // One ruling per row: a new one replaces it whatever its id.
    CHECK(sheetSet("FL;t5;" + SheetSerde::escapeField(savingsKey) + ";-;SPEND"));
    CHECK(sheetList("FL").size() == 3);

    // The rulings survive a re-import of both files (keys are hash + day + amount).
    const auto rulings = sheetList("FL");
    clearAll();
    loadModel();
    CHECK(sheetList("FL") == rulings);
    CHECK(monthLine(coreQuery("FLOWS"), "2025-01") == "FM;2025-01;3000.12;1597.49;4.9;100;250;0;1047.73;1");

    // The sheet text round trip; a malformed line is rejected on load.
    BalanceSheet sheet;
    CHECK(sheet.setLine("FL;x1;" + SheetSerde::escapeField(savingsKey) + ";-;FEE"));
    std::tm asOf{};
    asOf.tm_year = 125;
    asOf.tm_mday = 1;
    BalanceSheet back;
    CHECK(back.parse(sheet.serialize(asOf)) == 0);
    CHECK(back.getFlowMarks().size() == 1 && back.getFlowMarks().front().bankKey == savingsKey);
    CHECK(back.parse("FL;x2;key;-;BOGUS\n") == 1);
    CHECK(back.deleteEntry("FLx1") == false);   // replaced by the parse above
    CHECK(sheetDelete("FLt1") == false);        // replaced by t5
    CHECK(sheetDelete("FLt5"));
    for (const auto &l: sheetList("FL")) CHECK(sheetDelete("FL" + field(l, 1)));
    CHECK(sheetList("FL").empty());
    clearAll();
}

static void testFlowEdges() {
    SECTION("flows: no bank data, rows keys, measured figures on the twin");
    // Card rows only: the months are there, income and save unknown.
    CHECK(initWithData(curveLines(), Mode::CurveCard, "tests.log", 0));
    auto out = coreQuery("FLOWS");
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;0;42.5;0;0;0;0;-42.5;0");
    CHECK((withPrefix(out, "FW;") == std::vector<std::string>{"FW;NOBANK"}));
    clearAll();

    // The row key: hash + day + cents; a mapped domestic hash keys as mapped.
    TransactionStruct s;
    s.transactionHash = "mpd:x:DEPOSIT:1";
    s.transactionDate.tm_year = 125;
    s.transactionDate.tm_mon = 0;
    s.transactionDate.tm_mday = 2;
    s.amount = -12.345;
    s.description = "ignored for mapped rows";
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    CHECK(Flow::rowKey(tx) == "mp:x:DEPOSIT:1|2025-01-02|-1235");
    s.transactionHash = "Curve Blue1111";
    s.description = "Bistro";
    tx.fromTransactionStruct(s);
    CHECK(Flow::rowKey(tx) == "Curve Blue1111|2025-01-02|-1235|Bistro");

    // The anonymized twin: years of bank months give measured FIRE figures.
    const auto twin = loadFixture("stmk_umsaetze.csv");
    if (twin.empty()) return;
    CHECK(initWithData(twin, Mode::Custom, "tests.log", 0));
    out = coreQuery("FLOWS");
    const auto fr = withPrefix(out, "FR;");
    CHECK(fr.size() == 1 && field(fr.front(), 3) == "12");
    CHECK(withPrefix(out, "FM;").size() == 48);
    // Every month's figures add up: save = income - spend - fees - cash - invest.
    for (const auto &l: withPrefix(out, "FM;")) {
        const auto f = SheetSerde::splitLine(l);
        double v[8];
        for (int i = 0; i < 7; ++i) SheetSerde::parseDecimal(f[2 + i], v[i]);
        CHECK_NEAR(v[6], v[0] - v[1] - v[2] - v[3] - v[4], 0.011);
    }
    // FIRE names the measured figures.
    const auto fire = coreQuery("FIRE;");
    bool measuredSource = false;
    for (const auto &l: fire)
        if (l.rfind("FN;", 0) == 0 && field(l, 3) == "MEASURED" && field(l, 8) == "MEASURED") measuredSource = true;
    CHECK(measuredSource);
    clearAll();
}

static void testFlowCoincidence() {
    SECTION("flows: a coincidental broker row does not make a partner an investment");
    const std::string landlord = "AT000000000000000066";
    const std::vector<std::string> bank = {
            kStmkHeader,
            bankRow("01.01.2025", "Landlord", landlord, "-800,00", "Miete", "C01"),
            bankRow("01.02.2025", "Landlord", landlord, "-800,00", "Miete", "C02"),
            bankRow("01.03.2025", "Landlord", landlord, "-800,00", "Miete", "C03"),
            bankRow("10.01.2025", "Utility", "AT000000000000000067", "-54,17", "Strom", "C04"),
            bankRow("10.02.2025", "Utility", "AT000000000000000067", "-54,17", "Strom", "C05"),
    };
    const std::vector<std::string> tr = {
            trLines().front(),
            // A deposit of the rent's amount by chance, and one 8 % short of the power bill.
            trRow("2025-01-02", "CUSTOMER_INPAYMENT", "800.000000", "c01"),
            trRow("2025-01-12", "CUSTOMER_INPAYMENT", "50.000000", "c02"),
    };
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(tr, Mode::TradeRepublic, "tests.log", 0));
    const auto out = coreQuery("FLOWS");
    // The one exact match stays; it does not pull the other rents along.
    CHECK(field(rowLine(out, "FK;", "2025-01-01", "-800"), 3) == "EXACT");
    CHECK(rowLine(out, "FK;", "2025-02-01", "-800").empty());
    CHECK(rowLine(out, "FK;", "2025-03-01", "-800").empty());
    // 92 % is no cover.
    CHECK(rowLine(out, "FK;", "2025-01-10", "-54.17").empty());
    CHECK(field(monthLine(out, "2025-02"), 6) == "0");
    CHECK((withPrefix(out, "FD;INVEST;") == std::vector<std::string>{"FD;INVEST;tr;800;1;2025-01-01;2025-01-01"}));
    clearAll();
}

//! One BlockPit export row (13 columns).
std::string blockPitRow(const std::string &stamp, const std::string &integration, const std::string &label,
                        const std::string &outAsset, const std::string &outAmount, const std::string &inAsset,
                        const std::string &inAmount, const std::string &id) {
    return stamp + ";" + integration + ";" + label + ";" + outAsset + ";" + outAmount + ";" + inAsset + ";" +
           inAmount + ";;;;" + id + ";API;" + integration;
}

static void testFlowBlockPitPools() {
    SECTION("flows: a BlockPit export links its EUR deposits, not the buys they paid for");
    const std::string friendIban = "AT000000000000000088";
    const std::vector<std::string> bank = {
            kStmkHeader,
            bankRow("03.01.2025", "Bitpanda GmbH", "AT000000000000000091", "-50,00", "Sparplan", "P01"),
            bankRow("03.02.2025", "Bitpanda GmbH", "AT000000000000000091", "-50,00", "Sparplan", "P02"),
            bankRow("10.01.2025", "Payward Ltd", "AT000000000000000092", "-500,00", "Kraken", "P03"),
            // 50 EUR to a friend, each a few days from a Kraken recurring buy of 50 EUR.
            bankRow("05.01.2025", "Friend", friendIban, "-50,00", "Essen", "P04"),
            bankRow("07.02.2025", "Friend", friendIban, "-50,00", "Konzert", "P05"),
            bankRow("01.03.2025", "Friend", friendIban, "-80,00", "Urlaub", "P06"),
            // A bill on the day EUR moved from one exchange to another.
            bankRow("09.03.2025", "Shop", "AT000000000000000093", "-100,00", "Rechnung", "P07"),
    };
    const std::string bp = "Bitpanda Depot - Main", kr = "Kraken _";
    const std::vector<std::string> blockPit = {
            "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;Incoming Amount;"
            "Fee Asset (optional);Fee Amount (optional);Comment (optional);Trx. ID (optional);Source Type;Source Name",
            blockPitRow("04.01.2025 08:00:00", bp, "Non-Taxable In", "", "", "EUR", "50", "b01"),
            blockPitRow("04.01.2025 09:00:00", bp, "Trade", "EUR", "50", "BTC", "0.0005", "b02"),
            blockPitRow("04.02.2025 08:00:00", bp, "Non-Taxable In", "", "", "EUR", "50", "b03"),
            blockPitRow("04.02.2025 09:00:00", bp, "Trade", "EUR", "50", "BTC", "0.0005", "b04"),
            blockPitRow("11.01.2025 08:00:00", kr, "Non-Taxable In", "", "", "EUR", "500", "k01"),
            blockPitRow("06.01.2025 10:00:00", kr, "Trade", "EUR", "50", "ETH", "0.01", "k02"),
            blockPitRow("13.01.2025 10:00:00", kr, "Trade", "EUR", "50", "ETH", "0.01", "k03"),
            blockPitRow("08.02.2025 10:00:00", kr, "Trade", "EUR", "50", "ETH", "0.01", "k04"),
            blockPitRow("15.02.2025 10:00:00", kr, "Trade", "EUR", "50", "ETH", "0.01", "k05"),
            blockPitRow("10.03.2025 10:00:00", "Binance Depot", "Withdrawal", "EUR", "100", "", "", "n01"),
            blockPitRow("10.03.2025 12:00:00", "FTX", "Non-Taxable In", "", "", "EUR", "100", "x01"),
    };
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(blockPit, Mode::BlockPit, "tests.log", 0));
    const auto out = coreQuery("FLOWS");
    // The savings-plan debits and the Kraken transfer meet their deposits.
    CHECK(field(rowLine(out, "FK;", "2025-01-03", "-50"), 3) == "EXACT");
    CHECK(field(rowLine(out, "FK;", "2025-02-03", "-50"), 3) == "EXACT");
    CHECK(field(rowLine(out, "FK;", "2025-01-10", "-500"), 3) == "EXACT");
    // The friend's 50s are no buys' money, so the friend is no broker.
    CHECK(rowLine(out, "FK;", "2025-01-05", "-50").empty());
    CHECK(rowLine(out, "FK;", "2025-02-07", "-50").empty());
    CHECK(rowLine(out, "FK;", "2025-03-01", "-80").empty());
    // EUR moved between two exchanges is no bank money.
    CHECK(rowLine(out, "FK;", "2025-03-09", "-100").empty());
    CHECK((withPrefix(out, "FD;INVEST;") ==
           std::vector<std::string>{"FD;INVEST;kraken;500;1;2025-01-10;2025-01-10",
                                    "FD;INVEST;bitpanda;100;2;2025-01-03;2025-02-03"}));
    // The link names the place too, not the file.
    CHECK(field(rowLine(out, "FK;", "2025-01-10", "-500"), 10) == "kraken");
    clearAll();

    SECTION("flows: Bitpanda's own export links its deposits and payouts, not cash it set aside");
    const std::vector<std::string> bitpanda = {
            "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,Asset class",
            "b1,2025-01-04T09:00:00+01:00,deposit,incoming,50.00,EUR,-,EUR,Fiat",
            "b2,2025-01-04T10:00:00+01:00,buy,outgoing,50.00,EUR,0.0005,BTC,Cryptocurrency",
            "b3,2025-02-04T09:00:00+01:00,deposit,incoming,50.00,EUR,-,EUR,Fiat",
            "b4,2025-03-02T09:00:00+01:00,transfer,incoming,80.00,EUR,-,EUR,Fiat",
    };
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(bitpanda, Mode::BitpandaCsv, "tests.log", 0));
    const auto own = coreQuery("FLOWS");
    CHECK(field(rowLine(own, "FK;", "2025-01-03", "-50"), 3) == "EXACT");
    CHECK(field(rowLine(own, "FK;", "2025-02-03", "-50"), 3) == "EXACT");
    CHECK(rowLine(own, "FK;", "2025-03-01", "-80").empty());
    CHECK((withPrefix(own, "FD;INVEST;") ==
           std::vector<std::string>{"FD;INVEST;bitpanda;100;2;2025-01-03;2025-02-03"}));
    clearAll();

    SECTION("flows: the closest bank row gets an exact match");
    // The friend's 50 comes first by day, but the debit is one day from the deposit.
    const std::vector<std::string> bank2 = {
            kStmkHeader,
            bankRow("01.01.2025", "Friend", friendIban, "-50,00", "Essen", "Q01"),
            bankRow("05.01.2025", "Bitpanda GmbH", "AT000000000000000091", "-50,00", "Sparplan", "Q02"),
    };
    const std::vector<std::string> blockPit2 = {
            blockPit.front(),
            blockPitRow("06.01.2025 08:00:00", bp, "Non-Taxable In", "", "", "EUR", "50", "c01"),
    };
    CHECK(initWithData(bank2, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(blockPit2, Mode::BlockPit, "tests.log", 0));
    const auto out2 = coreQuery("FLOWS");
    CHECK(field(rowLine(out2, "FK;", "2025-01-05", "-50"), 3) == "EXACT");
    CHECK(rowLine(out2, "FK;", "2025-01-01", "-50").empty());
    clearAll();

    SECTION("flows: a partner with few matches among its payments is no broker");
    const std::vector<std::string> bank3 = {
            kStmkHeader,
            bankRow("01.01.2025", "Friend", friendIban, "-50,00", "A", "R01"),
            bankRow("01.02.2025", "Friend", friendIban, "-50,00", "B", "R02"),
            bankRow("01.03.2025", "Friend", friendIban, "-60,00", "C", "R03"),
            bankRow("01.04.2025", "Friend", friendIban, "-70,00", "D", "R04"),
            bankRow("01.05.2025", "Friend", friendIban, "-80,00", "E", "R05"),
    };
    const std::vector<std::string> tr = {
            trLines().front(),
            trRow("2025-01-02", "CUSTOMER_INPAYMENT", "50.000000", "t01"),
            trRow("2025-02-02", "CUSTOMER_INPAYMENT", "50.000000", "t02"),
            trRow("2025-06-30", "CUSTOMER_INPAYMENT", "300.000000", "t03"),
    };
    CHECK(initWithData(bank3, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(tr, Mode::TradeRepublic, "tests.log", 0));
    const auto out3 = coreQuery("FLOWS");
    // Two of the five payments inside the export's span matched: no spread.
    CHECK(rowLine(out3, "FK;", "2025-03-01", "-60").empty());
    CHECK(rowLine(out3, "FK;", "2025-05-01", "-80").empty());
    clearAll();

    SECTION("flows: a short-lived exchange account does not vouch for a partner alone");
    // A monthly 100 EUR to savings meets a one-day account's deposit and,
    // months later, one savings-plan account's deposit: 2 of 12 inside the latter.
    std::vector<std::string> bank4 = {kStmkHeader};
    for (int m = 1; m <= 12; ++m) {
        char day[32];
        std::snprintf(day, sizeof day, "03.%02d.2025", m);
        bank4.push_back(bankRow(day, "Sparkonto", "AT000000000000000089", "-100,00", "Sparen", "S" + std::to_string(m)));
    }
    bank4.push_back(bankRow("09.01.2025", "Bitpanda GmbH", "AT000000000000000091", "-50,00", "Sparplan", "S20"));
    bank4.push_back(bankRow("19.12.2025", "Bitpanda GmbH", "AT000000000000000091", "-50,00", "Sparplan", "S21"));
    const std::vector<std::string> blockPit4 = {
            blockPit.front(),
            blockPitRow("03.01.2025 12:00:00", "FTX", "Non-Taxable In", "", "", "EUR", "100", "d01"),
            blockPitRow("10.01.2025 08:00:00", bp, "Non-Taxable In", "", "", "EUR", "50", "d02"),
            blockPitRow("03.06.2025 12:00:00", bp, "Non-Taxable In", "", "", "EUR", "100", "d03"),
            blockPitRow("20.12.2025 08:00:00", bp, "Non-Taxable In", "", "", "EUR", "50", "d04"),
    };
    CHECK(initWithData(bank4, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(blockPit4, Mode::BlockPit, "tests.log", 0));
    const auto out4 = coreQuery("FLOWS");
    CHECK(field(rowLine(out4, "FK;", "2025-01-03", "-100"), 3) == "EXACT");
    CHECK(field(rowLine(out4, "FK;", "2025-06-03", "-100"), 3) == "EXACT");
    CHECK(rowLine(out4, "FK;", "2025-02-03", "-100").empty());
    CHECK(rowLine(out4, "FK;", "2025-12-03", "-100").empty());
    clearAll();

    SECTION("flows: money back from an exchange is no refund of spending");
    const std::vector<std::string> bank5 = {
            kStmkHeader,
            bankRow("10.01.2025", "Payward Ltd", "AT000000000000000092", "-500,00", "Kraken", "U01"),
            bankRow("20.01.2025", "Supermarkt", "", "-40,00", "", "U02"),
            // A withdrawal the export does not show.
            bankRow("25.01.2025", "Payward Ltd", "AT000000000000000092", "300,00", "Kraken", "U03"),
    };
    const std::vector<std::string> blockPit5 = {
            blockPit.front(),
            blockPitRow("11.01.2025 08:00:00", kr, "Non-Taxable In", "", "", "EUR", "500", "e01"),
    };
    CHECK(initWithData(bank5, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(blockPit5, Mode::BlockPit, "tests.log", 0));
    const auto out5 = coreQuery("FLOWS");
    // income 300, spend 40 (not -260), invest 500
    CHECK(monthLine(out5, "2025-01") == "FM;2025-01;300;40;0;0;500;0;-240;1");
    clearAll();
}

static void testFlowLinkedFixture() {
    SECTION("flows: the twin with its linked synthetic broker export");
    const auto twin = loadFixture("stmk_umsaetze.csv");
    const auto broker = loadFixture("tr_linked.csv");
    if (twin.empty() || broker.empty()) return;
    CHECK(initWithData(twin, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(broker, Mode::TradeRepublic, "tests.log", 0));
    const auto out = coreQuery("FLOWS");
    size_t exact = 0, cover = 0;
    for (const auto &l: withPrefix(out, "FK;")) {
        if (field(l, 3) == "EXACT") ++exact;
        if (field(l, 3) == "COVER") ++cover;
    }
    // The generator writes one deposit per outflow to its chosen partner:
    // every fifth one a euro short (a cover), the rest exact.
    CHECK(exact == 20);
    CHECK(cover == 5);
    clearAll();
}

//! Sum of the signed FS amounts of [month] on [side].
double sideSum(const std::vector<std::string> &out, const std::string &month, const std::string &side) {
    double sum = 0;
    for (const auto &l: withPrefix(out, "FS;" + month + ";" + side + ";")) {
        double v = 0;
        SheetSerde::parseDecimal(field(l, 5), v);
        sum += v;
    }
    return sum;
}

static void testFlowSankey() {
    SECTION("flows: the per-month money flow (FS) behind the Sankey");
    loadModel();
    auto out = coreQuery("FLOWS");
    // January: income per partner; card and bank spend per category (the
    // refund netted, the card settlement left out); invest per broker; the
    // saved rest. Money in = money out.
    CHECK((withPrefix(out, "FS;2025-01;") == std::vector<std::string>{
            "FS;2025-01;IN;INCOME;Employer GmbH;3000",
            "FS;2025-01;IN;INCOME;Bank;0.12",
            "FS;2025-01;OUT;CARD;GROCERIES;45",
            "FS;2025-01;OUT;CARD;DINING;42.5",
            "FS;2025-01;OUT;CARD;SUBSCRIPTIONS;9.99",
            "FS;2025-01;OUT;CARD;OTHER;1000",
            "FS;2025-01;OUT;FEE;-;4.9",
            "FS;2025-01;OUT;CASH;-;100",
            "FS;2025-01;OUT;INVEST;tr;750",
            "FS;2025-01;OUT;SAVE;-;1047.73"}));
    // March: the payout back from the broker nets against its transfer.
    CHECK(withPrefix(out, "FS;2025-03;OUT;INVEST;") == std::vector<std::string>{"FS;2025-03;OUT;INVEST;tr;400"});
    for (const char *m: {"2025-01", "2025-02", "2025-03", "2025-04", "2025-05"})
        CHECK_NEAR(sideSum(out, m, "IN"), sideSum(out, m, "OUT"), 0.001);

    // A user's category for a card or a bank merchant moves its band.
    CHECK(sheetSet("CM;o1;Bistro;TRAVEL"));
    CHECK(sheetSet("CM;o2;Me Savings;TRAVEL"));
    out = coreQuery("FLOWS");
    CHECK((withPrefix(out, "FS;2025-01;OUT;CARD;") == std::vector<std::string>{
            "FS;2025-01;OUT;CARD;GROCERIES;45", "FS;2025-01;OUT;CARD;SUBSCRIPTIONS;9.99",
            "FS;2025-01;OUT;CARD;TRAVEL;1042.5"}));
    CHECK(sheetDelete("CMo2"));
    CHECK(sheetDelete("CMo1"));

    // An own account: the transfer leaves the spend and is named apart; the
    // saved rest keeps it (it is still the user's money).
    const auto own = coreQuery("FLOWS;AT000000000000000055");
    CHECK(withPrefix(own, "FS;2025-01;OWN;") == std::vector<std::string>{"FS;2025-01;OWN;INTERNAL;Me Savings;1000"});
    CHECK(withPrefix(own, "FS;2025-01;OUT;SAVE;") == std::vector<std::string>{"FS;2025-01;OUT;SAVE;-;2047.73"});
    CHECK(withPrefix(own, "FS;2025-01;OUT;SPEND;Me Savings;").empty());
    CHECK_NEAR(sideSum(own, "2025-01", "IN"), sideSum(own, "2025-01", "OUT"), 0.001);
    clearAll();

    // A month spending more than came in: the saved rest is negative.
    const std::vector<std::string> bank = {
            kStmkHeader,
            bankRow("01.06.2025", "Employer GmbH", "AT000000000000000011", "1.000,00", "Gehalt", "N01"),
            bankRow("10.06.2025", "Car Dealer", "AT000000000000000088", "-1.600,00", "Auto", "N02"),
    };
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FS;2025-06;OUT;SAVE;") == std::vector<std::string>{"FS;2025-06;OUT;SAVE;-;-600"});
    CHECK_NEAR(sideSum(out, "2025-06", "IN"), sideSum(out, "2025-06", "OUT"), 0.001);
    clearAll();

    // Card rows only: no income known, no money flow.
    CHECK(initWithData(curveLines(), Mode::CurveCard, "tests.log", 0));
    CHECK(withPrefix(coreQuery("FLOWS"), "FS;").empty());
    clearAll();

    // The twin: every bank month balances, and only bank months carry FS.
    const auto twin = loadFixture("stmk_umsaetze.csv");
    if (twin.empty()) return;
    CHECK(initWithData(twin, Mode::Custom, "tests.log", 0));
    out = coreQuery("FLOWS");
    size_t months = 0;
    for (const auto &l: withPrefix(out, "FM;")) {
        const std::string m = field(l, 1);
        if (field(l, 9) != "1") {
            CHECK(withPrefix(out, "FS;" + m + ";").empty());
            continue;
        }
        CHECK_NEAR(sideSum(out, m, "IN"), sideSum(out, m, "OUT"), 0.001);
        if (!withPrefix(out, "FS;" + m + ";").empty()) ++months;
    }
    CHECK(months > 12);
    clearAll();
}

//! [daysAgo] days before today as the statement's "dd.mm.yyyy".
static std::string statementDay(long long daysAgo) {
    const std::string iso = DateUtil::isoDay(DateUtil::epochDay(SheetSerde::todayWallClock()) - daysAgo);
    return iso.substr(8, 2) + "." + iso.substr(5, 2) + "." + iso.substr(0, 4);
}

static void testFlowRaiseAlert() {
    SECTION("flows: a subscription raise notifies once per raise, recent raises only");
    const std::vector<std::string> base = {
            kStmkHeader,
            bankRow(statementDay(70), "Streaming AG", "DE000000000000000044", "-9,99", "Abo", "R01", "EUR", "MD1", "CR1"),
            bankRow(statementDay(40), "Streaming AG", "DE000000000000000044", "-9,99", "Abo", "R02", "EUR", "MD1", "CR1"),
            bankRow(statementDay(10), "Streaming AG", "DE000000000000000044", "-12,99", "Abo", "R03", "EUR", "MD1", "CR1"),
            // An old raise (the newest payment 100 days ago) stays silent.
            bankRow(statementDay(160), "Gym", "", "-30,00", "", "R04", "EUR", "MD2", "CR2"),
            bankRow(statementDay(130), "Gym", "", "-30,00", "", "R05", "EUR", "MD2", "CR2"),
            bankRow(statementDay(100), "Gym", "", "-35,00", "", "R06", "EUR", "MD2", "CR2"),
            // A cent-level rise is no raise.
            bankRow(statementDay(35), "Strom AG", "", "-60,00", "", "R07", "EUR", "MD3", "CR3"),
            bankRow(statementDay(5), "Strom AG", "", "-60,20", "", "R08", "EUR", "MD3", "CR3"),
    };
    CHECK(initWithData(base, Mode::Custom, "tests.log", 0));
    const std::string raised = "FIRED;RAISE;CR1;MD1;Streaming AG;9.99;12.99;" +
                               DateUtil::isoDay(DateUtil::epochDay(SheetSerde::todayWallClock()) - 10);
    CHECK((alertCheck() == std::vector<std::string>{raised}));
    CHECK(alertCheck().empty());

    // The latch is core-owned sheet state: saved, kept out of the own export.
    const std::tm today = SheetSerde::todayWallClock();
    const std::string text = DataHolder::getInstance().getSheet().serialize(today);
    CHECK(text.find("RX;CR1;MD1;") != std::string::npos);
    CHECK(DataHolder::getInstance().getSheet().serialize(today, false).find("RX;") == std::string::npos);
    BalanceSheet copy;
    CHECK(copy.parse(text) == 0);
    CHECK(copy.serialize(today) == text);
    CHECK(!sheetSet("RX;CR1;MD1;2025-01-01"));

    // A later raise of the same mandate notifies again.
    auto more = base;
    more.push_back(bankRow(statementDay(2), "Streaming AG", "DE000000000000000044", "-14,99", "Abo", "R09", "EUR",
                           "MD1", "CR1"));
    CHECK(appendWithData({kStmkHeader, more.back()}, Mode::Custom, "tests.log", 0));
    const auto again = alertCheck();
    CHECK(again.size() == 1 && field(again.front(), 5) == "12.99" && field(again.front(), 6) == "14.99");
    CHECK(alertCheck().empty());
    // The delete-all wipe drops the latches with the sheet.
    clearAll();
    sheetClear();
    CHECK(DataHolder::getInstance().getSheet().serialize(today).find("RX;") == std::string::npos);
}

static void testFlowSpendInSpending() {
    SECTION("flows: the spending views count the bank's spend, not its investments, moves or settlements");
    loadModel();
    // January: the supermarket less its refund, the savings transfer (no
    // registry), the subscription, the cash and the Curve payment; the TR
    // and Broker Zwei transfers, the card settlement and the fee are out.
    CHECK((coreQuery("SPEND;2025-01") == std::vector<std::string>{
            "CAT;GROCERIES;45;1", "CAT;DINING;42.5;1", "CAT;SUBSCRIPTIONS;9.99;1", "CAT;CASH;100;1",
            "CAT;OTHER;1000;1"}));
    const auto merchants = coreQuery("MERCHANTS;2025-01");
    for (const auto &l: merchants) {
        CHECK(l.find("Trade Republic") == std::string::npos && l.find("Broker Zwei") == std::string::npos &&
              l.find("Kontof") == std::string::npos);
    }
    CHECK(merchants.size() == 5);
    // February: the TR transfer out, the subscription and the Curve payment in.
    CHECK((coreQuery("SPEND;2025-02") == std::vector<std::string>{
            "CAT;SUBSCRIPTIONS;9.99;1", "CAT;ENTERTAINMENT;12;1"}));
    // The Spending total of a bank month equals the flows' spend + cash.
    double total = 0;
    for (const auto &l: coreQuery("SPEND;2025-01")) total += std::stod(field(l, 2));
    const std::string jan = monthLine(coreQuery("FLOWS"), "2025-01");
    CHECK(std::fabs(total - std::stod(field(jan, 3)) - std::stod(field(jan, 5))) < 0.005);
    // The same rows per day (the chart's spending line): refunds net, a
    // month's days sum to its Spending total, ascending, one line per day.
    for (const std::string m: {"2025-01", "2025-02"}) {
        double month = 0, days = 0;
        for (const auto &l: coreQuery("SPEND;" + m)) month += std::stod(field(l, 2));
        for (const auto &l: coreQuery("SPENDDAYS"))
            if (field(l, 1).substr(0, 7) == m) days += std::stod(field(l, 2));
        CHECK(month > 0 && std::fabs(month - days) < 0.005);
    }
    const auto spendDays = coreQuery("SPENDDAYS");
    CHECK(!spendDays.empty());
    for (size_t i = 0; i < spendDays.size(); ++i) {
        CHECK(field(spendDays[i], 0) == "DAY" && field(spendDays[i], 1).size() == 10);
        if (i > 0) CHECK(field(spendDays[i - 1], 1) < field(spendDays[i], 1));
    }
    // All months at once: the same total as the days.
    double all = 0, everyDay = 0;
    for (const auto &l: coreQuery("SPEND;ALL")) all += std::stod(field(l, 2));
    for (const auto &l: spendDays) everyDay += std::stod(field(l, 2));
    CHECK(all > 0 && std::fabs(all - everyDay) < 0.005);
    // A merchant's rows: every payment and refund of all months, each row under one merchant.
    std::set<std::string> seen;
    for (const auto &l: coreQuery("MERCHANTS;ALL")) {
        const auto ids = coreQuery("MERCHANTROWS;" + field(l, 1));
        CHECK(ids.size() >= static_cast<size_t>(std::stoi(field(l, 4))));
        // The supermarket: its payment and its refund.
        if (field(l, 2) == "GROCERIES") CHECK(ids.size() == 2);
        for (const auto &id: ids) CHECK(field(id, 0) == "MROW" && std::stoi(field(id, 1)) > 0 && seen.insert(id).second);
    }
    CHECK(!seen.empty());
    CHECK(coreQuery("MERCHANTROWS;Nobody").empty());
    CHECK(coreQuery("MERCHANTROWS").empty());
    // A re-filed bank partner moves with its payments; an own account leaves.
    CHECK(sheetSet("CM;o1;Me Savings;SHOPPING"));
    CHECK((coreQuery("SPEND;2025-01") == std::vector<std::string>{
            "CAT;GROCERIES;45;1", "CAT;DINING;42.5;1", "CAT;SHOPPING;1000;1", "CAT;SUBSCRIPTIONS;9.99;1",
            "CAT;CASH;100;1"}));
    // The way back to "automatic": the entry is found by the group, whatever text the newest payment shows.
    CHECK(coreQuery("OVERRIDES;Me Savings") == std::vector<std::string>{"OVR;o1"});
    CHECK(coreQuery("OVERRIDES;ME SAVINGS") == std::vector<std::string>{"OVR;o1"});
    CHECK(coreQuery("OVERRIDES;Nobody").empty());
    CHECK(coreQuery("OVERRIDES").empty());
    CHECK(sheetSet("CM;o2;Amazon.de;GROCERIES"));
    CHECK(coreQuery("OVERRIDES;Amazon.com") == std::vector<std::string>{"OVR;o2"});
    CHECK(sheetSet("MA;m1;Amazon.de;Corner Shop"));
    CHECK(sheetSet("CM;o3;Corner Shop;DINING"));
    CHECK((coreQuery("OVERRIDES;Corner Shop") == std::vector<std::string>{"OVR;o2", "OVR;o3"}));
    for (const char *id: {"CMo2", "CMo3", "MAm1"}) CHECK(sheetDelete(id));
    CHECK(sheetSet("OA;oa-1;AT000000000000000055;Savings"));
    for (const auto &l: coreQuery("SPEND;2025-01")) CHECK(field(l, 1) != "SHOPPING");
    clearAll();
    sheetClear();

    // The bank's own categories, read from the partner and the purpose.
    const std::vector<std::string> rent = {
            kStmkHeader,
            bankRow(statementDay(0), "Hausverwaltung Muster", "AT000000000000000091", "-950,00", "Miete", "H01"),
            bankRow(statementDay(0), "Wiener Städtische", "AT000000000000000092", "-45,00", "Polizze 123", "H02"),
            bankRow(statementDay(0), "Muster Bank", "AT000000000000000093", "-200,00", "Kreditrate", "H03"),
            bankRow(statementDay(0), "Finanzamt Graz", "AT000000000000000094", "-300,00", "Einkommensteuer", "H04"),
    };
    CHECK(initWithData(rent, Mode::Custom, "tests.log", 0));
    const std::string month = DateUtil::isoDay(DateUtil::epochDay(SheetSerde::todayWallClock())).substr(0, 7);
    CHECK((coreQuery("SPEND;" + month) == std::vector<std::string>{
            "CAT;HOUSING;950;1", "CAT;INSURANCE;45;1", "CAT;LOANS;200;1", "CAT;TAXES;300;1"}));
    CHECK((coreQuery("SPENDDAYS") == std::vector<std::string>{
            "DAY;" + DateUtil::isoDay(DateUtil::epochDay(SheetSerde::todayWallClock())) + ";1495"}));
    // A budget counts the bank part, names it, and alerts on it.
    CHECK(sheetSet("BG;b1;HOUSING;900"));
    CHECK((coreQuery("BUDGETS;" + month) == std::vector<std::string>{"BUD;b1;HOUSING;900;950;105.56;950"}));
    CHECK((alertCheck() == std::vector<std::string>{"FIRED;BUDGET;b1;HOUSING;100;950;900"}));
    clearAll();
    sheetClear();
}

static void testFlowGapAndAnchor() {
    SECTION("flows: a month without rows is no zero month; an anchor before the first row opens the series");
    // Thirteen months of salary and spend, May 2025 without any row (a missing statement).
    std::vector<std::string> bank = {kStmkHeader};
    int ref = 0;
    for (int i = 0; i < 13; ++i) {
        const int month = i % 12 + 1, year = 2025 + i / 12;
        if (year == 2025 && month == 5) continue;
        char mm[3];
        std::snprintf(mm, sizeof mm, "%02d", month);
        const std::string tail = std::string(".") + mm + "." + std::to_string(year);
        bank.push_back(bankRow("02" + tail, "Employer GmbH", "AT000000000000000011", "3.000,00", "Gehalt",
                               "G" + std::to_string(++ref)));
        bank.push_back(bankRow("28" + tail, "Supermarkt", "", "-1.000,00", "", "G" + std::to_string(++ref)));
    }
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    const auto out = coreQuery("FLOWS");
    // The average is over the eleven months that have rows, not short by a twelfth.
    const auto fr = withPrefix(out, "FR;");
    CHECK(fr.size() == 1 && field(fr.front(), 1) == "1000" && field(fr.front(), 2) == "2000" &&
          field(fr.front(), 3) == "11");
    CHECK(monthLine(out, "2025-05").empty() || field(monthLine(out, "2025-05"), 9) == "1");

    // A balance asserted before the first imported row is the series' first point.
    const auto account = coreQuery("BANK").front();
    const std::string name = account.substr(5, account.find(';', 5) - 5);
    CHECK(sheetSet("BK;bk-1;" + name + ";2024-11-30;5000"));
    const auto series = coreQuery("BANKSERIES");
    CHECK(!series.empty() && series.front() == "BD;2024-11-30;5000");
    CHECK(series.size() > 1 && series[1] == "BD;2025-01-02;8000");
    clearAll();
    sheetClear();
}

//! The stored USD row of bankLines().
const BaseTransaction *usdRow() {
    for (const auto &tx: DataHolder::getInstance().getTransactionManager()->getCardTransactions())
        if (tx.getCurrencyType() == "USD") return &tx;
    return nullptr;
}

//! The FJ lines of an employer paying [eur] on the 1st of each month from January 2024 on.
static std::vector<std::string> jumpsOf(const std::vector<int> &eur) {
    std::vector<std::string> bank{kStmkHeader};
    for (size_t i = 0; i < eur.size(); ++i) {
        const int year = 2024 + static_cast<int>(i) / 12, month = static_cast<int>(i) % 12 + 1;
        char day[32];
        std::snprintf(day, sizeof day, "01.%02d.%d", month, year);
        bank.push_back(bankRow(day, "Employer GmbH", "AT000000000000000011", std::to_string(eur[i]) + ",00", "Gehalt",
                               "S" + std::to_string(i)));
    }
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    return withPrefix(coreQuery("FLOWS"), "FJ;");
}

static void testFlowSpecialSalaries() {
    const std::string key = "FJ;AT000000000000000011;";
    SECTION("flow: the 13th and 14th salary are no raise, the month after them no cut");
    CHECK(jumpsOf({3000, 3000, 3000, 3000, 3000, 6100, 3000, 3000, 3000, 3000, 6100, 3000, 3000}).empty());
    SECTION("flow: four special payments a year, one in the first month of the data");
    CHECK(jumpsOf({4500, 3000, 3000, 4500, 3000, 3000, 4500, 3000, 3000, 4500, 3000, 3000}).empty());
    SECTION("flow: two special payments in a row are no level either");
    CHECK(jumpsOf({3000, 3000, 6100, 6100, 3000, 3000, 3000}).empty());
    SECTION("flow: a raise around a special payment is one raise, from the old level");
    CHECK((jumpsOf({3000, 3000, 3000, 6100, 3300, 3300, 3300, 6700, 3300}) ==
           std::vector<std::string>{key + "2024-05-01;3000;3300"}));
    SECTION("flow: a raise between four special payments a year is still found");
    CHECK((jumpsOf({3000, 3000, 4500, 3000, 3000, 4500, 3300, 3300, 4900, 3300, 3300, 4900}) ==
           std::vector<std::string>{key + "2024-07-01;3000;3300"}));
    SECTION("flow: a lasting cut stays a cut");
    CHECK((jumpsOf({3000, 3000, 3000, 2000, 2000, 2000}) == std::vector<std::string>{key + "2024-04-01;3000;2000"}));
}

static void testFlowRefundNeedsAPayment() {
    const auto figures = [](std::vector<std::string> rows, const std::string &month) {
        rows.insert(rows.begin(), kStmkHeader);
        CHECK(initWithData(rows, Mode::Custom, "tests.log", 0));
        const std::string line = monthLine(coreQuery("FLOWS"), month);
        clearAll();
        return field(line, 2) + "|" + field(line, 3);
    };
    const char *employer = "AT000000000000000011";
    std::vector<std::string> salaries;
    for (int m = 1; m <= 6; ++m)
        salaries.push_back(bankRow("02.0" + std::to_string(m) + ".2025", "Employer GmbH", employer, "3.000,00", "Gehalt",
                                   "S" + std::to_string(m)));
    SECTION("flows: one payment to the employer leaves every salary income");
    auto rows = salaries;
    rows.push_back(bankRow("10.03.2025", "Employer GmbH", employer, "-12,00", "Kantine", "K1"));
    for (const char *month: {"2025-01", "2025-02", "2025-04", "2025-06"}) CHECK(figures(rows, month) == "3000|0");
    CHECK(figures(rows, "2025-03") == "3000|12");
    SECTION("flows: a large advance paid back to the employer does not either");
    rows = salaries;
    rows.push_back(bankRow("10.03.2025", "Employer GmbH", employer, "-5.000,00", "Vorschuss", "K2"));
    CHECK(figures(rows, "2025-04") == "3000|0");
    SECTION("flows: a refund is at most what was paid before it");
    rows = {bankRow("05.01.2025", "Shop", "", "-80,00", "Kauf", "R1"), bankRow("09.01.2025", "Shop", "", "50,00", "Retoure", "R2"),
            bankRow("09.02.2025", "Shop", "", "40,00", "Gewinnspiel", "R3"), bankRow("09.03.2025", "Shop", "", "-10,00", "Kauf", "R4")};
    CHECK(figures(rows, "2025-01") == "0|30");
    CHECK(figures(rows, "2025-02") == "40|0");
    SECTION("flows: money in before the first payment is no refund; on the same day it is");
    rows = {bankRow("05.01.2025", "Verein", "", "70,00", "Preis", "V1"), bankRow("05.02.2025", "Verein", "", "-90,00", "Beitrag", "V2"),
            bankRow("05.02.2025", "Verein", "", "90,00", "Storno", "V3")};
    CHECK(figures(rows, "2025-01") == "70|0");
    CHECK(figures(rows, "2025-02") == "0|0");
}

static void testFlowForeignCurrency() {
    SECTION("flows: a bank row in another currency counts in EUR at its booking day's rate");
    TransactionParser::setFxRates({});
    CHECK(initWithData(bankLines(), Mode::Custom, "tests.log", 0));
    CHECK(coreQuery("FXNEEDS") == std::vector<std::string>{"USD;1"});
    CHECK((withPrefix(coreQuery("FLOWS"), "FW;") == std::vector<std::string>{"FW;FOREIGN;1"}));
    const auto unrated = SheetSerde::splitLine(coreQuery("BANK").front());
    const auto unratedDays = coreQuery("BANKSERIES");
    const BaseTransaction *row = usdRow();
    CHECK(row != nullptr);
    if (row == nullptr) return;
    const std::string key = Flow::rowKey(*row);

    // The rate arrives: the same file again converts the stored row in place.
    TransactionParser::setFxRates({"USD;2025-03-20;0.9"});
    CHECK(appendWithData(bankLines(), Mode::Custom, "tests.log", 0));
    CHECK(DataHolder::getInstance().getTransactionManager()->getCardTransactions().size() == bankLines().size() - 1);
    CHECK(coreQuery("FXNEEDS").empty());
    CHECK(withPrefix(coreQuery("FLOWS"), "FW;").empty());

    // A fresh parse with the rate at hand.
    CHECK(initWithData(bankLines(), Mode::Custom, "tests.log", 0));
    TransactionParser::setFxRates({});
    row = usdRow();
    CHECK(row != nullptr);
    if (row == nullptr) return;
    // The row keeps its own amount, and with it the key a taught link holds.
    CHECK_NEAR(static_cast<double>(row->getAmount()), -20.0, 1e-9);
    CHECK_NEAR(static_cast<double>(row->getNativeAmount()), -18.0, 1e-9);
    CHECK(row->getNotes() == "EUR (USD -20)");
    CHECK(Flow::rowKey(*row) == key);
    CHECK(coreQuery("FXNEEDS").empty());
    const auto out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FW;").empty());
    CHECK(field(monthLine(out, "2025-03"), 3) == "427.99");   // 9.99 + 400 to TR (no TR file here) + 20 USD * 0.9
    CHECK(withPrefix(coreQuery("MERCHANTS;2025-03"), "MER;Shop US;SHOPPING;18;").size() == 1);
    const auto rated = SheetSerde::splitLine(coreQuery("BANK").front());
    CHECK_NEAR(std::stod(rated[2]), std::stod(unrated[2]) - 18.0, 1e-6);   // balance
    CHECK_NEAR(std::stod(rated[3]), std::stod(unrated[3]) + 18.0, 1e-6);   // spent
    CHECK_NEAR(std::stod(rated[5]), std::stod(unrated[5]) + 18.0, 1e-6);   // out
    const auto days = coreQuery("BANKSERIES");
    CHECK(days.size() == unratedDays.size() + 1);

    // The converted row survives a restart.
    const std::string dir = "flow_fx_save/";
    std::filesystem::create_directories(dir);
    CHECK(save(dir));
    clearAll();
    loadData(dir);
    CHECK(coreQuery("BANK").front() == [&] {
        std::string line = rated[0];
        for (size_t i = 1; i < rated.size(); ++i) line += ";" + rated[i];
        return line;
    }());
    CHECK(coreQuery("FXNEEDS").empty());
    std::filesystem::remove_all(dir);
    clearAll();
}

//! A broker or card row for a hand-built ledger.
static BaseTransaction flowRow(int month, int day, const std::string &currency, double amount, double native,
                               const std::string &hash, TransactionType ordinal, const std::string &type,
                               const std::string &source) {
    TransactionStruct s;
    s.transactionHash = hash;
    s.transactionDate.tm_year = 125;
    s.transactionDate.tm_mon = month - 1;
    s.transactionDate.tm_mday = day;
    s.currencyType = currency;
    s.amount = amount;
    s.nativeAmount = native;
    s.transactionType = ordinal;
    s.transactionTypeString = type;
    s.source = source;
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    return tx;
}

//! The flows of the [bank] statement rows next to more [card] and [ledger] rows.
static std::vector<std::string> flowsWith(std::vector<std::string> bank, const std::vector<BaseTransaction> &card,
                                          const std::vector<BaseTransaction> &ledger) {
    bank.insert(bank.begin(), kStmkHeader);
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    auto cards = DataHolder::getInstance().getTransactionManager()->getCardTransactions();
    cards.insert(cards.end(), card.begin(), card.end());
    Flow::Input in;
    in.card = &cards;
    in.ledger = &ledger;
    auto out = Flow::lines(in);
    clearAll();
    return out;
}

static void testFlowBatches() {
    SECTION("flows: Curve batches of consecutive days are each their own day's payments");
    const auto lines = flowsWith({bankRow("02.01.2025", "", "", "-30,00", "CRV*Curve", "C1"),
                                  bankRow("03.01.2025", "", "", "-12,00", "CRV*Curve", "C2")},
                                 {}, {});
    CHECK(field(monthLine(lines, "2025-01"), 3) == "42");
    std::vector<std::string> curve = {curveLines().front()};
    const auto pay = [&](const char *day, const char *shop, const char *eur) {
        curve.push_back(std::string(day) + " 12:00:00," + shop + "," + eur + ",EUR," + eur +
                        ",EUR,Curve Blue,1111,Approved,Dining,");
    };
    pay("2025-01-01", "Cafe", "10.00");
    pay("2025-01-01", "Bakery", "20.00");
    pay("2025-01-02", "Kiosk", "5.00");
    pay("2025-01-02", "Diner", "7.00");
    CHECK(initWithData(std::vector<std::string>{kStmkHeader, bankRow("02.01.2025", "", "", "-30,00", "CRV*Curve", "C1"),
                                                bankRow("03.01.2025", "", "", "-12,00", "CRV*Curve", "C2")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(curve, Mode::CurveCard, "tests.log", 0));
    CHECK(field(monthLine(coreQuery("FLOWS"), "2025-01"), 3) == "42");
    clearAll();
    // A weekend settled in one debit still links.
    CHECK(initWithData(std::vector<std::string>{kStmkHeader, bankRow("03.01.2025", "", "", "-42,00", "CRV*Curve", "C1")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(curve, Mode::CurveCard, "tests.log", 0));
    CHECK(field(monthLine(coreQuery("FLOWS"), "2025-01"), 3) == "42");
    clearAll();
}

//! A payment with Trade Republic's own card, as its export writes it.
std::string trCardRow(const std::string &day, const std::string &shop, const std::string &amount, const std::string &id) {
    return "\"" + day + "T06:28:28.822687Z\",\"" + day + "\",\"DEFAULT\",\"CASH\",\"CARD_TRANSACTION\",\"\",\"" + shop +
           "\",\"\",\"\",\"\",\"" + amount + "\",\"\",\"\",\"EUR\",\"\",\"\",\"\",\"TR Card Transaction\",\"" + id +
           "\",\"\",\"\",\"\",\"5942\"";
}

static void testFlowCurveOverBrokerCard() {
    using Rows = std::vector<std::string>;
    const auto spent = [] {
        double sum = 0;
        for (const auto &line: coreQuery("SPEND;ALL"))
            if (line.rfind("CAT;", 0) == 0) sum += std::stod(field(line, 2));
        return std::round(sum * 100) / 100;
    };
    const auto curveFile = [](const Rows &pays) {
        Rows out{curveLines().front()};
        for (const auto &pay: pays) out.push_back(pay + ",Some Card,1111,Approved,Shopping,");
        return out;
    };
    const auto trFile = [](const Rows &rows) {
        Rows out{trLines().front()};
        out.insert(out.end(), rows.begin(), rows.end());
        return out;
    };
    const auto book = [](const std::vector<std::pair<Rows, int>> &files) {
        DataHolder::getInstance().resetForTests();
        bool first = true;
        for (const auto &[rows, mode]: files) {
            CHECK(first ? initWithData(rows, mode, "tests.log", 0) : appendWithData(rows, mode, "tests.log", 0));
            first = false;
        }
    };
    // [curve]: "<day> 12:00:00,<shop>,<eur>,EUR,<eur>,EUR"
    const Rows curve = curveFile({"2025-06-01 12:00:00,Amazon,6.70,EUR,6.70,EUR", "2025-06-01 12:00:00,Kiosk,3.00,EUR,3.00,EUR"});
    const Rows tr = trFile({trCardRow("2025-06-02", "CRV*AMZN Mktp DE", "-6.700000", "c1"),
                            trCardRow("2025-06-02", "Bakery", "-3.000000", "c2")});

    SECTION("curve + broker card: a payment in both counts once, in either order");
    for (const bool curveFirst: {true, false}) {
        if (curveFirst) book({{curve, Mode::CurveCard}, {tr, Mode::TradeRepublic}});
        else book({{tr, Mode::TradeRepublic}, {curve, Mode::CurveCard}});
        // 6.70 once, the Kiosk's 3.00 and the bakery's 3.00: the card does not name Curve there.
        CHECK(spent() == 12.7);
        CHECK(field(monthLine(coreQuery("FLOWS"), "2025-06"), 3) == "12.7");
        // The broker's cash did pay it: the rows stay.
        CHECK(DataHolder::getInstance().getTransactionManager()->getCardTransactions().size() == 4);
        CHECK_NEAR(DataHolder::getInstance().getTransactionManager()->getWallets().at("EUR").getBalance(), -9.7, 1e-9);
    }

    SECTION("curve + broker card: a card row booked without its shop takes it from the next export, once");
    book({{curve, Mode::CurveCard},
          {trFile({trCardRow("2025-06-02", "", "-6.700000", "c1"), trCardRow("2025-06-02", "", "-3.000000", "c2")}), Mode::TradeRepublic},
          {tr, Mode::TradeRepublic}});
    CHECK(spent() == 12.7);
    {
        TransactionManager &tm = *DataHolder::getInstance().getTransactionManager();
        CHECK(tm.getCardTransactions().size() == 4 && tm.getTransactions().size() == 2);
        CHECK_NEAR(tm.getWallets().at("EUR").getBalance(), -9.7, 1e-9);
        for (const auto *rows: {&tm.getCardTransactions(), &tm.getTransactions()})
            CHECK(std::count_if(rows->begin(), rows->end(), [](const auto &tx) { return tx.getTransactionData().description == "CRV*AMZN Mktp DE"; }) == 1);
        const auto &held = tm.getCardWallets().at("Trade Republic").getTransactions();
        CHECK(held.size() == 2 && std::none_of(held.begin(), held.end(), [](const auto &tx) { return tx.getTransactionData().description == "TR Card Transaction"; }));
    }
    appendWithData(tr, Mode::TradeRepublic, "tests.log", 0);   // nothing left to name
    CHECK(DataHolder::getInstance().getTransactionManager()->getCardTransactions().size() == 4);

    SECTION("curve + broker card: without a partner the card's row counts");
    book({{tr, Mode::TradeRepublic}});
    CHECK(spent() == 9.7);
    book({{curveFile({"2025-05-01 12:00:00,Cafe,6.70,EUR,6.70,EUR"}), Mode::CurveCard}, {tr, Mode::TradeRepublic}});
    CHECK(spent() == 16.4);
    // One Curve payment stands for one of the two.
    book({{curveFile({"2025-06-01 12:00:00,Amazon,6.70,EUR,6.70,EUR"}), Mode::CurveCard},
          {trFile({trCardRow("2025-06-02", "CRV*AMZN Mktp DE", "-6.700000", "c1"),
                   trCardRow("2025-06-03", "CRV*AMZN Mktp DE", "-6.700000", "c2")}), Mode::TradeRepublic}});
    CHECK(spent() == 13.4);

    SECTION("curve + broker card: a Curve row that stands for a Crypto.com card row takes no broker row too");
    {
        const std::pair<Rows, int> curvePart{curveFile({"2025-06-01 12:00:00,Amazon,6.70,EUR,6.70,EUR"}), Mode::CurveCard};
        const std::pair<Rows, int> cardPart{Rows{CDC_HEADER, "2025-06-02 09:00:00,CRV*Amazon,VISA,-6.70,,,EUR,-6.70,0,"}, Mode::Card};
        const std::pair<Rows, int> brokerPart{trFile({trCardRow("2025-06-03", "CRV*AMZN Mktp DE", "-6.700000", "c1")}), Mode::TradeRepublic};
        book({curvePart, cardPart, brokerPart});
        CHECK(spent() == 13.4);
        book({curvePart, brokerPart, cardPart});
        CHECK(spent() == 13.4);
        CHECK(field(monthLine(coreQuery("FLOWS"), "2025-06"), 3) == "13.4");
    }

    SECTION("curve + broker card: the bank did not pay what the broker's card paid");
    book({{Rows{kStmkHeader, bankRow("02.06.2025", "", "", "-6,70", "CRV*Amazon", "Q1")}, Mode::Custom},
          {curveFile({"2025-06-01 12:00:00,Amazon,6.70,EUR,6.70,EUR"}), Mode::CurveCard},
          {trFile({trCardRow("2025-06-02", "CRV*AMZN Mktp DE", "-6.700000", "c1")}), Mode::TradeRepublic}});
    // Two charges, one payment known to Curve: the other one counts from the bank.
    CHECK(spent() == 13.4);

    SECTION("curve + broker card: a mapped card file, too");
    const auto onJune = [](int day) {
        std::tm t{};
        t.tm_year = 125;
        t.tm_mon = 5;
        t.tm_mday = day;
        t.tm_hour = 10;
        return t;
    };
    BaseTransaction card, routed;
    TransactionStruct s;
    s.transactionId = 1;
    s.transactionDate = onJune(2);
    s.currencyType = "EUR";
    s.amount = s.nativeAmount = -6.7L;
    s.description = "CRV*Amazon";
    s.transactionHash = "mp:card:CARD";
    s.notes = "EUR";
    s.source = RowSourceTag::kMapped;
    card.fromTransactionStruct(s);
    s.transactionId = 2;
    s.transactionDate = onJune(1);
    s.amount = s.nativeAmount = 6.7L;
    s.description = "Amazon";
    s.transactionHash = "Some Card1111";
    s.notes = "Shopping: ";
    s.source = RowSourceTag::kCurve;
    routed.fromTransactionStruct(s);
    const auto rows = Spending::rowsFrom({card, routed});
    CHECK(rows.size() == 1 && rows.front().transactionId == 2);
    CHECK(Spending::rowsFrom({card}).size() == 1);
    clearAll();
}

static void testFlowTopUpTakesTheClosestDay() {
    SECTION("flows: a card top-up is paid by the transfer of its day, not by an equal purchase before it");
    const auto out = flowsWith({bankRow("01.03.2025", "Supermarkt", "", "-100,00", "Einkauf", "T1"),
                                bankRow("04.03.2025", "Crypto.com", "", "-100,00", "Aufladung", "T2"),
                                bankRow("20.03.2025", "Crypto.com", "", "-100,00", "Aufladung", "T3")},
                               {flowRow(3, 20, "EUR", 100, 100, "", NONE, "EUR -> EUR", RowSourceTag::kCard), flowRow(3, 4, "EUR", 100, 100, "", NONE, "EUR -> EUR", RowSourceTag::kCard)}, {});
    std::string shop, topUp;
    for (const auto &l: withPrefix(out, "FK;")) {
        if (l.find("2025-03-01") != std::string::npos) shop = l;
        if (l.find("2025-03-04") != std::string::npos) topUp = l;
    }
    CHECK(topUp.find("TOPUP") != std::string::npos);
    CHECK(shop.find("TOPUP") == std::string::npos);
    const auto fk = withPrefix(out, "FK;");
    CHECK(std::count_if(fk.begin(), fk.end(), [](const std::string &l) { return l.find("TOPUP") != std::string::npos; }) == 2);
}

static void testFlowDayOnlyBroker() {
    SECTION("flows: a deposit and a buy on one day of a date-only broker file are no trade pair");
    const auto mapped = [](int day, const char *kind, const std::string &cur, double amount, double native, TransactionType t) {
        return flowRow(1, day, cur, amount, native, std::string("mp:brk:") + kind, t, "Broker", RowSourceTag::kMapped);
    };
    const std::vector<std::string> bank = {bankRow("02.01.2025", "Broker Zwei", "DE000000000000000033", "-1.000,00", "Einzahlung", "D1")};
    const auto out = flowsWith(bank, {}, {mapped(2, "DEPOSIT", "EUR", 1000, 1000, crypto_deposit),
                                          mapped(2, "BUY", "EUR", -800, 0, crypto_purchase),
                                          mapped(2, "BUY", "IE00B4L5Y983", 8, 800, crypto_purchase)});
    CHECK(field(monthLine(out, "2025-01"), 6) == "1000");
    CHECK(field(monthLine(out, "2025-01"), 3) == "0");
}

static void testFlowBrokerSpending() {
    SECTION("flows: card payments, refunds and fees at a broker are no payouts or deposits of a bank row");
    std::vector<std::string> tr = {trLines().front(), trRow("2025-03-10", "CARD_TRANSACTION", "-50.000000", "c01"),
                                   trRow("2025-04-10", "CARD_TRANSACTION", "-20.000000", "c02"),
                                   trRow("2025-05-10", "CARD_TRANSACTION", "30.000000", "c03")};
    const char *friendIban = "AT000000000000000088";
    CHECK(initWithData(std::vector<std::string>{kStmkHeader,
                                                bankRow("11.03.2025", "Friend", friendIban, "50,00", "Essen", "P1"),
                                                bankRow("11.04.2025", "Friend", friendIban, "20,00", "Kino", "P2"),
                                                bankRow("12.05.2025", "Strom AG", "", "-30,00", "Strom", "P3"),
                                                bankRow("20.05.2025", "Friend", friendIban, "77,00", "Urlaub", "P4")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(tr, Mode::TradeRepublic, "tests.log", 0));
    const auto cards = coreQuery("FLOWS");
    CHECK(std::none_of(cards.begin(), cards.end(), [](const std::string &l) { return l.find(";INVEST;") != std::string::npos; }));
    CHECK(field(monthLine(cards, "2025-03"), 2) == "50");
    CHECK(field(monthLine(cards, "2025-04"), 2) == "20");
    CHECK(field(monthLine(cards, "2025-05"), 2) == "77");
    CHECK(field(monthLine(cards, "2025-05"), 3) == "30");
    clearAll();

    const auto row = [](const std::string &hash, const char *type, const char *source) {
        return flowRow(3, 10, "EUR", -12, -12, hash, STRING, type, source);
    };
    const std::vector<std::string> paid = {bankRow("11.03.2025", "Friend", friendIban, "12,00", "Kaffee", "P5")};
    for (const auto &spent: {row("mp:brk:FEE:1", "Broker FEE", RowSourceTag::kMapped),
                             row("mp:brk:TAX:1", "Broker TAX", RowSourceTag::kMapped),
                             row("mp:brk:CARD:1", "Broker CARD", RowSourceTag::kMapped),
                             // A private-market order: the cash stays at the broker.
                             row("tr:x:1", "Trade Republic Handel", RowSourceTag::kTradeRepublic)}) {
        const auto out = flowsWith(paid, {}, {spent});
        CHECK(std::none_of(out.begin(), out.end(), [](const std::string &l) { return l.find(";INVEST;") != std::string::npos; }));
        CHECK(field(monthLine(out, "2025-03"), 2) == "12");
    }
    // A withdrawal still is one.
    const auto payout = flowsWith(paid, {}, {row("mp:brk:WITHDRAWAL:1", "Broker WITHDRAWAL", RowSourceTag::kMapped)});
    CHECK(field(monthLine(payout, "2025-03"), 2) == "0");
}

static void testFlowCutMonths() {
    SECTION("flows: a cut first month and a missing statement with a card payment stay out of the averages");
    const auto bankOf = [](int firstMonth, int skip) {
        std::vector<std::string> bank;
        int ref = 0;
        for (int i = 0; i < 13; ++i) {
            const int month = i % 12 + 1, year = 2025 + i / 12;
            if (i == skip) continue;
            char day[16];
            const auto at = [&](int d) { std::snprintf(day, sizeof day, "%02d.%02d.%d", d, month, year); return std::string(day); };
            if (i != firstMonth) bank.push_back(bankRow(at(1), "Vermieter", "", "-1.000,00", "Miete", "R" + std::to_string(++ref)));
            bank.push_back(bankRow(at(28), "Employer GmbH", "AT000000000000000011", "3.000,00", "Gehalt", "R" + std::to_string(++ref)));
        }
        bank.insert(bank.begin(), kStmkHeader);
        return bank;
    };
    // January 2025 starts on the 28th; the last month is January 2026.
    auto bank = bankOf(0, -1);
    bank.resize(bank.size() - 2);   // ends with December: twelve months, the first one cut
    CHECK(initWithData(bank, Mode::Custom, "tests.log", 0));
    auto fr = withPrefix(coreQuery("FLOWS"), "FR;");
    CHECK(fr.empty() || (field(fr.front(), 1) == "1000" && field(fr.front(), 2) == "2000"));
    clearAll();
    CHECK(initWithData(bankOf(-1, 4), Mode::Custom, "tests.log", 0));
    CHECK(appendWithData({curveLines().front(),
                          "2025-05-11 12:00:00,Bistro,10.00,EUR,10.00,EUR,Curve Blue,1111,Approved,Dining,"},
                         Mode::CurveCard, "tests.log", 0));
    fr = withPrefix(coreQuery("FLOWS"), "FR;");
    CHECK(fr.size() == 1 && field(fr.front(), 1) == "1000" && field(fr.front(), 2) == "2000" && field(fr.front(), 3) == "11");
    clearAll();
}

static void testFlowWords() {
    SECTION("flows: fee and cash words in capitals, and never inside another word");
    const auto out = flowsWith({bankRow("02.01.2025", "", "", "-5,10", "KONTOFÜHRUNG", "W1"),
                                bankRow("03.01.2025", "", "", "-5,30", "BANKGEBÜHR", "W2"),
                                bankRow("04.01.2025", "Netz AG", "", "-80,00", "Netznutzungsentgelt", "W3"),
                                bankRow("05.01.2025", "Installateur", "", "-400,00", "Störungsbehebung Heizung", "W4"),
                                bankRow("06.01.2025", "Kiosk", "", "-33,00", "Bargeldlose Zahlung", "W5"),
                                bankRow("07.01.2025", "", "", "-50,00", "BARGELDBEHEBUNG 1010", "W6"),
                                bankRow("08.01.2025", "", "", "-1,00", "Entgelt", "W7"),
                                bankRow("09.01.2025", "", "", "-20,00", "Behebung Filiale", "W8")},
                               {}, {});
    const std::string jan = monthLine(out, "2025-01");
    CHECK(field(jan, 3) == "513");    // spend
    CHECK(field(jan, 4) == "11.4");   // fees
    CHECK(field(jan, 5) == "70");     // cash

    SECTION("flows: a partner written two ways is one destination, under the newest name");
    const char *iban = "AT000000000000000099";
    const auto two = withPrefix(flowsWith({bankRow("02.01.2025", "ACME GmbH", iban, "10,00", "", "N1"),
                                           bankRow("02.02.2025", "Acme GmbH Wien", iban, "20,00", "", "N2")}, {}, {}), "FD;INCOME;");
    CHECK(two.size() == 1 && two.front().rfind("FD;INCOME;Acme GmbH Wien;30;2;", 0) == 0);

    SECTION("flows: the refund of a purchase a card settled is no income");
    std::vector<std::string> curve = {curveLines().front(),
                                      "2025-01-12 12:00:00,Bistro,42.50,EUR,42.50,EUR,Curve Blue,1111,Approved,Dining,"};
    CHECK(initWithData(std::vector<std::string>{kStmkHeader, bankRow("13.01.2025", "Bistro", "", "-42,50", "CRV*Bistro", "Q1"),
                                                bankRow("20.01.2025", "Bistro", "", "42,50", "Storno", "Q2")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(curve, Mode::CurveCard, "tests.log", 0));
    const auto refunded = coreQuery("FLOWS");
    CHECK(std::any_of(refunded.begin(), refunded.end(), [](const std::string &l) { return l.find(";SETTLED;") != std::string::npos; }));
    CHECK(field(monthLine(refunded, "2025-01"), 2) == "0");
    CHECK(field(monthLine(refunded, "2025-01"), 3) == "0");
    clearAll();
}

//! Money to an own account that paid for something at a broker is an
//! investment; what no broker row explains stays an own-account move.
static void testFlowOwnAccountAtABroker() {
    SECTION("flows: a transfer to an own IBAN that a broker received is an investment");
    DataHolder::getInstance().resetForTests();
    const std::string mine = "AT000000000000000055";
    CHECK(initWithData({kStmkHeader,
                        bankRow("05.01.2025", "Me", mine, "-500,00", "", "O01"),
                        bankRow("05.02.2025", "Me", mine, "-500,00", "", "O02"),
                        bankRow("20.02.2025", "Me", "AT000000000000000066", "-700,00", "", "O03"),
                        // the same amount as the last broker deposit, but the transfer to it is another row
                        bankRow("09.03.2025", "Me", "AT000000000000000066", "-250,00", "", "O04"),
                        bankRow("12.03.2025", "Trade Republic", kTrIban, "-250,00", "", "O05")},
                       Mode::Custom, "tests.log", 0));
    auto lines = trLines();
    lines.resize(1);
    lines.push_back(trRow("2025-03-10", "CUSTOMER_INPAYMENT", "250.000000", "o3"));
    lines.push_back(trRow("2025-02-06", "CUSTOMER_INPAYMENT", "500.000000", "o2"));
    lines.push_back(trRow("2025-01-07", "CUSTOMER_INPAYMENT", "500.000000", "o1"));
    CHECK(appendWithData(lines, Mode::TradeRepublic, "tests.log", 0));
    CHECK(sheetSet("OA;oa-1;" + mine + ";-"));
    CHECK(sheetSet("OA;oa-2;AT000000000000000066;-"));
    const auto out = coreQuery("FLOWS");
    CHECK(field(rowLine(out, "FK;", "2025-01-05", "-500"), 2) == "INVEST");
    CHECK(field(rowLine(out, "FK;", "2025-02-05", "-500"), 2) == "INVEST");
    CHECK(field(rowLine(out, "FK;", "2025-03-12", "-250"), 2) == "INVEST");
    CHECK(rowLine(out, "FK;", "2025-03-09", "-250").empty());
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;0;0;0;0;500;0;-500;1");
    CHECK(monthLine(out, "2025-02") == "FM;2025-02;0;0;0;0;500;700;-500;1");
    CHECK(monthLine(out, "2025-03") == "FM;2025-03;0;0;0;0;250;250;-250;1");
    DataHolder::getInstance().resetForTests();
}

//! The Sparkasse's texts for a withdrawal at its own machines.
static void testFlowCashMachines() {
    SECTION("flows: a withdrawal at the bank's machine is cash, a vending machine is none");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({kStmkHeader,
                        bankRow("07.06.2025", "", "", "-200,00", "SB-Auszahlung K2 S00001 07.06/17:22", "C01"),
                        bankRow("08.06.2025", "", "", "-50,00", "AUTOMAT 00012345 K2 08.06. 13:14", "C02"),
                        bankRow("09.06.2025", "", "", "-6,50", "TRAFIK MUSTER - AUTOMAT 12", "C03")},
                       Mode::Custom, "tests.log", 0));
    CHECK(monthLine(coreQuery("FLOWS"), "2025-06") == "FM;2025-06;0;6.5;0;250;0;0;-256.5;1");
    CHECK((coreQuery("SPEND;2025-06") == std::vector<std::string>{"CAT;SHOPPING;6.5;1", "CAT;CASH;250;2"}));
    DataHolder::getInstance().resetForTests();
}

//! What the user keeps an own account for decides what an unexplained
//! transfer to it is.
static void testFlowAccountPurpose() {
    const std::string iban = "AT000000000000000055";
    const auto load = [&](const std::string &sheetLine, bool curve) {
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData({kStmkHeader,
                            bankRow("03.12.2024", "Me", iban, "-80,00", "", "P0"),
                            bankRow("05.01.2025", "Me", iban, "-700,00", "", "P1"),
                            bankRow("09.01.2025", "Me", iban, "50,00", "", "P2")},
                           Mode::Custom, "tests.log", 0));
        if (curve) CHECK(appendWithData(curveLines(), Mode::CurveCard, "tests.log", 0));
        if (!sheetLine.empty()) CHECK(sheetSet(sheetLine));
        return coreQuery("FLOWS");
    };
    SECTION("flows: an account kept for investing takes investments, under its name");
    auto out = load("OA;oa-1;" + iban + ";Flatex;INVEST", false);
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;0;0;0;0;650;0;-650;1");
    CHECK((withPrefix(out, "FD;INVEST;") == std::vector<std::string>{"FD;INVEST;Flatex;730;3;2024-12-03;2025-01-09"}));
    CHECK(withPrefix(out, "FU;").empty());

    SECTION("flows: a card account's transfers are spending until its payments are imported");
    out = load("OA;oa-1;" + iban + ";Card;CARD", false);
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;0;650;0;0;0;0;-650;1");
    CHECK(withPrefix(out, "FU;").empty());   // the user said what it is
    CHECK(withPrefix(coreQuery("MERCHANTS;2025-01"), "MER;Card;").size() == 1);
    out = load("OA;oa-1;" + iban + ";Card;CARD", true);   // Curve payments of January and February
    CHECK(monthLine(out, "2025-01") == "FM;2025-01;0;42.5;0;0;0;650;-42.5;1");
    CHECK(monthLine(out, "2024-12") == "FM;2024-12;0;80;0;0;0;0;-80;1");

    SECTION("flows: an account that is not the user's stays what it was");
    const auto plain = load("", false);
    out = load("OA;oa-1;" + iban + ";-;NONE", false);
    CHECK(monthLine(out, "2025-01") == monthLine(plain, "2025-01"));
    CHECK(withPrefix(out, "FD;INTERNAL;").empty());

    SECTION("sheet: an own account's purpose, the plain one in the line older builds read");
    CHECK(sheetSet("OA;oa-1;" + iban + ";-;CARD"));
    CHECK(sheetList("OA") == std::vector<std::string>{"OA;oa-1;" + iban + ";-;CARD"});
    CHECK(sheetSet("OA;oa-1;" + iban + ";-;OWN"));
    CHECK(sheetList("OA") == std::vector<std::string>{"OA;oa-1;" + iban + ";-"});
    CHECK(!sheetSet("OA;oa-1;" + iban + ";-;SPARE"));
    // One answer per account, whatever its id: an edited IBAN kept the id of the old one.
    CHECK(sheetSet("OA;oa-2;" + iban + ";Card;CARD"));
    CHECK(sheetList("OA") == std::vector<std::string>{"OA;oa-2;" + iban + ";Card;CARD"});
    CHECK(!sheetSet("OA;oa-1;" + iban + ";-;"));
    DataHolder::getInstance().resetForTests();
}

//! One person's name on several IBANs is offered as the user's own accounts.
static void testFlowSuggestedAccounts() {
    SECTION("flows: a person's name on three accounts is suggested, a company's or two are not");
    DataHolder::getInstance().resetForTests();
    const std::string a = "AT000000000000000061", b = "DE000000000000000062", c = "LT000000000000000063", d = "MT000000000000000064";
    CHECK(initWithData({kStmkHeader,
                        bankRow("05.01.2025", "Erika Muster", a, "-100,00", "", "S1"),
                        bankRow("06.01.2025", "ERIKA  MUSTER", b, "-400,00", "", "S2"),
                        bankRow("07.02.2025", "Erika Muster", b, "-50,00", "", "S3"),
                        bankRow("08.02.2025", "Erika Muster", c, "20,00", "", "S4"),
                        bankRow("09.02.2025", "Max Beispiel", "AT000000000000000071", "-5,00", "", "S5"),
                        bankRow("10.02.2025", "Max Beispiel", "AT000000000000000072", "-5,00", "", "S6"),
                        bankRow("11.02.2025", "Muster Handel GmbH", "AT000000000000000073", "-5,00", "", "S7"),
                        bankRow("12.02.2025", "Muster Handel GmbH", "AT000000000000000074", "-5,00", "", "S8"),
                        bankRow("13.02.2025", "Muster Handel GmbH", "AT000000000000000075", "-5,00", "", "S9")},
                       Mode::Custom, "tests.log", 0));
    CHECK((withPrefix(coreQuery("FLOWS"), "FQ;") == std::vector<std::string>{
            "FQ;Erika Muster;" + b + ";2;450;2025-01-06;2025-02-07",
            "FQ;Erika Muster;" + a + ";1;100;2025-01-05;2025-01-05",
            "FQ;Erika Muster;" + c + ";1;0;2025-02-08;2025-02-08"}));
    // An account with an answer is not asked about again, the others still are.
    CHECK(sheetSet("OA;oa-1;" + b + ";-;INVEST"));
    CHECK(withPrefix(coreQuery("FLOWS"), "FQ;").size() == 2);
    // Every answer so far "not mine": the name is somebody else's.
    CHECK(sheetSet("OA;oa-1;" + b + ";-;NONE"));
    CHECK(withPrefix(coreQuery("FLOWS"), "FQ;").empty());
    DataHolder::getInstance().resetForTests();
}

//! A payment routed through Curve names the shop, in Spending and in Flows.
static void testFlowThroughCurve() {
    SECTION("flows: a payment through Curve goes to the shop, not to Curve");
    DataHolder::getInstance().resetForTests();
    const std::string curve = "LT000000000000000091";
    CHECK(initWithData({kStmkHeader,
                        bankRow("05.01.2025", "Curve", curve, "-10,00", "Kartenzahlung CRV*Zotter Laden 05.01.", "V1"),
                        bankRow("06.01.2025", "Curve UK Ltd", curve, "-20,00", "Curve*Kernoel Hof", "V2"),
                        bankRow("07.01.2025", "CRV*Bistro Eins", "", "-30,00", "POS 07.01. CRV*Bistro Eins", "V3"),
                        bankRow("08.01.2025", "Curve UK Ltd", curve, "-9,99", "Curve Metal Abo", "V4")},
                       Mode::Custom, "tests.log", 0));
    const auto merchants = coreQuery("MERCHANTS;ALL");
    const auto named = [&](const std::string &name, const std::string &eur) {
        return std::any_of(merchants.begin(), merchants.end(), [&](const std::string &l) {
            return l.rfind("MER;" + name + ";", 0) == 0 && l.find(";" + eur + ";") != std::string::npos;
        });
    };
    CHECK(named("Zotter Laden", "10"));
    CHECK(named("Kernoel Hof", "20"));
    CHECK(named("Bistro Eins", "30"));
    CHECK(named("Curve UK Ltd", "9.99"));
    CHECK(merchants.size() == 4);
    for (const auto &line: coreQuery("FLOWS"))
        if (line.rfind("FG;", 0) == 0) CHECK(line.find("CRV*") == std::string::npos && line.find("Curve*") == std::string::npos);
    CHECK(withPrefix(coreQuery("FLOWS"), "FG;").size() == 3);   // a bistro has its category
    DataHolder::getInstance().resetForTests();
}

//! Accounts nobody has to enter: a file names them, or the links prove them.
static void testFlowFoundAccounts() {
    SECTION("flows: the files name the user's accounts at a broker");
    CHECK(TrStatement::accountsOf(loadFixture("tr_statement.txt")) ==
          (std::vector<std::string>{"AT000000000000000000", "DE00000000000000000000"}));
    CHECK(FlatexNote::accountOf(loadFixture("flatex_buy.txt")) == "10000000002");
    CHECK(TrStatement::accountsOf(trLines()).empty());
    DataHolder::getInstance().resetForTests();
    const std::string tr = "AT000000000000000000", flatex = "AT000000010000000002", other = "AT000000000000000061";
    CHECK(initWithData({kStmkHeader, bankRow("05.01.2030", "Erika Muster", tr, "-111,00", "", "X1"),
                        bankRow("06.01.2030", "Erika Muster", flatex, "-222,00", "", "X2"),
                        bankRow("07.01.2030", "Erika Muster", other, "-333,00", "", "X3")},
                       Mode::Custom, "tests.log", 0));
    CHECK(withPrefix(coreQuery("FLOWS"), "FX;").empty());
    CHECK(withPrefix(coreQuery("FLOWS"), "FQ;").size() == 3);
    CHECK(appendWithData(loadFixture("tr_statement.txt"), Mode::TradeRepublic, "tests.log", 0));
    CHECK(appendWithData(loadFixture("flatex_buy.txt"), Mode::Flatex, "tests.log", 0));
    const std::vector<std::string> both = {
            "FX;Erika Muster;" + tr + ";tr;FILE;1;111;2030-01-05;2030-01-05",
            "FX;Erika Muster;" + flatex + ";flatex;FILE;1;222;2030-01-06;2030-01-06"};
    auto out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FX;") == both);
    // Money there is an investment without a matching row; only the third account is asked about.
    CHECK((withPrefix(out, "FD;INVEST;") == std::vector<std::string>{
            "FD;INVEST;flatex;222;1;2030-01-06;2030-01-06", "FD;INVEST;tr;111;1;2030-01-05;2030-01-05"}));
    CHECK((withPrefix(out, "FQ;") == std::vector<std::string>{"FQ;Erika Muster;" + other + ";1;333;2030-01-07;2030-01-07"}));
    // A broker of notes only books no cash: what the user knows counts once, and the later payment moves it on.
    const auto net = [] { return std::stod(SheetSerde::splitLine(sheetSnapshot().front())[4]); };
    const double before = net();
    const auto banks = coreQuery("BANK"), days = coreQuery("BANKSERIES");
    CHECK(sheetSet("BK;bk-f;depot:flatex;2026-03-13;10"));
    CHECK_NEAR(net(), before + 232, 0.005);
    CHECK(coreQuery("BANK").size() == banks.size() + 1);
    CHECK((withPrefix(coreQuery("BANK"), "BANK;depot:flatex;") == std::vector<std::string>{"BANK;depot:flatex;232;0;222;0;1;2026-03-13"}));
    CHECK(coreQuery("BANKSERIES").front() == "BD;2026-03-13;10" && coreQuery("BANKSERIES").size() == days.size() + 1);
    CHECK((coreQuery("DEPOTCASH;2026-03;flatex") == std::vector<std::string>{"DC;bk-f;depot:flatex;2026-03-13;10;10;1"}));
    CHECK((coreQuery("DEPOTCASH;2030-01;flatex") == std::vector<std::string>{"DC;bk-f;depot:flatex;2026-03-13;10;232;1"}));
    // Whatever the user calls the account when saying it is for investing: the money still goes to that depot.
    for (const char *label: {"flatex", "Flatex", "Flatex Depot", "-"}) {
        CHECK(sheetSet("OA;oa-f;" + flatex + ";" + label + ";INVEST"));
        CHECK((withPrefix(coreQuery("BANK"), "BANK;depot:flatex;") == std::vector<std::string>{"BANK;depot:flatex;232;0;222;0;1;2026-03-13"}));
        CHECK((withPrefix(coreQuery("FLOWS"), "FD;INVEST;flatex") == std::vector<std::string>{"FD;INVEST;flatex;222;1;2030-01-06;2030-01-06"}));
    }
    CHECK(sheetSet("OA;oa-t;" + tr + ";Trade Republic;INVEST"));
    CHECK((withPrefix(coreQuery("FLOWS"), "FD;INVEST;tr") == std::vector<std::string>{"FD;INVEST;tr;111;1;2030-01-05;2030-01-05"}));
    CHECK(sheetDelete("OAoa-f") && sheetDelete("OAoa-t"));
    // Trade Republic's statement books its cash.
    CHECK(sheetSet("BK;bk-t;depot:tr;2030-01-05;1000"));
    CHECK_NEAR(net(), before + 232, 0.005);
    CHECK(sheetSet("BK;bk-n;depot:nowhere;2030-01-05;1000"));   // no row names it
    CHECK_NEAR(net(), before + 232, 0.005);
    // No bank account's figure moves, and without the entries all is as before.
    CHECK(coreQuery("BANK").front() == banks.front());
    CHECK(sheetDelete("BKbk-f") && sheetDelete("BKbk-t") && sheetDelete("BKbk-n"));
    CHECK(coreQuery("BANK") == banks && coreQuery("BANKSERIES") == days);
    CHECK_NEAR(net(), before, 1e-9);
    // The user's answer wins, and taking it back brings the found one again.
    CHECK(sheetSet("OA;oa-1;" + tr + ";-;NONE"));
    out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FX;").size() == 1);
    CHECK(rowLine(out, "FD;INVEST;tr", "2030-01-05", "111").empty());
    CHECK(sheetDelete("OAoa-1"));
    CHECK(withPrefix(coreQuery("FLOWS"), "FX;") == both);
    CHECK(sheetSet("BK;bk-f;depot:flatex;2026-03-13;10"));
    // Joined with another depot whose balance was entered too: both amounts stay, each payment and trade counts once.
    CHECK(sheetSet("BK;bk-m;depot:manual;2026-04-01;500"));
    CHECK(sheetSet("T;m1;2026-04-02T10:00:00;BUY;BTC;0.01;300;"));
    const double apart = net();
    const auto daysApart = coreQuery("BANKSERIES");
    CHECK((withPrefix(coreQuery("BANK"), "BANK;depot:manual;") == std::vector<std::string>{"BANK;depot:manual;200;0;0;300;1;2026-04-01"}));
    for (const auto &names: {std::vector<std::string>{"DP;d1;manual;flatex"}, {"DP;d1;flatex;manual"},
                             {"DP;d1;manual;My depot", "DP;d2;flatex;My depot"}}) {
        for (const auto &line: names) CHECK(sheetSet(line));
        CHECK_NEAR(net(), apart, 0.005);
        CHECK(coreQuery("BANKSERIES") == daysApart);
        CHECK(withPrefix(coreQuery("BANK"), "BANK;depot:").size() == 2);
        const std::string shown = SheetSerde::splitLine(names.front())[3];
        CHECK((coreQuery("DEPOTCASH;2030-01;" + shown) == std::vector<std::string>{
                "DC;bk-f;depot:flatex;2026-03-13;10;232;1", "DC;bk-m;depot:manual;2026-04-01;500;200;1"}));
        for (const auto &line: names) CHECK(sheetDelete("DP" + SheetSerde::splitLine(line)[1]));
    }
    CHECK(sheetDelete("BKbk-m") && sheetDelete("Tm1"));
    // Core-owned: no entry of the user, but kept with the sheet.
    CHECK(!sheetSet("XA;" + other + ";tr"));
    BalanceSheet sheet;
    CHECK(sheet.addFoundAccount(tr, "tr") && !sheet.addFoundAccount(tr, "tr") && !sheet.addFoundAccount("123", "tr"));
    BalanceSheet loaded;
    CHECK(loaded.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(loaded.getFoundAccounts() == sheet.getFoundAccounts());
    DataHolder::getInstance().resetForTests();

    SECTION("flows: two exact links to one broker make the account of the user's own name");
    const std::string a = "AT000000000000000081", b = "DE000000000000000082", c = "LT000000000000000083", f = "AT000000000000000084";
    const auto bankWith = [&](bool second) {
        std::vector<std::string> bank = {
                kStmkHeader, bankRow("05.01.2025", "Erika Muster", a, "-500,00", "", "Y1"),
                bankRow("05.02.2025", "Erika Muster", second ? a : b, "-500,00", "", "Y2"),
                bankRow("20.03.2025", "Erika Muster", a, "-70,00", "", "Y3"),
                bankRow("21.03.2025", "Erika Muster", b, "-80,00", "", "Y4"),
                bankRow("22.03.2025", "Erika Muster", c, "-90,00", "", "Y5"),
                bankRow("23.03.2025", "Max Beispiel", f, "-12,00", "", "Y6")};
        return bank;
    };
    const std::vector<std::string> broker = {trLines().front(), trRow("2025-01-06", "CUSTOMER_INPAYMENT", "500.000000", "y01"),
                                             trRow("2025-02-06", "CUSTOMER_INPAYMENT", "500.000000", "y02")};
    CHECK(initWithData(bankWith(true), Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(broker, Mode::TradeRepublic, "tests.log", 0));
    out = coreQuery("FLOWS");
    CHECK((withPrefix(out, "FX;") == std::vector<std::string>{"FX;Erika Muster;" + a + ";tr;LINKS;3;1070;2025-01-05;2025-03-20"}));
    CHECK((withPrefix(out, "FD;INVEST;") == std::vector<std::string>{"FD;INVEST;tr;1070;3;2025-01-05;2025-03-20"}));
    CHECK(withPrefix(out, "FQ;").size() == 2);
    clearAll();
    // Two amounts that meet the broker's by chance among many: a card account, not the broker's.
    auto many = bankWith(true);
    for (const char *day: {"08.01.2025", "15.01.2025", "22.01.2025"})
        many.push_back(bankRow(day, "Erika Muster", a, "-150,00", "", std::string("Z") + day));
    CHECK(initWithData(many, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(broker, Mode::TradeRepublic, "tests.log", 0));
    out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FX;").empty());
    CHECK((withPrefix(out, "FD;INVEST;") == std::vector<std::string>{"FD;INVEST;tr;1000;2;2025-01-05;2025-02-05"}));
    clearAll();
    // One link each proves neither.
    CHECK(initWithData(bankWith(false), Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(broker, Mode::TradeRepublic, "tests.log", 0));
    out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FX;").empty());
    CHECK(withPrefix(out, "FQ;").size() == 3);
    DataHolder::getInstance().resetForTests();
}

//! flatex.at's note fixture as another order: [eur] on [day] (DD.MM.YYYY), no fees.
static std::vector<std::string> flatexBuy(const std::string &day, int eur, int order) {
    auto lines = loadFixture("flatex_buy.txt");
    const std::string sum = std::to_string(eur) + ",00", nr = std::to_string(900000000 + order) + "/1";
    for (auto &l: lines) {
        const auto swap = [&l](const std::string &from, const std::string &to) {
            for (size_t at = l.find(from); at != std::string::npos; at = l.find(from, at + to.size())) l.replace(at, from.size(), to);
        };
        swap("123456789/1", nr);
        swap("13.03.2026", day);
        swap("1.010,500000", std::to_string(eur) + ",000000");
        swap("86.314,8890", sum);
        swap("86.314,89", sum);
        swap("86.321,29", sum);
        swap("85,418000", "1,000000");
        swap("85,4180", "1,0000");
        swap("5,90", "0,00");
        swap("0,50", "0,00");
    }
    return lines;
}

//! What reached a broker is what was sent to its account, not an equal sum paid to somebody else.
static void testFlowKnownBrokerAccount() {
    const std::string flatex = "AT000000010000000002", tr = "AT000000000000000000", friendly = "AT000000000000000091";
    const auto invested = [] { return withPrefix(coreQuery("FLOWS"), "FD;INVEST;"); };

    SECTION("flows: a payment to somebody else takes no buy of a broker whose account is known");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({kStmkHeader, bankRow("30.04.2026", "Max Beispiel", friendly, "-400,00", "", "K1"),
                        bankRow("29.05.2026", "Max Beispiel", friendly, "-200,00", "", "K2"),
                        bankRow("04.05.2026", "Erika Muster", flatex, "-400,00", "", "K3"),
                        bankRow("03.06.2026", "Erika Muster", flatex, "-400,00", "", "K4")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(flatexBuy("30.04.2026", 400, 1), Mode::Flatex, "tests.log", 0));
    CHECK(appendWithData(flatexBuy("01.06.2026", 200, 2), Mode::Flatex, "tests.log", 0));   // exact
    CHECK(appendWithData(flatexBuy("01.06.2026", 200, 3), Mode::Flatex, "tests.log", 0));
    CHECK((invested() == std::vector<std::string>{"FD;INVEST;flatex;800;2;2026-05-04;2026-06-03"}));

    SECTION("flows: nor do several buys together cover it");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({kStmkHeader, bankRow("30.04.2026", "Max Beispiel", friendly, "-400,00", "", "K1"),
                        bankRow("04.05.2026", "Erika Muster", flatex, "-400,00", "", "K2")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(flatexBuy("01.05.2026", 150, 1), Mode::Flatex, "tests.log", 0));
    CHECK(appendWithData(flatexBuy("01.05.2026", 250, 2), Mode::Flatex, "tests.log", 0));
    CHECK((invested() == std::vector<std::string>{"FD;INVEST;flatex;400;1;2026-05-04;2026-05-04"}));

    SECTION("flows: a transfer to one known broker takes no row of another");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({kStmkHeader, bankRow("03.06.2026", "Erika Muster", tr, "-400,00", "", "K1"),
                        bankRow("05.06.2026", "Erika Muster", flatex, "-400,00", "", "K2")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(loadFixture("tr_statement.txt"), Mode::TradeRepublic, "tests.log", 0));
    CHECK(appendWithData(flatexBuy("03.06.2026", 400, 1), Mode::Flatex, "tests.log", 0));
    CHECK((invested() == std::vector<std::string>{"FD;INVEST;flatex;400;1;2026-06-05;2026-06-05",
                                                  "FD;INVEST;tr;400;1;2026-06-03;2026-06-03"}));

    SECTION("flows: without the broker's account a buy still finds its payment");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({kStmkHeader, bankRow("30.04.2026", "Broker Drei", friendly, "-400,00", "", "K1")},
                       Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(flatexBuy("30.04.2026", 400, 1), Mode::Flatex, "tests.log", 0));
    CHECK((invested() == std::vector<std::string>{"FD;INVEST;flatex;400;1;2026-04-30;2026-04-30"}));
    DataHolder::getInstance().resetForTests();
}

//! The outflows nobody explained: per recipient, only without a category.
static void testFlowUnexplainedRecipients() {
    SECTION("flows: a recipient paid at any time is not marked as recurring");
    const auto marked = [&](const std::vector<int> &gaps) {
        long long at = DateUtil::epochDay(2025, 1, 10);
        std::vector<std::string> lines{kStmkHeader};
        for (size_t i = 0; i <= gaps.size(); ++i) {
            if (i > 0) at += gaps[i - 1];
            int y, m, d;
            DateUtil::civilFromEpochDay(at, y, m, d);
            char day[16];
            std::snprintf(day, sizeof day, "%02d.%02d.%04d", d, m, y);
            lines.push_back(bankRow(day, "Kiosk Eck", "", "-7,00", "", "G" + std::to_string(i)));
        }
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData(lines, Mode::Custom, "tests.log", 0));
        const auto groups = withPrefix(coreQuery("FLOWS"), "FG;");
        return groups.size() == 1 ? field(groups.front(), 6) : std::string("?");
    };
    CHECK(marked({3, 10, 25, 2, 12, 28, 10, 1, 9}) == "0");
    CHECK(marked({60, 140}) == "0");
    CHECK(marked({31, 28, 31}) == "1");
    CHECK(marked({63, 56, 63, 63}) == "1");
    DataHolder::getInstance().resetForTests();

    SECTION("flows: the unexplained outflows by recipient, without what has a category");
    DataHolder::getInstance().resetForTests();
    const std::string a = "AT000000000000000081", b = "AT000000000000000082";
    const std::vector<std::string> kept = {kStmkHeader,
                        bankRow("05.01.2025", "Erika Muster", a, "-100,00", "Danke", "U1"),
                        bankRow("05.02.2025", "ERIKA MUSTER", b, "-300,00", "", "U2"),
                        bankRow("05.03.2025", "Erika Muster", a, "-20,00", "Netflix", "U3"),   // its text names a category
                        bankRow("06.03.2025", "Supermarkt", "", "-900,00", "", "U4"),
                        bankRow("07.03.2025", "Kiosk Eck", "", "-7,00", "", "U5")};
    CHECK(initWithData(kept, Mode::Custom, "tests.log", 0));
    auto out = coreQuery("FLOWS");
    CHECK((withPrefix(out, "FG;") == std::vector<std::string>{
            "FG;Erika Muster;2;400;2025-01-05;2025-02-05;0;" + a + "|" + b, "FG;Kiosk Eck;1;7;2025-03-07;2025-03-07;0;-"}));
    CHECK(withPrefix(out, "FU;").size() == 3);
    CHECK(field(rowLine(out, "FU;", "2025-01-05", "-100"), 7) == "Erika Muster");   // the row names its recipient
    CHECK(field(withPrefix(flowsWith({bankRow("05.01.2025", "Kiosk Eck", "", "-7,00", "", "R1"),
                                      bankRow("05.02.2025", "Kiosk Eck", "", "-7,00", "", "R2"),
                                      bankRow("05.03.2025", "Kiosk Eck", "", "-7,00", "", "R3")}, {}, {}), "FG;").front(), 6) == "1");
    CHECK(initWithData(kept, Mode::Custom, "tests.log", 0));
    // A category answers for every payment, "other" too; what was spent does not change.
    const std::string march = monthLine(out, "2025-03");
    CHECK(sheetSet("CM;c1;ERIKA MUSTER;OTHER"));
    out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FG;").size() == 1 && withPrefix(out, "FU;").size() == 1);
    CHECK(monthLine(out, "2025-03") == march);
    CHECK(sheetSet("CM;c2;Kiosk Eck;SHOPPING"));
    CHECK(withPrefix(coreQuery("FLOWS"), "FG;").empty());
    CHECK(sheetDelete("CMc2"));
    CHECK(withPrefix(coreQuery("FLOWS"), "FG;").size() == 1);

    SECTION("flows: more than 200 unexplained payments are all there");
    std::vector<std::string> many = {kStmkHeader};
    for (int i = 0; i < 250; ++i)
        many.push_back(bankRow("07.03.2025", "Kiosk Eck", "", "-" + std::to_string(i + 1) + ",00", "", "M" + std::to_string(i)));
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData(many, Mode::Custom, "tests.log", 0));
    out = coreQuery("FLOWS");
    CHECK(withPrefix(out, "FU;").size() == 250);
    CHECK((withPrefix(out, "FG;") == std::vector<std::string>{"FG;Kiosk Eck;250;31375;2025-03-07;2025-03-07;0;-"}));
    DataHolder::getInstance().resetForTests();
}

static void testFlowManualNote() {
    SECTION("flows: a hand-entered buy's note is the user's text, no currency");
    std::vector<std::string> plain;
    for (const char *note: {"", "Savings", "DCA", "ETF", "USD"}) {
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData({kStmkHeader, bankRow("30.04.2026", "Exchange", "AT000000000000000077", "-400,00", "", "N1")},
                           Mode::Custom, "tests.log", 0));
        CHECK(sheetSet(std::string("T;m1;2026-04-30T10:00:00;BUY;BTC;0.01;400;") + note));
        auto lines = withPrefix(coreQuery("FLOWS"), "FM;");
        lines.push_back(coreQuery("DEPOTROWS;BTC;manual").front());
        for (const auto &l: coreQuery("FLOWBUYS;2026-04;2026-04;manual")) lines.push_back(l);
        if (plain.empty()) plain = lines;
        CHECK(lines == plain);
    }
    CHECK(plain.size() >= 3 && plain[1] == "DS;0.01;400;0;0");
    DataHolder::getInstance().resetForTests();
}

void testFlows() {
    testFlowManualNote();
    testFlowUnexplainedRecipients();
    testFlowAccountPurpose();
    testFlowSuggestedAccounts();
    testFlowThroughCurve();
    testFlowFoundAccounts();
    testFlowKnownBrokerAccount();
    testFlowOwnAccountAtABroker();
    testFlowCashMachines();
    testFlowWords();
    testFlowSpendInSpending();
    testFlowClassification();
    testFlowSpecialSalaries();
    testFlowRefundNeedsAPayment();
    testFlowForeignCurrency();
    testFlowTaught();
    testFlowEdges();
    testFlowCoincidence();
    testFlowBlockPitPools();
    testFlowLinkedFixture();
    testFlowSankey();
    testFlowRaiseAlert();
    testFlowGapAndAnchor();
    testFlowBatches();
    testFlowCurveOverBrokerCard();
    testFlowTopUpTakesTheClosestDay();
    testFlowDayOnlyBroker();
    testFlowBrokerSpending();
    testFlowCutMonths();
}
