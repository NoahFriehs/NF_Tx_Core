// Rows a file states in a way that was read wrong without a word: numbers,
// dates, reversals, fees, equal rows of two accounts, exchange special cases.
#include "test_util.h"
#include "../MappedCsv.h"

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

    SECTION("mapped errors: the line number is the file's, also after a line break in quotes");
    const auto broken = MappedCsv::parse({kCoinHeader, "2025-01-02;Deposit;\"two", "lines\";;10;", "never;Deposit;;;10;"}, coins());
    CHECK(broken.errors.size() == 1 && broken.errors[0].line == 4);
}

} // namespace

void testImportRules() {
    testLooseCells();
    testNumbers();
    testDates();
    testReversal();
    testFees();
    testTwoAccounts();
    testExchanges();
}
