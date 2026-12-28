// flatex trade confirmations: read by label from the content-order text,
// checked by their own arithmetic, booked into the ISIN wallet once.
#include "test_util.h"
#include "../FlatexNote.h"

namespace {

//! [lines] with the first line containing [from] changed to [to] there.
std::vector<std::string> edited(std::vector<std::string> lines, const std::string &from, const std::string &to) {
    for (auto &l: lines) {
        const size_t at = l.find(from);
        if (at == std::string::npos) continue;
        l.replace(at, from.size(), to);
        break;
    }
    return lines;
}

} // namespace

void testFlatexNotes() {
    DataHolder::getInstance().resetForTests();
    SECTION("flatex: a buy note read by label, footer first (synthetic fixture)");
    {
        const auto lines = loadFixture("flatex_buy.txt");
        CHECK(FlatexNote::looksLikeNote(lines));
        CHECK(TransactionParser::detectMode(lines) == Mode::Flatex);
        CHECK(!FlatexNote::looksLikeNote(loadFixture("tr_statement.txt")));
        std::string why;
        const auto n = FlatexNote::parse(lines, &why);
        CHECK(n.has_value());
        if (n) {
            CHECK(n->buy);
            CHECK(n->order == "123456789/1");
            CHECK(n->isin == "IE00B4L5Y983");
            CHECK(n->name == "ISHSIII-CORE MSCI WORLD U.ETF");
            CHECK(n->date.tm_year == 126 && n->date.tm_mon == 2 && n->date.tm_mday == 13);
            CHECK(n->date.tm_hour == 9 && n->date.tm_min == 41);
            CHECK_NEAR(n->quantity, 1010.5, 1e-9);
            // The first "Kurs:" / "Kurswert:" are the trade's, not the
            // issue-surcharge block's further down.
            CHECK_NEAR(n->price, 85.418, 1e-9);
            CHECK_NEAR(n->value, 86314.89, 1e-9);
            CHECK_NEAR(n->fees, 6.40, 1e-9);
            CHECK_NEAR(n->tax, 0.0, 1e-9);
            CHECK_NEAR(n->total, -86321.29, 1e-9);
        }
    }

    SECTION("flatex: a note without an execution time holds no time");
    {
        const auto n = FlatexNote::parse(edited(loadFixture("flatex_buy.txt"), "Ausführungszeit 09:41 Uhr", ""));
        CHECK(n.has_value());
        CHECK(n && n->date.tm_mday == 13 && n->date.tm_hour == 0 && n->date.tm_min == 0);
    }

    SECTION("flatex: the Android extractor's no-break spaces and one label per line");
    {
        std::vector<std::string> lines;
        for (auto l: loadFixture("flatex_buy.txt")) {
            for (size_t at = l.find(" EUR"); at != std::string::npos; at = l.find(" EUR", at + 2))
                l.replace(at, 1, "\xC2\xA0");
            // "Ausgeführt: 1.010,500000 St. Kurswert: 86.314,89 EUR" -> two lines
            const size_t second = l.find(" Kurswert:");
            if (second != std::string::npos && second > 0) {
                lines.push_back(l.substr(0, second));
                lines.push_back(l.substr(second + 1));
            } else {
                lines.push_back(l);
            }
        }
        const auto n = FlatexNote::parse(lines);
        CHECK(n.has_value() && std::fabs(n->value - 86314.89) < 1e-9 && std::fabs(n->total + 86321.29) < 1e-9);
    }

    SECTION("flatex: figures that do not add up, other currencies and missing fields are rejected");
    {
        const auto lines = loadFixture("flatex_buy.txt");
        std::string why;
        CHECK(!FlatexNote::parse(edited(lines, "Endbetrag: -86.321,29", "Endbetrag: -86.400,00"), &why));
        CHECK(why.find("total") != std::string::npos);
        CHECK(!FlatexNote::parse(edited(lines, "Kurs: 85,418000", "Kurs: 85,000000"), &why));
        CHECK(why.find("price") != std::string::npos);
        CHECK(!FlatexNote::parse(edited(lines, "Endbetrag: -86.321,29 EUR", "Endbetrag: -86.321,29 USD"), &why));
        CHECK(!FlatexNote::parse(edited(lines, "Auftragsnummer", "Auftrag"), &why));
        CHECK(why == "no order number");
        CHECK(!FlatexNote::parse(edited(lines, "(IE00B4L5Y983/A0RPWH)", "(A0RPWH)"), &why));
        // A second order in one file is refused, not half-imported.
        auto two = lines;
        for (const auto &l: lines) {
            if (l.find("Nr. ") != std::string::npos && l.find("Kauf") != std::string::npos) {
                std::string other = l;
                other.replace(other.find("Nr. ") + 4, 1, "9");
                two.push_back(other);
            }
        }
        CHECK(!FlatexNote::parse(two, &why));
        CHECK(why == "more than one order in the file");
        // A buy with a positive total is no buy.
        CHECK(!FlatexNote::parse(edited(lines, "Endbetrag: -86.321,29", "Endbetrag: 86.321,29")));
    }

    SECTION("flatex: a buy books the ISIN wallet at the total paid; the same order again books nothing");
    {
        TransactionManager tm;
        CHECK(tm.importFlatex(loadFixture("flatex_buy.txt")) == 1);
        CHECK(tm.getFailedLines() == 0);
        CHECK(tm.getWallets().count("EUR") == 0);   // no cash leg
        CHECK(tm.getWallets().count("IE00B4L5Y983") == 1);
        if (tm.getWallets().count("IE00B4L5Y983") == 1) {
            const auto &etf = tm.getWallets().at("IE00B4L5Y983");
            CHECK_NEAR(static_cast<double>(etf.getBalance()), 1010.5, 1e-9);
            CHECK_NEAR(static_cast<double>(etf.getMoneySpent()), 86321.29, 1e-6);
            CHECK(!etf.getTransactions().empty() &&
                  etf.getTransactions()[0].getTransactionHash() == "flx:123456789/1");
        }
        checkLedgersSurviveLoad(tm, "flatex");
        // Downloaded twice under another name: the order number decides.
        CHECK(tm.importFlatex(edited(loadFixture("flatex_buy.txt"), "Graz, 15.03.2026", "Graz, 16.03.2026")) == 0);
        CHECK(tm.getFailedLines() == 0);
        CHECK(tm.getDuplicateSkips() == 1);
        CHECK(tm.getTransactions().size() == 1);
        // A note that does not parse books nothing and counts as failed.
        CHECK(tm.importFlatex(edited(loadFixture("flatex_buy.txt"), "Endbetrag: -86.321,29", "Endbetrag: -1,00")) == 0);
        CHECK(tm.getFailedLines() == 1);
    }

    SECTION("flatex: a sale (provisional) books the total received; tax lands in the withheld scope");
    {
        const auto sale = FlatexNote::parse(loadFixture("flatex_sale.txt"));
        CHECK(sale.has_value() && !sale->buy && std::fabs(sale->tax - 6.07) < 1e-9 &&
              std::fabs(sale->total - 347.53) < 1e-9);
        TransactionManager tm;
        CHECK(tm.importFlatex(loadFixture("flatex_buy.txt")) == 1);
        CHECK(tm.importFlatex(loadFixture("flatex_sale.txt")) == 1);
        const auto &etf = tm.getWallets().at("IE00B4L5Y983");
        CHECK_NEAR(static_cast<double>(etf.getBalance()), 1006.5, 1e-9);
        CHECK_NEAR(static_cast<double>(etf.getMoneySpent()), 86321.29 - 347.53, 1e-6);
        checkLedgersSurviveLoad(tm, "flatex-sale");
        // The gain is read from the 360 before fees and KESt (the fees are no
        // deduction), the KESt counts as withheld.
        std::string sold, scope;
        for (const auto &l: Tax::compute(tm.getTransactions(), "")) {
            if (l.rfind("TSD;", 0) == 0 && l.find(";IE00B4L5Y983;4;360;") != std::string::npos) sold = l;
            if (l.rfind("TK;2026;", 0) == 0) scope = l;
        }
        CHECK(!sold.empty());
        CHECK(scope.rfind("TK;2026;D;", 0) == 0);
        CHECK(TextUtil::splitRaw(scope, ';').size() > 9 && TextUtil::splitRaw(scope, ';')[9] == "6.07");
    }

    SECTION("flatex: the C surface starts a model and adds onto one");
    {
        auto &dh = DataHolder::getInstance();
        CHECK(initWithData(loadFixture("flatex_buy.txt"), Mode::Flatex, "tests.log", 0));
        CHECK(dh.getTransactionManager()->getWallets().count("IE00B4L5Y983") == 1);
        CHECK(appendWithData(loadFixture("flatex_sale.txt"), Mode::Flatex, "tests.log", 0));
        CHECK(appendWithData(loadFixture("flatex_sale.txt"), Mode::Flatex, "tests.log", 0));   // a duplicate is fine
        CHECK(dh.getTransactionManager()->getTransactions().size() == 2);
        CHECK(initWithData(loadFixture("cdc_crypto.csv"), Mode::CDC, "tests.log", 0));
        CHECK(appendWithData(loadFixture("flatex_buy.txt"), Mode::Flatex, "tests.log", 0));
        CHECK(dh.getTransactionManager()->getWallets().count("IE00B4L5Y983") == 1);
        CHECK(!initWithData(edited(loadFixture("flatex_buy.txt"), "Auftragsnummer", "Auftrag"), Mode::Flatex,
                            "tests.log", 0));
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }
}

//! The tax note of an accumulating fund: tax out of the account, no units, no cash row.
void testFlatexAccumulation() {
    const auto note = loadFixture("flatex_accumulation.txt");
    const std::string isin = "IE00B4L5Y983";
    const auto linesOf = [](const std::string &query, const std::string &prefix) {
        std::vector<std::string> out;
        for (const auto &l: coreQuery(query)) if (l.rfind(prefix, 0) == 0) out.push_back(l);
        return out;
    };
    SECTION("flatex: the note of an accumulating fund books the tax, not a unit and not a cent invested");
    DataHolder::getInstance().resetForTests();
    CHECK(TransactionParser::detectMode(note) == Mode::Flatex);
    CHECK(initWithData(loadFixture("flatex_buy.txt"), Mode::Flatex, "tests.log", 0));
    const auto net = [] { return sheetSnapshot().front(); };
    const std::string before = net();
    CHECK(appendWithData(note, Mode::Flatex, "tests.log", 0));
    const auto booked = [] { return DataHolder::getInstance().getTransactionManager()->getTransactions().size(); };
    CHECK(booked() == 2);
    CHECK(appendWithData(note, Mode::Flatex, "tests.log", 0));   // the same PDF again
    CHECK(booked() == 2);
    {
        auto &tm = *DataHolder::getInstance().getTransactionManager();
        CHECK(tm.getWallets().count("EUR") == 0);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at(isin).getBalance()), 1010.5, 1e-9);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at(isin).getMoneySpent()), 86321.29, 1e-6);
        checkLedgersSurviveLoad(tm, "flatex-accumulation");
    }
    CHECK(net() == before);
    CHECK(linesOf("DEPOTROWS;" + isin + ";flatex", "DS;") == std::vector<std::string>{"DS;1010.5;86321.29;0;0"});

    SECTION("flatex: a fund's name may hold a bracket of its own");
    {
        auto lines = note;
        for (auto &l: lines)
            if (l.rfind("Nr.", 0) == 0) l = "Nr.5000000001 XTR.(IE)-MSCI WORLD 1C (IE00B4L5Y983/A0RPWH)";
        CHECK(TransactionParser::detectMode(lines) == Mode::Flatex);
        const auto n = FlatexNote::parseAccumulation(lines);
        CHECK(n && n->isin == isin && n->name == "XTR.(IE)-MSCI WORLD 1C" && n->number == "5000000001");
    }

    SECTION("flatex: ... the tax stands for the income it was taken from, and raises the fund's cost");
    const auto year = [&] { return linesOf("TAX;", "TK;2026;D;"); };
    CHECK(year().size() == 1);
    if (!year().empty()) {
        const auto f = SheetSerde::splitLine(year().front());
        CHECK(f.size() > 9 && f[8] == "250" && f[9] == "68.75");
    }
    CHECK(appendWithData(loadFixture("flatex_sale.txt"), Mode::Flatex, "tests.log", 0));
    const auto sold = [&] {
        const auto l = linesOf("TAX;", "TSD;");
        return l.empty() ? std::vector<std::string>(9) : SheetSerde::splitLine(l.front());
    };
    const std::string saleDay = sold()[1];
    if (saleDay > "2026-07-18") CHECK_NEAR(std::stod(sold()[5]), 4 * (86314.89 + 250) / 1010.5, 0.01);
    CHECK(saleDay.size() == 10);

    SECTION("flatex: ... the money flow names it, and the cash the user knows of goes down by it");
    CHECK(linesOf("FLOWBUYS;2026-07;2026-07;flatex", "FT;") == std::vector<std::string>{"FT;68.75"});
    CHECK(linesOf("FLOWBUYS;2026-06;2026-06;flatex", "FT;").empty());
    CHECK(linesOf("FLOWBUYS;2026-07;2026-07;tr", "FT;").empty());
    CHECK(sheetSet("BK;bk-f;depot:flatex;2026-07-01;100"));
    CHECK((coreQuery("DEPOTCASH;2026-07;flatex") == std::vector<std::string>{"DC;bk-f;depot:flatex;2026-07-01;100;31.25;1"}));
    // Known at the end of the day after it: the tax is in it.
    CHECK(sheetSet("BK;bk-f;depot:flatex;2026-07-19;100"));
    CHECK((coreQuery("DEPOTCASH;2026-07;flatex") == std::vector<std::string>{"DC;bk-f;depot:flatex;2026-07-19;100;100;1"}));

    SECTION("flatex: ... it survives a save and the app's own export");
    const auto tax = coreQuery("TAX;");
    const auto figures = linesOf("TAX;", "TK;");
    const auto flow = coreQuery("FLOWBUYS;2026-07;2026-07;flatex");
    const auto csv = TextUtil::splitRaw(exportCsv(), '\n');
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_flatex_accumulation").string() + "/";
    CHECK(save(dir));
    loadData(dir);
    CHECK(coreQuery("TAX;") == tax && coreQuery("FLOWBUYS;2026-07;2026-07;flatex") == flow);
    CHECK(initWithData(csv, Mode::OwnExport, "tests.log", 0));
    CHECK(linesOf("TAX;", "TK;") == figures && coreQuery("FLOWBUYS;2026-07;2026-07;flatex") == flow);   // the rows get new ids
    std::filesystem::remove_all(dir);

    SECTION("flatex: ... an entered distribution of the same year counts once");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData(loadFixture("flatex_buy.txt"), Mode::Flatex, "tests.log", 0));
    CHECK(appendWithData(note, Mode::Flatex, "tests.log", 0));
    CHECK(sheetSet("DD;dd-1;2026;" + isin + ";250;2026-07-18"));
    CHECK(year().size() == 1 && SheetSerde::splitLine(year().front())[8] == "250");
    CHECK(sheetDelete("DDdd-1"));

    SECTION("flatex: ... the note answers for the units at flatex only");
    {
        TransactionManager tm;
        CHECK(tm.importFlatex(loadFixture("flatex_buy.txt")) == 1 && tm.importFlatex(note) == 1);
        auto rows = tm.getTransactions();
        const auto scope = [&](const std::string &tag, const Tax::DeemedEntries &entered) {
            for (const auto &l: Tax::compute(rows, "", entered)) if (l.rfind("TK;2026;" + tag, 0) == 0) return SheetSerde::splitLine(l)[8];
            return std::string("-");
        };
        const auto has = [&](const std::string &head, const Tax::DeemedEntries &entered) {
            const auto l = Tax::compute(rows, "", entered);
            return std::any_of(l.begin(), l.end(), [&](const std::string &x) { return x.rfind(head, 0) == 0; });
        };
        const Tax::DeemedEntries dated{{{2026, isin}, {500, "2026-07-18"}}};
        CHECK(has("TDC;2026;" + isin + ";500", dated));
        // As many units at a place that withholds nothing: half of the entry is theirs.
        TransactionStruct own = rows.front().getTransactionStruct();
        own.transactionId += 1000;
        own.transactionHash = "manual:x";
        own.source = RowSourceTag::kManual;
        BaseTransaction bought;
        bought.fromTransactionStruct(own);
        rows.insert(rows.begin(), bought);
        CHECK(scope("D", dated) == "250" && scope("F", dated) == "250");
        CHECK(has("TDF;2026;" + isin + ";500", dated) && !has("TDC;", dated));
        CHECK(scope("D", {}) == "250");
    }

    SECTION("flatex: ... a note whose figures do not add up books nothing");
    for (const auto &[from, to]: std::vector<std::pair<std::string, std::string>>{
            {"Endbetrag : -68,75", "Endbetrag : -68,00"}, {"Endbetrag : -68,75", "Endbetrag : 68,75"},
            {"280,00 USD", "180,00 USD"}, {"1.010,50", "1.110,50"}, {"Zuflusstag", "Tag"}, {"68,75 EUR", "68,75 USD"},
            {"1,120000", "1,320000"}, {"(IE00B4L5Y983/A0RPWH)", "(A0RPWH)"}}) {
        TransactionManager tm;
        CHECK(tm.importFlatex(edited(note, from, to)) == 0);
        CHECK(tm.getFailedLines() == 1);
    }
    SECTION("flatex: a day or time no calendar has is no note: the save could not be read again");
    for (const char *day: {"18.13.2026", "18.99.2026", "18.00.2026", "31.06.2026", "00.07.2026", "29.02.2026"}) {
        TransactionManager tm;
        CHECK(tm.importFlatex(edited(note, "Zuflusstag : 18.07.2026", std::string("Zuflusstag : ") + day)) == 0 && tm.getFailedLines() == 1);
        CHECK(tm.importFlatex(edited(loadFixture("flatex_buy.txt"), "Handelstag 13.03.2026", std::string("Handelstag ") + day)) == 0 && tm.getFailedLines() == 1);
    }
    for (const char *time: {"24:00", "09:60", "99:99"})
        CHECK(!FlatexNote::parse(edited(loadFixture("flatex_buy.txt"), "09:41", time)));
    CHECK(FlatexNote::parse(edited(loadFixture("flatex_buy.txt"), "Handelstag 13.03.2026", "Handelstag 29.02.2024")));
    // Two notes in one file: refused, not half-read.
    auto two = note;
    two.push_back("Nr.5000000002 ISHSIII-CORE MSCI WORLD (IE00B4L5Y983/A0RPWH)");
    TransactionManager tm;
    CHECK(tm.importFlatex(two) == 0);
    // A note in EUR needs no rate.
    auto eur = note;
    for (const auto &[from, to]: std::vector<std::pair<std::string, std::string>>{
            {"0,3000 USD", "0,3000 EUR"}, {"303,15 USD", "303,15 EUR"}, {"280,00 USD", "250,00 EUR"}, {" Devisenkurs : 1,120000", ""}})
        eur = edited(eur, from, to);
    CHECK(tm.importFlatex(eur) == 1);
    DataHolder::getInstance().resetForTests();
}
