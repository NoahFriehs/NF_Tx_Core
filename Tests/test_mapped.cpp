// Core unit tests: the mapped CSV import (profiles, parsing, booking, the sheet store).

#include "test_util.h"
#include <algorithm>
#include <sstream>
#include "../FlowAnalysis.h"
#include "../MappedCsv.h"

using MappedCsv::Kind;

static MappedCsv::Profile brokerProfile() {
    MappedCsv::Profile p;
    p.id = "u-broker";
    p.name = "Broker";
    p.delimiter = ';';
    p.decimal = ',';
    p.dateFormat = "%d.%m.%Y";
    p.columns = {{"date", "Datum"}, {"kind", "Typ"}, {"isin", "ISIN"}, {"name", "Bezeichnung"},
                 {"quantity", "Stück"}, {"price", "Kurs"}, {"amount", "Betrag"}, {"fee", "Gebühr"},
                 {"tax", "Steuer"}, {"currency", "Währung"}, {"id", "Referenz"}};
    p.kinds = {{"Einzahlung", Kind::Deposit}, {"Kauf", Kind::Buy}, {"Verkauf", Kind::Sell},
               {"Ausschüttung", Kind::Dividend}, {"Zinsen", Kind::Interest}, {"Steuer", Kind::Tax},
               {"Gebühr", Kind::Fee}};
    p.sign = MappedCsv::Sign::ByKind;
    p.target = MappedCsv::Target::Securities;
    p.signature = "datum;typ;isin;bezeichnung;stück;kurs;betrag;gebühr;steuer;währung;referenz";
    return p;
}

static MappedCsv::Profile exchangeProfile() {
    MappedCsv::Profile p;
    p.id = "u-exchange";
    p.name = "Exchange";
    p.delimiter = ',';
    p.decimal = '.';
    p.columns = {{"date", "Date"}, {"kind", "Type"}, {"asset", "Asset"}, {"quantity", "Quantity"},
                 {"amount", "EUR Amount"}, {"fee", "Fee"}, {"id", "TxID"}};
    p.kinds = {{"Deposit", Kind::Deposit}, {"Buy", Kind::Buy}, {"Reward", Kind::Reward}, {"Sell", Kind::Sell},
               {"Withdrawal", Kind::Withdrawal}, {"Send", Kind::TransferOut}};
    p.sign = MappedCsv::Sign::AsIs;
    p.target = MappedCsv::Target::Crypto;
    return p;
}

static MappedCsv::Profile bankProfile() {
    MappedCsv::Profile p;
    p.id = "u-bank";
    p.name = "Bank";
    p.delimiter = ';';
    p.decimal = ',';
    p.dateFormat = "%d.%m.%Y";
    p.headerRows = 2;
    p.signature = "buchungsdatum;empfänger;verwendungszweck;betrag (eur)";
    p.columns = {{"date", "Buchungsdatum"}, {"description", "Empfänger"}, {"amount", "Betrag (EUR)"}};
    p.defaultKind = Kind::Card;
    p.target = MappedCsv::Target::Card;
    p.bookCash = false;
    return p;
}

static void testMappedSerde() {
    SECTION("mapped: profile line round trip, escapes, unknown keys, rejects");
    MappedCsv::Profile p = brokerProfile();
    p.name = "A;B|C=D%E";
    p.extra["zz"] = "later;field";
    const std::string line = MappedCsv::toLine(p);
    CHECK(line.rfind("MP;u-broker;", 0) == 0);
    // Exactly the three separators of the shape: every value is encoded.
    CHECK(std::count(line.begin(), line.end(), ';') == 3);
    MappedCsv::Profile back;
    CHECK(MappedCsv::fromLine(line, back));
    CHECK(back.name == "A;B|C=D%E");
    CHECK(back.columns == p.columns);
    CHECK(back.kinds.size() == p.kinds.size());
    CHECK(back.extra.at("zz") == "later;field");
    CHECK(back.delimiter == ';' && back.decimal == ',' && back.dateFormat == "%d.%m.%Y");
    CHECK(back.sign == MappedCsv::Sign::ByKind && back.target == MappedCsv::Target::Securities);
    CHECK(MappedCsv::toLine(back) == line);

    MappedCsv::Profile tab;
    tab.id = "t1";
    tab.name = "Tab";
    tab.delimiter = '\t';
    tab.columns = {{"date", "When"}};
    MappedCsv::Profile tabBack;
    CHECK(MappedCsv::fromLine(MappedCsv::toLine(tab), tabBack) && tabBack.delimiter == '\t');

    MappedCsv::Profile bad;
    CHECK(!MappedCsv::fromLine("MP;u1;Name;d=,|kd=BUY", bad));                    // no date column
    CHECK(!MappedCsv::fromLine("MP;u1;Name;c.date=D|k.x=NOPE", bad));             // unknown kind token
    CHECK(!MappedCsv::fromLine("MP;bad id;Name;c.date=D", bad));                  // id charset
    CHECK(!MappedCsv::fromLine("MP;u1;;c.date=D", bad));                          // empty name
    CHECK(!MappedCsv::fromLine("MP;u1;Name", bad));                               // shape
    CHECK(!MappedCsv::fromLine("MP;u1;Name;c.date=D|df=dd.mm", bad));             // date format
    CHECK(MappedCsv::fromLine("MP;u1;Name;c.date=D", bad) && bad.target == MappedCsv::Target::Securities);
}

static void testMappedNumbersAndDates() {
    SECTION("mapped: number and date parsing");
    double v = 0;
    CHECK(MappedCsv::parseNumber("1.234,56", 0, v) && std::fabs(v - 1234.56) < 1e-9);
    CHECK(MappedCsv::parseNumber("1,234.56", 0, v) && std::fabs(v - 1234.56) < 1e-9);
    CHECK(MappedCsv::parseNumber("12,50-", 0, v) && std::fabs(v + 12.5) < 1e-9);
    CHECK(MappedCsv::parseNumber("(3.00)", 0, v) && std::fabs(v + 3.0) < 1e-9);
    CHECK(MappedCsv::parseNumber("\xE2\x88\x92" "50,00", ',', v) && std::fabs(v + 50.0) < 1e-9);   // U+2212
    CHECK(MappedCsv::parseNumber("\xE2\x82\xAC 1 234,5", 0, v) && std::fabs(v - 1234.5) < 1e-9);
    CHECK(MappedCsv::parseNumber("1.234.567", 0, v) && std::fabs(v - 1234567.0) < 1e-9);
    CHECK(MappedCsv::parseNumber("-0.5 EUR", 0, v) && std::fabs(v + 0.5) < 1e-9);
    CHECK(MappedCsv::parseNumber("1.234", ',', v) && std::fabs(v - 1234.0) < 1e-9);
    CHECK(MappedCsv::parseNumber("1.234", '.', v) && std::fabs(v - 1.234) < 1e-12);
    CHECK(!MappedCsv::parseNumber("abc", 0, v));
    CHECK(!MappedCsv::parseNumber("1-2", 0, v));
    CHECK(!MappedCsv::parseNumber("", 0, v));
    CHECK(!MappedCsv::parseNumber("1,2,3", ',', v));
    // Scientific notation (spreadsheets write small amounts this way).
    CHECK(MappedCsv::parseNumber("1.5E+07", 0, v) && std::fabs(v - 15000000.0) < 1e-6);
    CHECK(MappedCsv::parseNumber("2E5", 0, v) && std::fabs(v - 200000.0) < 1e-9);
    CHECK(MappedCsv::parseNumber("1.5e-7", 0, v) && std::fabs(v - 1.5e-7) < 1e-20);
    CHECK(MappedCsv::parseNumber("-2,5E-3", ',', v) && std::fabs(v + 0.0025) < 1e-15);
    CHECK(MappedCsv::parseNumber("5EUR", 0, v) && std::fabs(v - 5.0) < 1e-12);   // a code, no exponent
    CHECK(!MappedCsv::parseNumber("1e+", 0, v));
    CHECK(!MappedCsv::parseNumber("1E5 3", 0, v));

    SECTION("mapped: the file's decimal mark decides an ambiguous number");
    {
        MappedCsv::Profile p;
        p.id = "u1";
        p.name = "Bank";
        p.delimiter = ';';
        p.decimal = 0;
        p.dateFormat = "auto";
        p.columns = {{"date", "Date"}, {"amount", "Amount"}};
        p.defaultKind = Kind::Deposit;
        p.target = MappedCsv::Target::Cash;
        const MappedCsv::Result comma = MappedCsv::parse({"Date;Amount", "2025-01-02;1,234", "2025-01-03;12,50"}, p);
        CHECK(comma.rows.size() == 2 && std::fabs(comma.rows[0].cash - 1.234) < 1e-12);
        const MappedCsv::Result dot = MappedCsv::parse({"Date;Amount", "2025-01-02;1,234", "2025-01-03;12.50"}, p);
        CHECK(dot.rows.size() == 2 && std::fabs(dot.rows[0].cash - 1234.0) < 1e-9);
        // No proof either way: the per-number guess stays.
        const MappedCsv::Result none = MappedCsv::parse({"Date;Amount", "2025-01-02;1,234"}, p);
        CHECK(none.rows.size() == 1 && std::fabs(none.rows[0].cash - 1.234) < 1e-12);
    }

    std::tm t{};
    CHECK(MappedCsv::parseDate("29.02.2024 10:05", "auto", t) && t.tm_mday == 29 && t.tm_hour == 10 &&
          t.tm_min == 5);
    CHECK(!MappedCsv::parseDate("2025-02-29", "auto", t));
    CHECK(MappedCsv::parseDate("2025-01-02T03:04:05.123Z", "auto", t) && t.tm_sec == 5 && t.tm_year == 125);
    CHECK(MappedCsv::parseDate("12/31/2025", "%m/%d/%Y", t) && t.tm_mon == 11 && t.tm_mday == 31);
    CHECK(!MappedCsv::parseDate("31/12/2025", "%m/%d/%Y", t));
    CHECK(!MappedCsv::parseDate("", "auto", t));
    CHECK(!MappedCsv::parseDate("2025-01-0", "%Y-%m-%d", t));
}

static void testMappedBroker() {
    SECTION("mapped: broker export - trades, income with its tax, fees, a failed row");
    const auto lines = loadFixture("mapped_broker.csv");
    if (lines.empty()) return;
    const MappedCsv::Profile p = brokerProfile();
    const MappedCsv::Result r = MappedCsv::parse(lines, p);
    CHECK(r.header == 0);
    CHECK(r.rows.size() == 7);
    CHECK(r.errors.size() == 1 && r.errors[0].line == 8 && r.errors[0].reason == "date");
    // "Depotgebühr" holds "Gebühr"; "Verkauf" is not a "Kauf".
    CHECK(r.rows[6].kind == Kind::Fee);
    CHECK(r.rows[3].kind == Kind::Sell && std::fabs(r.rows[3].quantity + 4.0) < 1e-12);

    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 7);
    CHECK(tm.getFailedLines() == 1);
    tm.calculateWalletBalances();
    const auto &eur = tm.getWallets().at("EUR");
    // 1000 - 801 + 12.50 - 3.44 + 349 + 2 - 0.55 - 5
    CHECK_NEAR(static_cast<double>(eur.getBalance()), 553.51, 1e-9);
    // Deposits, trades and fees move "spent"; income and tax do not.
    CHECK_NEAR(static_cast<double>(eur.getMoneySpent()), 543.0, 1e-9);
    const auto &etf = tm.getWallets().at("IE00B4L5Y983");
    CHECK_NEAR(static_cast<double>(etf.getBalance()), 6.0, 1e-12);
    CHECK_NEAR(static_cast<double>(etf.getMoneySpent()), 452.0, 1e-9);
    size_t taxRows = 0;
    for (const auto &tx: tm.getTransactions()) {
        CHECK(tx.getTransactionHash().rfind("mp:u-broker:", 0) == 0);
        if (tx.getTransactionHash() == "mp:u-broker:TAX:R3") ++taxRows;
    }
    CHECK(taxRows == 1);
    const auto &rows = tm.getTransactions();
    CHECK(std::any_of(rows.begin(), rows.end(), [](const BaseTransaction &tx) {
        return tx.getTransactionTypeString() == "Broker Ausschüttung";
    }));

    // The same file again: every row is already booked.
    CHECK(tm.importMapped(lines, p) == 0);
    CHECK(tm.getDuplicateSkips() == 7);

    // The profile switched to domestic: the same file books nothing new,
    // but every row takes the domestic tag (the tax pass reads it).
    MappedCsv::Profile domestic = p;
    domestic.domestic = true;
    const size_t before = tm.getTransactions().size();
    CHECK(tm.importMapped(lines, domestic) == 0);
    CHECK(tm.getTransactions().size() == before);
    CHECK(std::all_of(tm.getTransactions().begin(), tm.getTransactions().end(), [](const BaseTransaction &tx) {
        return tx.getTransactionHash().rfind("mpd:u-broker:", 0) == 0;
    }));
    // The wallets' copies follow.
    for (const auto &[name, w]: tm.getWallets())
        for (const auto &tx: w.getTransactions()) CHECK(tx.getTransactionHash().rfind("mpd:", 0) == 0);
    // Back to foreign for the checks below.
    CHECK(tm.importMapped(lines, p) == 0);

    // A withheld sale: the gain is taken before the KESt, the KESt counts as
    // paid, and the order fees are neither cost nor a deduction.
    {
        TransactionManager sale;
        CHECK(sale.importMapped({"Datum;Typ;ISIN;Bezeichnung;Stück;Kurs;Betrag;Gebühr;Steuer;Währung;Referenz",
                                 "01.02.2024;Kauf;IE00B4L5Y983;World;10;100;1000,00;1,50;;EUR;S1",
                                 "01.03.2025;Verkauf;IE00B4L5Y983;World;10;200;2000,00;2,50;275,00;EUR;S2"},
                                domestic) == 2);
        const auto tax = Tax::compute(sale.getTransactions(), "");
        const auto has = [&](const std::string &line) { return std::find(tax.begin(), tax.end(), line) != tax.end(); };
        CHECK(has("TSD;2025-03-01;IE00B4L5Y983;10;2000;1000;1000;981"));
        CHECK(has("TK;2025;D;1000;0;0;0;0;0;275;0;0;0"));
        // The money is what moved: 1001.50 paid, 1722.50 received.
        CHECK_NEAR(static_cast<double>(sale.getWallets().at("IE00B4L5Y983").getMoneySpent()), 1001.5 - 1722.5, 1e-9);
    }

    // The same in USD, converted at the day's rate.
    {
        MappedCsv::Profile usd = domestic;
        usd.currency = "USD";
        TransactionParser::setFxRates({"USD;2024-02-01;0.5", "USD;2025-03-03;0.5"});
        TransactionManager sale;
        CHECK(sale.importMapped({"Datum;Typ;ISIN;Bezeichnung;Stück;Kurs;Betrag;Gebühr;Steuer;Währung;Referenz",
                                 "01.02.2024;Kauf;IE00B4L5Y983;World;10;100;1000,00;;;USD;S1",
                                 "03.03.2025;Verkauf;IE00B4L5Y983;World;10;200;2000,00;;275,00;USD;S2"},
                                usd) == 2);
        TransactionParser::setFxRates({});
        const auto tax = Tax::compute(sale.getTransactions(), "");
        CHECK(std::find(tax.begin(), tax.end(), "TK;2025;D;500;0;0;0;0;0;137.5;0;0;0") != tax.end());
    }

    // A transfer on a money account is money in or out, by the file's sign or by its kind.
    for (const auto target: {MappedCsv::Target::Bank, MappedCsv::Target::Card, MappedCsv::Target::Cash}) {
        for (const auto sign: {MappedCsv::Sign::AsIs, MappedCsv::Sign::ByKind}) {
            MappedCsv::Profile account = p;
            account.id = "u-account";
            account.name = "Account";
            account.target = target;
            account.sign = sign;
            account.kinds = {{"Gehalt", Kind::Deposit}, {"Übertrag", Kind::TransferOut}, {"Eingang", Kind::TransferIn}};
            const std::string out = sign == MappedCsv::Sign::AsIs ? "-500,00" : "500,00";
            TransactionManager tm2;
            tm2.importMapped({"Datum;Typ;ISIN;Bezeichnung;Stück;Kurs;Betrag;Gebühr;Steuer;Währung;Referenz",
                              "01.02.2025;Gehalt;;;;;2000,00;;;EUR;T1", "02.02.2025;Übertrag;;;;;" + out + ";;;EUR;T2",
                              "03.02.2025;Eingang;;;;;50,00;;;EUR;T3", "04.02.2025;Übertrag;;;;;;;;EUR;T4"},
                             account);
            const bool cash = target == MappedCsv::Target::Cash;
            const auto &w = cash ? tm2.getWallets() : tm2.getCardWallets();
            const auto it = w.find(cash ? "EUR" : "Account");
            CHECK(it != w.end());
            if (it != w.end()) CHECK_NEAR(static_cast<double>(it->second.getBalance()), 1550.0, 1e-9);
            CHECK(tm2.getFailedLines() == 1);   // the row without an amount
        }
    }

    // An income row's text with or without the ISIN the import appends is one key.
    BaseTransaction older;
    TransactionStruct o = older.getTransactionStruct();
    o.description = "iShares Core MSCI World";
    o.transactionHash = "mp:u-broker:DIV:R3";
    o.currencyType = "EUR";
    o.amount = 12.5;
    older.fromTransactionStruct(o);
    BaseTransaction newer = older;
    newer.setDescription("iShares Core MSCI World IE00B4L5Y983");
    CHECK(!(TransactionManager::appendKeyOf(older) < TransactionManager::appendKeyOf(newer)) &&
          !(TransactionManager::appendKeyOf(newer) < TransactionManager::appendKeyOf(older)));
    CHECK(TransactionManager::withoutTrailingIsin("IE00B4L5Y983").empty());
    CHECK(TransactionManager::withoutTrailingIsin("Fund XIE00B4L5Y983") == "Fund XIE00B4L5Y983");
    // Another source's text keeps its ISIN in the key.
    BaseTransaction cdc = newer;
    cdc.setTransactionHash("abc");
    CHECK(TransactionManager::appendKeyOf(cdc).description == "iShares Core MSCI World IE00B4L5Y983");

    // A restart keeps the rows and their tags.
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_mapped").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm.saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    loaded.calculateWalletBalances();
    CHECK(loaded.getTransactions().size() == tm.getTransactions().size());
    CHECK_NEAR(static_cast<double>(loaded.getWallets().at("EUR").getBalance()), 553.51, 1e-9);
    CHECK_NEAR(static_cast<double>(loaded.getWallets().at("IE00B4L5Y983").getBalance()), 6.0, 1e-12);
    std::filesystem::remove_all(dir);
}

static void testMappedExchange() {
    SECTION("mapped: exchange export - quoted cells, rewards, transfers, the sign as in the file");
    const auto lines = loadFixture("mapped_exchange.csv");
    if (lines.empty()) return;
    const MappedCsv::Profile p = exchangeProfile();
    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 6);
    CHECK(tm.getFailedLines() == 0);
    tm.calculateWalletBalances();
    const auto &w = tm.getWallets();
    CHECK_NEAR(static_cast<double>(w.at("EUR").getBalance()), 258.25, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("EUR").getMoneySpent()), 258.25, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("BTC").getBalance()), 0.003, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("BTC").getMoneySpent()), 141.75, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("ETH").getBalance()), 0.006, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("ETH").getBonusBalance()), 0.01, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("ETH").getMoneySpent()), 0.0, 1e-12);
    const MappedCsv::Result r = MappedCsv::parse(lines, p);
    CHECK(r.ignored == 1);
    CHECK(r.rows[4].kind == Kind::Withdrawal && std::fabs(r.rows[4].cash + 100.0) < 1e-9);
}

static void testMappedForeignCurrency() {
    SECTION("mapped: a USD profile - trades in EUR at the day's rate, the USD cash out of the totals");
    const auto lines = loadFixture("mapped_exchange.csv");
    if (lines.empty()) return;
    MappedCsv::Profile p = exchangeProfile();
    p.currency = "USD";
    {
        // No rate yet: the asset legs keep the code (FXNEEDS asks for it).
        TransactionManager tm;
        CHECK(tm.importMapped(lines, p) == 6);
        tm.calculateWalletBalances();
        size_t needRate = 0;
        for (const auto &tx: tm.getTransactions())
            if (leadingNotesCurrency(tx.getNotes()) == "USD" && tx.getCurrencyType() != "USD") ++needRate;
        CHECK(needRate == 2);
        CHECK(tm.getWallets().count("USD") == 1);
        // Only the BTC cost counts: the USD cash wallet is no asset bought.
        CHECK_NEAR(tm.getTotalMoneySpent(), 141.75 + 0.0, 1e-9);
    }
    TransactionParser::setFxRates({"USD;2025-02-02;0.5", "USD;2025-02-04;0.5"});
    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 6);
    TransactionParser::setFxRates({});
    tm.calculateWalletBalances();
    const auto &w = tm.getWallets();
    // (250 + 1.25) * 0.5 bought, (110 - 0.5) * 0.5 back.
    CHECK_NEAR(static_cast<double>(w.at("BTC").getMoneySpent()), 125.625 - 54.75, 1e-9);
    bool sale = false;
    for (const auto &tx: tm.getTransactions()) {
        if (tx.getTransactionType() == crypto_viban_exchange) {
            sale = true;
            CHECK(tx.getNotes() == "EUR (USD -109.5) | Fee: 0.5");
            CHECK(tx.getToCurrencyType() == "USD");
        }
        if (tx.getTransactionType() == crypto_purchase) CHECK(tx.getNotes() == "EUR (USD 251.25)");
    }
    CHECK(sale);
    CHECK_NEAR(tm.getTotalMoneySpent(), 125.625 - 54.75, 1e-9);
    checkLedgersSurviveLoad(tm, "mapped-trades");
}

static void testMappedCardRowTakesItsRate() {
    SECTION("mapped: read again with a rate, the card half of a CARD row is converted too");
    MappedCsv::Profile p = exchangeProfile();
    p.currency = "USD";
    std::vector<std::string> lines = loadFixture("mapped_exchange.csv");
    if (lines.empty()) return;
    size_t cards = 0;
    for (auto &[word, kind]: p.kinds)
        if (kind == Kind::Withdrawal) { kind = Kind::Card; ++cards; }
    CHECK(cards == 1);
    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 6);
    CHECK(tm.getCardTransactions().size() == 1);
    CHECK_NEAR(static_cast<double>(tm.getCardTransactions().at(0).getNativeAmount()), -100.0, 1e-9);
    std::vector<std::string> rates;
    for (int d = 1; d <= 28; ++d) rates.push_back("USD;2025-02-" + std::string(d < 10 ? "0" : "") + std::to_string(d) + ";0.9");
    TransactionParser::setFxRates(rates);
    tm.importMapped(lines, p);
    TransactionParser::setFxRates({});
    CHECK(tm.getCardTransactions().size() == 1);
    CHECK_NEAR(static_cast<double>(tm.getCardTransactions().at(0).getNativeAmount()), -90.0, 1e-9);
    tm.calculateWalletBalances();
    checkLedgersSurviveLoad(tm, "mapped-card-rate");
}

static void testMappedBank() {
    SECTION("mapped: bank file - title block, card target, a summary row fails");
    const auto lines = loadFixture("mapped_bank.csv");
    if (lines.empty()) return;
    const MappedCsv::Profile p = bankProfile();
    CHECK(MappedCsv::findHeader(lines, p, false) == 2);
    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 3);
    CHECK(tm.getFailedLines() == 1);
    CHECK(tm.getWallets().empty());
    tm.calculateWalletBalances();
    CHECK(tm.getCardWallets().count("Bank") == 1);
    CHECK_NEAR(static_cast<double>(tm.getCardWallets().at("Bank").getBalance()), -1242.96, 1e-9);
    // (The quoted "Kartenzahlung; online" cell would shift the amount column if split.)
    // The spending views: the two payments count, the credit (no refund) does not.
    const auto spend = Spending::rowsFrom(tm.getCardTransactions());
    CHECK(spend.size() == 2);
    double spent = 0.0;
    for (const auto &r: spend) spent += r.eur;
    CHECK_NEAR(spent, 1257.96, 1e-9);
    checkLedgersSurviveLoad(tm, "mapped-bank");

    // A card profile with the cash switch on still books each payment once (the card wallet).
    MappedCsv::Profile withCash = p;
    withCash.bookCash = true;
    TransactionManager both;
    CHECK(both.importMapped(lines, withCash) == 3);
    CHECK(both.getWallets().empty());
    CHECK(both.getCardTransactions().size() == tm.getCardTransactions().size());

    // The parse budget cuts a mapped import like every other route.
    ParseBudget::setMs(-1);   // expires before the first row
    TransactionManager cut;
    CHECK(cut.importMapped(lines, p) == 0);
    CHECK(ParseBudget::wasCut());
    CHECK(ParseBudget::unprocessedRows() == 3);
    ParseBudget::setMs(0);

    // A header that differs is no match for the detection, but an explicit import reads the fixed row.
    std::vector<std::string> other = lines;
    other[2] = "Datum;Empfänger;Zweck;Betrag";
    CHECK(MappedCsv::findHeader(other, p, false) == -1);
    CHECK(MappedCsv::findHeader(other, p, true) == 2);
}

static void testMappedPreview() {
    SECTION("mapped: the preview lines");
    const auto lines = loadFixture("mapped_broker.csv");
    if (lines.empty()) return;
    const auto out = previewMapped(lines, MappedCsv::toLine(brokerProfile()));
    CHECK(!out.empty() && out.front() == "SIG;1");
    CHECK(out.size() > 1 && out[1] == "HDR;" + MappedCsv::encode(brokerProfile().signature));
    CHECK(out.back() == "SUM;7;1;0;1;2025-01-02;2025-05-05");
    CHECK(std::count_if(out.begin(), out.end(), [](const std::string &l) { return l.rfind("ROW;", 0) == 0; }) == 7);
    CHECK(std::find(out.begin(), out.end(), "ERR;8;date") != out.end());
    CHECK(std::find(out.begin(), out.end(),
                    "ROW;2025-01-03 00:00:00;BUY;IE00B4L5Y983;10;-800;1;0;EUR;iShares Core MSCI World") != out.end());
    CHECK(previewMapped(lines, "MP;x") == std::vector<std::string>{"BAD"});
    // Nothing to read: no header at the profile's row.
    const auto empty = previewMapped({}, MappedCsv::toLine(brokerProfile()));
    CHECK(empty.size() == 2 && empty[0] == "SIG;0" && empty[1] == "SUM;0;0;0;0;;");
}

static void testMappedFlatex() {
    SECTION("mapped: the provisional flatex profile, disabled as a built-in, still reads its columns");
    auto lines = loadFixture("flatex_depot.csv");
    if (lines.empty()) return;
    CHECK(TransactionParser::detectMode(lines) == -1);
    // Disabled: neither auto-detected nor offered among the built-ins.
    CHECK(detectMode(lines) == -1);
    CHECK(MappedCsv::matchBuiltin(lines) == nullptr);
    for (const auto &b: MappedCsv::builtins()) CHECK(b.id != "flatex-depot");
    CHECK(mappedBuiltins().size() == MappedCsv::builtins().size());
    const MappedCsv::Profile &flatex = MappedCsv::flatexDepot();
    CHECK(flatex.id == "flatex-depot" && !flatex.verified);
    CHECK(MappedCsv::findHeader(lines, flatex, false) >= 0);   // its own detection still matches
    // The known families keep their mode.
    CHECK(detectMode(loadFixture("kraken_trades.csv")) == Mode::Kraken);
    CHECK(detectMode({"a,b,c", "1,2,3"}) == -1);

    CHECK(!initWithData(lines, Mode::Custom, "tests.log", 0));   // no profile line, no built-in
    // With its profile line the file books as before.
    lines.insert(lines.begin(), MappedCsv::toLine(flatex));
    CHECK(initWithData(lines, Mode::Custom, "tests.log", 0));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    tm->calculateWalletBalances();
    const auto &db = tm->getWallets().at("DE0005140008");
    CHECK_NEAR(static_cast<double>(db.getBalance()), 15.0, 1e-12);
    CHECK_NEAR(static_cast<double>(db.getMoneySpent()), 150.0, 1e-9);   // 20 x 10.50 - 5 x 12.00
    CHECK(tm->getWallets().count("EUR") == 0);                            // no cash in the depot export
    CHECK(tm->getWallets().count("IE00B4L5Y983") == 0);                   // accumulation: ignored
    clearAll();
}

static void testMappedLibraryAndSheet() {
    SECTION("mapped: library dispatch, append, the sheet store and the own export");
    const auto broker = loadFixture("mapped_broker.csv");
    const auto exchange = loadFixture("mapped_exchange.csv");
    if (broker.empty() || exchange.empty()) return;
    std::vector<std::string> data = {MappedCsv::toLine(brokerProfile())};
    data.insert(data.end(), broker.begin(), broker.end());
    CHECK(initWithData(data, Mode::Custom, "tests.log", 0));
    std::vector<std::string> more = {MappedCsv::toLine(exchangeProfile())};
    more.insert(more.end(), exchange.begin(), exchange.end());
    CHECK(appendWithData(more, Mode::Custom, "tests.log", 0));
    // The same file again appends nothing but is no failure.
    CHECK(appendWithData(more, Mode::Custom, "tests.log", 0));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    tm->calculateWalletBalances();
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("EUR").getBalance()), 553.51 + 258.25, 1e-9);
    CHECK(tm->getWallets().count("BTC") == 1 && tm->getWallets().count("IE00B4L5Y983") == 1);
    // A malformed profile line and an unknown file fail clean.
    CHECK(!appendWithData({"MP;broken", "a;b"}, Mode::Custom, "tests.log", 0));
    CHECK(!appendWithData({"a,b,c", "1,2,3"}, Mode::Custom, "tests.log", 0));

    // The profile store.
    const std::string line = MappedCsv::toLine(bankProfile());
    CHECK(sheetSet(line));
    CHECK(sheetSet(MappedCsv::toLine(exchangeProfile())));
    CHECK(!sheetSet("MP;u-x;Name;kd=BUY"));
    auto listed = sheetList("MP");
    CHECK(listed.size() == 2 && listed[0] == line);
    MappedCsv::Profile renamed = bankProfile();
    renamed.name = "Giro";
    CHECK(sheetSet(MappedCsv::toLine(renamed)));          // upsert by id, the position kept
    listed = sheetList("MP");
    CHECK(listed.size() == 2 && listed[0] == MappedCsv::toLine(renamed));

    // The own export carries the profiles; its restore brings them back.
    const std::string file = exportCsv();
    CHECK(file.find(MappedCsv::toLine(renamed)) != std::string::npos);
    std::vector<std::string> exportLines;
    {
        std::istringstream in(file);
        std::string l;
        while (std::getline(in, l)) exportLines.push_back(l);
    }
    CHECK(sheetDelete("MPu-bank"));
    CHECK(!sheetDelete("MPu-bank"));
    CHECK(sheetList("MP").size() == 1);
    // (A restore only fills an empty sheet.)
    CHECK(sheetDelete("MPu-exchange"));
    CHECK(sheetList("MP").empty());
    CHECK(initWithData(exportLines, Mode::OwnExport, "tests.log", 0));
    CHECK(sheetList("MP").size() == 2);
    clearAll();

    BalanceSheet sheet;
    CHECK(sheet.setLine(MappedCsv::toLine(renamed)));
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(copy.listLines("MP", SheetSerde::todayWallClock()) == sheet.listLines("MP", SheetSerde::todayWallClock()));
}

static void testMappedCardRename() {
    DataHolder::getInstance().resetForTests();
    SECTION("mapped: renaming a card profile moves its card wallet, a re-import adds nothing");
    const auto bank = loadFixture("mapped_bank.csv");
    if (bank.empty()) return;
    std::vector<std::string> data = {MappedCsv::toLine(bankProfile())};
    data.insert(data.end(), bank.begin(), bank.end());
    CHECK(initWithData(data, Mode::Custom, "tests.log", 0));
    CHECK(sheetSet(MappedCsv::toLine(bankProfile())));
    MappedCsv::Profile giro = bankProfile();
    giro.name = "Giro";
    CHECK(sheetSet(MappedCsv::toLine(giro)));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    CHECK(tm->getCardWallets().count("Bank") == 0);
    CHECK(tm->getCardWallets().count("Giro") == 1);
    const size_t rows = tm->getCardTransactions().size();
    std::vector<std::string> again = {MappedCsv::toLine(giro)};
    again.insert(again.end(), bank.begin(), bank.end());
    // The file's summary row is unreadable: an all-duplicate append is still a success.
    CHECK(appendWithData(again, Mode::Custom, "tests.log", 0));
    CHECK(tm->getFailedLines() > 0);
    CHECK(tm->getCardTransactions().size() == rows);
    CHECK(tm->getCardWallets().count("Bank") == 0);
    tm->calculateWalletBalances();
    CHECK_NEAR(static_cast<double>(tm->getCardWallets().at("Giro").getBalance()), -1242.96, 1e-9);
    clearAll();
}

static void testMappedCardRefreshSurvivesLoad() {
    SECTION("mapped: what a second file adds to a booked card row is still there after a load");
    const auto lines = loadFixture("mapped_bank.csv");
    if (lines.empty()) return;
    MappedCsv::Profile p = bankProfile();
    p.name = "My Bank";   // two words, like the shops that share a wallet
    TransactionManager tm;
    CHECK(tm.importMapped(lines, p) == 3);
    p.columns["mandate"] = "Verwendungszweck";
    tm.importMapped(lines, p);
    CHECK(tm.getCardTransactions().size() == 3);
    const std::string dir = std::filesystem::temp_directory_path().string() + "/nf_mapped_refresh/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm.saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    std::filesystem::remove_all(dir);
    const auto named = [](const std::vector<BaseTransaction> &rows) {
        return std::count_if(rows.begin(), rows.end(), [](const BaseTransaction &tx) { return !tx.getParty().empty(); });
    };
    CHECK(named(tm.getCardTransactions()) == 3);
    CHECK(named(loaded.getCardTransactions()) == 3);
}

static void testMappedIsinShape() {
    SECTION("mapped: the ISIN column takes only a real ISIN shape (check digit last)");
    const MappedCsv::Profile p = brokerProfile();
    const MappedCsv::Result r = MappedCsv::parse(
            {"Datum;Typ;ISIN;Bezeichnung;Stück;Kurs;Betrag;Gebühr;Steuer;Währung;Referenz",
             "03.01.2025;Kauf;ie00b4l5y983;World;1;80,00;80,00;;;EUR;R1",
             "03.01.2025;Kauf;IE00B4L5Y98X;Odd Fund;1;80,00;80,00;;;EUR;R2"},
            p);
    CHECK(r.rows.size() == 2);
    CHECK(r.rows[0].asset == "IE00B4L5Y983");   // lowercase is uppercased
    CHECK(r.rows[1].asset == "Odd Fund");       // a letter last: falls back to the name
}

static void testMappedStmkUmsaetze() {
    SECTION("mapped: the Sparkasse Girokonto statement is a built-in, detected and booked as its own card wallet");
    const auto lines = loadFixture("stmk_umsaetze.csv");
    if (lines.empty()) return;
    const MappedCsv::Profile *p = MappedCsv::matchBuiltin(lines);
    CHECK(p != nullptr && p->id == "stmk-umsaetze" && p->verified);
    if (p == nullptr) return;
    // No parser family claims it; the content alone routes it to the mapped import,
    // also from the header + first row the app hands over.
    CHECK(TransactionParser::detectMode(lines) == -1);
    CHECK(detectMode(lines) == Mode::Custom);
    CHECK(detectMode({lines[0], lines[1]}) == Mode::Custom);
    // The UTF-16 pick keeps its BOM on the first line.
    CHECK(detectMode({"\xEF\xBB\xBF" + lines[0], lines[1]}) == Mode::Custom);
    // One renamed column is another export: back to the mapping editor.
    std::vector<std::string> other = {lines[0], lines[1]};
    other[0].replace(other[0].find("Partnername"), 11, "Empfaenger");
    CHECK(detectMode(other) == -1);

    const MappedCsv::Result r = MappedCsv::parse(lines, *p);
    CHECK(r.header == 0);
    CHECK(r.rows.size() == 1004);
    CHECK(r.errors.empty());
    if (r.rows.size() != 1004) return;
    size_t in = 0, out = 0;
    for (const auto &row: r.rows) {
        if (row.kind == Kind::Deposit && row.cash > 0.0) ++in;
        if (row.kind == Kind::Withdrawal && row.cash < 0.0) ++out;
    }
    CHECK(in == 397 && out == 607);
    // An empty booking text falls back to the partner.
    CHECK(r.rows[0].description == "Nova Smith" && r.rows[0].currency == "EUR");
    CHECK(r.rows[0].id == "61750849-5517");
    CHECK_NEAR(r.rows[0].cash, 3.45, 1e-9);
    // Dot thousands; an escaped quote inside a cell.
    CHECK_NEAR(r.rows[682].cash, 9915.63, 1e-9);
    CHECK(r.rows[682].line == 684);
    CHECK(r.rows[21].description == "Test \"Zitat\" GmbH");
    // The bank party: counterparty IBAN, SEPA mandate + creditor, the own account.
    CHECK(MappedCsv::partyValue(r.rows[0].party, "iban") == "AT099999900077979860");
    CHECK(MappedCsv::partyValue(r.rows[0].party, "account") == "AT989999900000004711");
    CHECK(MappedCsv::partyValue(r.rows[0].party, "mandate").empty());
    CHECK(MappedCsv::partyValue(r.rows[5].party, "mandate") == "MD1247736461");
    CHECK(MappedCsv::partyValue(r.rows[5].party, "creditor") == "CR3633392609");

    TransactionManager tm;
    CHECK(tm.importMapped(lines, *p) == 1004);
    CHECK(tm.getFailedLines() == 0);
    // The account is its own wallet: the shared EUR cash wallet stays untouched.
    CHECK(tm.getTransactions().empty());
    tm.calculateWalletBalances();
    CHECK(tm.getWallets().empty());
    CHECK(tm.getCardWallets().count("Sparkasse Stmk") == 1);
    CHECK_NEAR(static_cast<double>(tm.getCardWallets().at("Sparkasse Stmk").getBalance()), 260493.29 - 200305.01,
               1e-6);
    CHECK(tm.getCardTransactions()[5].getParty() == r.rows[5].party);
    // Spending: the payments, not the credits.
    const auto spend = Spending::rowsFrom(tm.getCardTransactions());
    CHECK(spend.size() == 607);
    double spent = 0.0;
    for (const auto &s: spend) spent += s.eur;
    CHECK_NEAR(spent, 200305.01, 1e-6);
    checkLedgersSurviveLoad(tm, "mapped-stmk");

    // Through the library without a profile line; the same file again books nothing.
    CHECK(initWithData(lines, Mode::Custom, "tests.log", 0));
    CHECK(appendWithData(lines, Mode::Custom, "tests.log", 0));
    TransactionManager *live = DataHolder::getInstance().getTransactionManager();
    CHECK(live->getCardTransactions().size() == 1004);
    clearAll();
}

static void testBankAccount() {
    SECTION("bank account: own target, out of the card figures, net flow or a known balance in net worth");
    const auto lines = loadFixture("stmk_umsaetze.csv");
    const auto cdcCard = loadFixture("cdc_card.csv");
    if (lines.empty() || cdcCard.empty()) return;
    const MappedCsv::Profile *p = MappedCsv::matchBuiltin(lines);
    CHECK(p != nullptr && p->target == MappedCsv::Target::Bank);
    if (p == nullptr) return;
    MappedCsv::Profile back;
    CHECK(MappedCsv::fromLine(MappedCsv::toLine(*p), back) && back.target == MappedCsv::Target::Bank);

    // A bank-only model: the rows are tagged, the card hero holds no bank row.
    CHECK(initWithData(lines, Mode::Custom, "tests.log", 0));
    TransactionManager *tm = DataHolder::getInstance().getTransactionManager();
    CHECK(tm->getCardTransactions().size() == 1004);
    size_t tagged = 0;
    for (const auto &tx: tm->getCardTransactions()) tagged += tx.getSource() == RowSourceTag::kBank ? 1 : 0;
    CHECK(tagged == 1004);
    tm->calculateWalletBalances();
    CHECK_NEAR(tm->getTotalMoneySpentCard(), 0.0, 1e-9);
    // Balance = the net flow without a known balance; spent = the classified spend.
    CHECK((coreQuery("BANK") == std::vector<std::string>{
            "BANK;Sparkasse Stmk;60188.28;189790.3;260493.29;200305.01;0;2023-01-02", "CARDROWS;0"}));
    CHECK(sheetSnapshot().front() == "NW;60188.28;0;0;60188.28");
    // The account's spent = the Spending views' bank rows (no broker or own-account moves).
    Flow::Input flowIn;
    flowIn.card = &tm->getCardTransactions();
    flowIn.ledger = &tm->getTransactions();
    double bankSpend = 0.0;
    for (const auto &r: Flow::spendRows(flowIn)) bankSpend += r.eur;
    CHECK(bankSpend > 1.0 && bankSpend < 200305.01 - 1.0);
    const auto bankLine = coreQuery("BANK").front();
    const auto spentField = bankLine.substr(bankLine.find(';', bankLine.find(';', 5) + 1) + 1);
    CHECK_NEAR(std::stod(spentField.substr(0, spentField.find(';'))), bankSpend, 0.005);
    auto series = coreQuery("BANKSERIES");
    CHECK(series.size() == 563);
    CHECK(!series.empty() && series.front() == "BD;2023-01-02;-84.52");
    CHECK(!series.empty() && series.back() == "BD;2026-12-16;60188.28");

    // A known balance on a day anchors the account: before and after it.
    CHECK(sheetSet("BK;bk-1;Sparkasse Stmk;2024-12-31;10000"));
    CHECK((coreQuery("BANK") == std::vector<std::string>{
            "BANK;Sparkasse Stmk;41475.23;189790.3;260493.29;200305.01;1;2023-01-02", "CARDROWS;0"}));
    CHECK(sheetSnapshot().front() == "NW;41475.23;0;0;41475.23");
    series = coreQuery("BANKSERIES");
    std::string lastOf2024;
    for (const auto &l: series)
        if (l.compare(3, 10, "2024-12-31") <= 0) lastOf2024 = l;
    CHECK(lastOf2024.size() > 14 && lastOf2024.substr(14) == "10000");
    CHECK(!series.empty() && series.back() == "BD;2026-12-16;41475.23");
    CHECK(sheetList("BK") == std::vector<std::string>{"BK;bk-1;Sparkasse Stmk;2024-12-31;10000"});
    CHECK(!sheetSet("BK;bk-2;Sparkasse Stmk;2024-02-30;1"));
    CHECK(!sheetSet("BK;bk-2;;2024-01-01;1"));
    CHECK(sheetSet("BK;bk-3;Overdrawn;2024-01-01;-250.5"));   // no rows: listed, counted nowhere
    CHECK(sheetSnapshot().front() == "NW;41475.23;0;0;41475.23");
    CHECK(sheetDelete("BKbk-3"));
    CHECK(sheetDelete("BKbk-1"));
    CHECK(sheetSnapshot().front() == "NW;60188.28;0;0;60188.28");
    clearAll();

    // Next to a CDC card: the card hero keeps exactly its own figure.
    CHECK(initWithData(cdcCard, Mode::Card, "tests.log", 0));
    tm = DataHolder::getInstance().getTransactionManager();
    tm->calculateWalletBalances();
    const double cardOnly = tm->getTotalMoneySpentCard();
    CHECK(std::fabs(cardOnly) > 1.0);
    CHECK(appendWithData(lines, Mode::Custom, "tests.log", 0));
    tm = DataHolder::getInstance().getTransactionManager();
    tm->calculateWalletBalances();
    CHECK_NEAR(tm->getTotalMoneySpentCard(), cardOnly, 1e-9);
    const auto mixed = coreQuery("BANK");
    CHECK(mixed.size() == 2 && mixed.back() != "CARDROWS;0" && mixed.back().rfind("CARDROWS;", 0) == 0);
    clearAll();
}

void testMappedCsv() {
    testMappedSerde();
    testMappedNumbersAndDates();
    testMappedBroker();
    testMappedExchange();
    testMappedForeignCurrency();
    testMappedCardRowTakesItsRate();
    testMappedBank();
    testMappedPreview();
    testMappedFlatex();
    testMappedLibraryAndSheet();
    testMappedCardRename();
    testMappedCardRefreshSurvivesLoad();
    testMappedIsinShape();
    testMappedStmkUmsaetze();
    testBankAccount();
}
