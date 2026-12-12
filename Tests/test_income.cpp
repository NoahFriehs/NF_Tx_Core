// Core unit tests: the income view (payments by month, the last 12 months,
// the cadence and the next 12 months projected per position).

#include "test_util.h"
#include <algorithm>
#include "../Income.h"
#include "../Spending.h"

static bool has(const std::vector<std::string> &lines, const std::string &line) {
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

static size_t countPrefix(const std::vector<std::string> &lines, const std::string &prefix) {
    return std::count_if(lines.begin(), lines.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
}

static std::tm dateOf(int y, int m, int d) {
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = d;
    return t;
}

static Tax::IncomeRow pay(int id, int y, int m, int d, const std::string &isin, double gross, double qty) {
    Tax::IncomeRow r;
    r.id = id;
    r.date = dateOf(y, m, d);
    r.isin = isin;
    r.gross = gross;
    r.heldQty = qty;
    return r;
}

static void testIncomeCadenceAndProjection() {
    SECTION("income: months, the last 12 months, cadence and the projection, hand-computed");
    Tax::IncomeData data;
    // Quarterly: 5.00 on 10 shares; 20 shares today -> 10.00 each, a year later.
    data.rows.push_back(pay(1, 2025, 3, 15, "IE00B3XXRP09", 5, 10));
    data.rows.push_back(pay(2, 2025, 6, 15, "IE00B3XXRP09", 5, 10));
    data.rows.push_back(pay(3, 2025, 9, 15, "IE00B3XXRP09", 5, 10));
    data.rows.push_back(pay(4, 2025, 12, 15, "IE00B3XXRP09", 5, 10));
    // Monthly, sold since: no projection, no calendar entry.
    data.rows.push_back(pay(5, 2025, 10, 1, "US0378331005", 1, 2));
    data.rows.push_back(pay(6, 2025, 11, 1, "US0378331005", 1, 2));
    data.rows.push_back(pay(7, 2025, 12, 1, "US0378331005", 1, 2));
    // The cash account's interest: projected at the amount paid.
    Tax::IncomeRow interest = pay(8, 2025, 12, 1, "", 2, 0);
    interest.interest = true;
    data.rows.push_back(interest);
    // A tax row on a payment day: tax of that month, no payment.
    Tax::IncomeRow tax;
    tax.id = 9;
    tax.date = dateOf(2025, 12, 15);
    tax.tax = true;
    tax.withheld = 1.5;
    data.rows.push_back(tax);
    // Older than 12 months: in its month and the all-time total only.
    data.rows.push_back(pay(10, 2024, 12, 15, "IE00B3XXRP09", 4, 10));
    std::stable_sort(data.rows.begin(), data.rows.end(), [](const Tax::IncomeRow &a, const Tax::IncomeRow &b) {
        return Spending::epochDay(a.date.tm_year + 1900, a.date.tm_mon + 1, a.date.tm_mday) <
               Spending::epochDay(b.date.tm_year + 1900, b.date.tm_mon + 1, b.date.tm_mday);
    });
    data.held["IE00B3XXRP09"] = 20;

    const long long today = Spending::epochDay(2026, 1, 10);
    const auto out = Income::compute(data, today);
    CHECK(has(out, "IM;2024-12;4;0;4"));
    CHECK(has(out, "IM;2025-12;8;1.5;6.5"));          // 5 + 1 + 2, the 1.50 tax row
    CHECK(has(out, "IM;2025-03;5;0;5"));
    CHECK(has(out, "IS;IE00B3XXRP09;20;24;5;QUARTERLY;2025-12-15;40"));
    CHECK(has(out, "IS;CASH;2;2;1;IRREGULAR;2025-12-01;2"));
    CHECK(has(out, "IS;US0378331005;3;3;3;MONTHLY;2025-12-01;0"));
    // 12 months: 20 + 3 + 2 = 25 gross, 1.50 tax; 40 + 2 projected.
    CHECK(has(out, "IT;25;23.5;42"));
    CHECK(countPrefix(out, "IX;") == 5);
    CHECK(has(out, "IX;2026-03-15;IE00B3XXRP09;10"));
    CHECK(has(out, "IX;2026-12-01;CASH;2"));
    // The largest projection first.
    const auto firstIs = std::find_if(out.begin(), out.end(), [](const std::string &l) { return l.rfind("IS;", 0) == 0; });
    CHECK(firstIs != out.end() && firstIs->rfind("IS;IE00B3XXRP09;", 0) == 0);
    CHECK(has(out, "II;M:2025-12;7,8,4,9"));
    CHECK(has(out, "II;S:IE00B3XXRP09;10,1,2,3,4"));
    CHECK(countPrefix(out, "IW;") == 0);
}

static void testIncomeFlags() {
    SECTION("income: an unpriced foreign payment and a payment before any known buy are flagged");
    Tax::IncomeData data;
    Tax::IncomeRow usd = pay(1, 2025, 11, 15, "US0378331005", 0, 2);
    usd.priced = false;   // a USD dividend without its FX rate: 0, flagged
    data.rows.push_back(usd);
    // No shares known at the payment: projected at the amount paid, flagged.
    data.rows.push_back(pay(2, 2025, 12, 15, "IE00B3XXRP09", 6, 0));
    data.held["IE00B3XXRP09"] = 20;
    data.held["US0378331005"] = 2;
    const auto out = Income::compute(data, Spending::epochDay(2026, 1, 10));
    CHECK(has(out, "IW;NOPRICE;1"));
    CHECK(has(out, "IW;NOQTY;IE00B3XXRP09"));
    CHECK(!has(out, "IW;NOQTY;US0378331005"));
    CHECK(has(out, "IX;2026-12-15;IE00B3XXRP09;6"));
}

static void testIncomeTradeRepublicExport() {
    SECTION("income: the Trade Republic export - gross rows, tax rows, a deemed debit left out");
    const auto lines = loadFixture("tr_transactions.csv");
    if (lines.empty()) return;
    TransactionManager tm;
    tm.importTradeRepublic(lines);
    const auto data = Tax::income(tm.getTransactions(), "");
    // Interest 2.00 + its 0.50 tax row, the 4.00 dividend + its 1.10 tax
    // row; the deemed distribution's KESt and the sales' tax rows are no income.
    CHECK(data.rows.size() == 4);
    CHECK(data.held.size() == 1 && data.held.count("IE00B4L5Y983") && data.held.at("IE00B4L5Y983") == 2.0);
    const auto out = Income::compute(data, Spending::epochDay(2025, 6, 1));
    CHECK(has(out, "IM;2025-02;2;0.5;1.5"));
    CHECK(has(out, "IM;2025-03;4;1.1;2.9"));
    // 4 shares then, 2 today: half the dividend a year later.
    CHECK(has(out, "IX;2026-03-10;IE00B4L5Y983;2"));
    CHECK(has(out, "IT;6;4.4;4"));
}

static void testIncomeTradeRepublicStatement() {
    SECTION("income: the statement's net income in a withholding year is grossed up like the tax overview");
    const auto lines = loadFixture("tr_statement.txt");
    if (lines.empty()) return;
    TransactionManager tm;
    tm.importTradeRepublic(lines);
    const auto data = Tax::income(tm.getTransactions(), "");
    CHECK(data.rows.size() == 2);
    if (data.rows.size() != 2) return;
    // 0.46 interest net of 25 %, 3.00 fund income net of 27.5 % on 2 shares.
    CHECK(data.rows[0].interest && data.rows[0].isin.empty());
    CHECK_NEAR(data.rows[0].gross, 0.46 / 0.75, 1e-9);
    CHECK_NEAR(data.rows[0].withheld, 0.46 / 0.75 - 0.46, 1e-9);
    CHECK(data.rows[1].isin == "LU1681043599");
    CHECK_NEAR(data.rows[1].gross, 3.0 / 0.725, 1e-9);
    CHECK_NEAR(data.rows[1].heldQty, 2.0, 1e-9);
}

void testIncome() {
    testIncomeFlags();
    testIncomeCadenceAndProjection();
    testIncomeTradeRepublicExport();
    testIncomeTradeRepublicStatement();
}
