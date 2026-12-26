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
