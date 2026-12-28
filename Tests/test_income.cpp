// Core unit tests: the income view (payments by month, the last 12 months,
// the cadence and the next 12 months projected per position).

#include "test_util.h"
#include <algorithm>
#include <array>
#include "../Income.h"
#include "../Util/Date.h"
#include "../Spending.h"
#include "../MappedCsv.h"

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
        return DateUtil::epochDay(a.date.tm_year + 1900, a.date.tm_mon + 1, a.date.tm_mday) <
               DateUtil::epochDay(b.date.tm_year + 1900, b.date.tm_mon + 1, b.date.tm_mday);
    });
    data.held["IE00B3XXRP09"] = 20;

    const long long today = DateUtil::epochDay(2026, 1, 10);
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
    CHECK(has(out, "II;S:IE00B3XXRP09;1,2,3,4"));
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
    const auto out = Income::compute(data, DateUtil::epochDay(2026, 1, 10));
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
    const auto out = Income::compute(data, DateUtil::epochDay(2025, 6, 1));
    CHECK(has(out, "IM;2025-02;2;0.5;1.5"));
    CHECK(has(out, "IM;2025-03;4;1.1;2.9"));
    // 4 shares then, 2 today: half the dividend a year later.
    CHECK(has(out, "IX;2026-03-10;IE00B4L5Y983;2"));
    CHECK(has(out, "IT;6;4.4;4"));
}

static void testIncomeTradeRepublicStatement() {
    SECTION("income: the statement's net income in a withholding year is grossed up like the tax overview");
    auto lines = loadFixture("tr_statement.txt");
    if (lines.empty()) return;
    {
        // January to March 2025: the broker withheld nothing yet.
        TransactionManager early;
        early.importTradeRepublic(lines);
        const auto owed = Tax::income(early.getTransactions(), "");
        CHECK(owed.rows.size() == 2 && std::fabs(owed.rows[0].gross - 0.46) < 1e-9 && owed.rows[0].withheld == 0.0);
    }
    for (auto &l: lines)
        for (size_t at = l.find("2025"); at != std::string::npos; at = l.find("2025", at)) l.replace(at, 4, "2026");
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

static void testIncomeForeignRate() {
    SECTION("income: a foreign dividend is valued at the day's rate, unpriced without it");
    auto lines = loadFixture("mapped_broker.csv");
    if (lines.size() < 4) return;
    // The distribution paid in USD (needs asks for its rate).
    const std::string from = "12,50;;3,44;EUR;R3";
    CHECK(lines[3].find(from) != std::string::npos);
    lines[3].replace(lines[3].find(from), from.size(), "12,50;;3,44;USD;R3");
    MappedCsv::Profile p;
    CHECK(MappedCsv::fromLine(
            "MP;u-broker;Broker;d=%3B|dc=,|df=%25d.%25m.%25Y|hr=0|c.amount=Betrag|c.currency=W\xC3\xA4hrung|"
            "c.date=Datum|c.fee=Geb\xC3\xBChr|c.id=Referenz|c.isin=ISIN|c.kind=Typ|c.name=Bezeichnung|"
            "c.price=Kurs|c.quantity=St\xC3\xBC" "ck|c.tax=Steuer|k.Einzahlung=DEPOSIT|k.Kauf=BUY|k.Verkauf=SELL|"
            "k.Aussch\xC3\xBCttung=DIVIDEND|k.Zinsen=INTEREST|k.Steuer=TAX|k.Geb\xC3\xBChr=FEE|kd=IGNORE|sg=bykind|"
            "cu=EUR|t=securities|cl=1",
            p));
    TransactionManager tm;
    tm.importMapped(lines, p);
    const auto needs = Tax::needs(tm.getTransactions());
    CHECK(std::find(needs.begin(), needs.end(), "FX;USD;2025-03-15") != needs.end());
    auto dividend = [](const Tax::IncomeData &data) -> const Tax::IncomeRow * {
        for (const auto &r: data.rows)
            if (!r.interest && !r.tax && r.isin == "IE00B4L5Y983") return &r;
        return nullptr;
    };
    const auto none = Tax::income(tm.getTransactions(), "");
    const Tax::IncomeRow *bare = dividend(none);
    CHECK(bare != nullptr && !bare->priced && bare->gross == 0.0);
    // Income::compute counts it as IW;NOPRICE (the flag is the rate signal).
    const auto rated = Tax::income(tm.getTransactions(), "FX;USD;2025-03-15;0.9");
    const Tax::IncomeRow *priced = dividend(rated);
    CHECK(priced != nullptr && priced->priced);
    if (priced != nullptr) CHECK_NEAR(priced->gross, 12.5 * 0.9, 1e-9);
}

static void testIncomeSameDayAndReversal() {
    SECTION("income: a payment booked in two rows on one day keeps its quarterly rhythm");
    Tax::IncomeData data;
    int id = 1;
    for (const auto &[y, m]: std::vector<std::pair<int, int>>{{2025, 3}, {2025, 6}, {2025, 9}, {2025, 12}})
        for (int k = 0; k < 2; ++k) data.rows.push_back(pay(id++, y, m, 15, "IE00B3XXRP09", 5, 10));
    data.held["IE00B3XXRP09"] = 10;
    const long long today = DateUtil::epochDay(2025, 12, 31);
    auto out = Income::compute(data, today);
    CHECK(std::any_of(out.begin(), out.end(), [](const std::string &l) { return l.rfind("IS;IE00B3XXRP09;", 0) == 0 && l.find(";QUARTERLY;") != std::string::npos; }));

    SECTION("income: a source's rows are the payments of its last 12 months");
    Tax::IncomeData old = data;
    old.rows.insert(old.rows.begin(), pay(99, 2023, 3, 15, "IE00B3XXRP09", 5, 10));
    out = Income::compute(old, today);
    for (const auto &l: out)
        if (l.rfind("II;S:IE00B3XXRP09;", 0) == 0) CHECK(l.find("99") == std::string::npos);
    CHECK(countPrefix(out, "II;S:IE00B3XXRP09;") == 1);

    SECTION("income: a payment taken back is not expected again");
    Tax::IncomeData taken;
    taken.held["US0378331005"] = 10;
    taken.rows = {pay(1, 2025, 10, 1, "US0378331005", 10, 10), pay(2, 2025, 10, 3, "US0378331005", -10, 10),
                  pay(3, 2025, 10, 4, "US0378331005", 9, 10)};
    out = Income::compute(taken, today);
    CHECK(countPrefix(out, "IX;") == 1);
    CHECK(has(out, "IX;2026-10-04;US0378331005;9"));
    // Taken back over more than one payment: the newest go first, the rest of the older one stays expected.
    Tax::IncomeData more;
    more.held["US0378331005"] = 10;
    more.rows = {pay(1, 2025, 9, 1, "US0378331005", 10, 10), pay(2, 2025, 10, 1, "US0378331005", 4, 10),
                 pay(3, 2025, 10, 3, "US0378331005", -7, 10)};
    const auto rest = Income::compute(more, today);
    CHECK(countPrefix(rest, "IX;") == 1);
    CHECK(has(rest, "IX;2026-09-01;US0378331005;7"));
    CHECK(std::any_of(out.begin(), out.end(), [](const std::string &l) { return l.rfind("IS;US0378331005;9;9;2;", 0) == 0 && l.substr(l.rfind(';')) == ";9"; }));
}

static void testIncomeRhythm() {
    const long long today = DateUtil::epochDay(dateOf(2026, 1, 1));
    const auto rhythm = [&](const std::vector<std::array<int, 3>> &days) {
        Tax::IncomeData data;
        data.held["US0378331005"] = 2;
        int id = 0;
        for (const auto &[y, m, d]: days) data.rows.push_back(pay(++id, y, m, d, "US0378331005", 1, 2));
        for (const auto &l: Income::compute(data, today))
            if (l.rfind("IS;", 0) == 0) return TextUtil::splitRaw(l, ';')[5];
        return std::string("none");
    };
    SECTION("income: the rhythm is the middle gap of the last two years");
    CHECK(rhythm({{2024, 7, 1}, {2025, 1, 1}, {2025, 7, 1}}) == "SEMIANNUAL");
    CHECK(rhythm({{2024, 6, 1}, {2025, 6, 1}}) == "ANNUAL");
    // Gaps of 200, 30, 31, 30 and 31 days, the long one first: monthly, whatever the order.
    CHECK(rhythm({{2025, 1, 12}, {2025, 7, 31}, {2025, 8, 30}, {2025, 9, 30}, {2025, 10, 30}, {2025, 11, 30}}) == "MONTHLY");
    CHECK(rhythm({{2025, 6, 1}, {2025, 6, 1}}) == "IRREGULAR");
    // Older than two years: no second payment to measure from.
    CHECK(rhythm({{2023, 6, 1}, {2025, 6, 1}}) == "IRREGULAR");

    SECTION("income: a payment booked ahead counts from its day on");
    Tax::IncomeData ahead;
    ahead.held["US0378331005"] = 2;
    ahead.rows = {pay(1, 2025, 12, 1, "US0378331005", 3, 2), pay(2, 2026, 1, 2, "US0378331005", 5, 2)};
    CHECK(has(Income::compute(ahead, today), "IT;3;3;3"));
    CHECK(has(Income::compute(ahead, today + 1), "IT;8;8;8"));

    SECTION("income: a payout taken back lowers its own source's forecast, the newest first");
    Tax::IncomeData back;
    back.held = {{"US0378331005", 2}, {"IE00B3XXRP09", 2}};
    back.rows = {pay(1, 2025, 3, 1, "US0378331005", 4, 2), pay(2, 2025, 6, 1, "US0378331005", 4, 2),
                 pay(3, 2025, 7, 1, "IE00B3XXRP09", 9, 2), pay(4, 2025, 8, 1, "US0378331005", -6, 2)};
    const auto lines = Income::compute(back, today);
    CHECK(has(lines, "IX;2026-03-01;US0378331005;2"));
    CHECK(has(lines, "IX;2026-07-01;IE00B3XXRP09;9"));
    CHECK(countPrefix(lines, "IX;") == 2);
    CHECK(has(lines, "IT;11;11;11"));

    SECTION("income: the calendar is in the order of the days, whatever the file's");
    Tax::IncomeData mixed;
    mixed.held = {{"US0378331005", 2}, {"IE00B3XXRP09", 2}};
    mixed.rows = {pay(1, 2025, 9, 1, "US0378331005", 1, 2), pay(2, 2025, 2, 1, "IE00B3XXRP09", 1, 2)};
    std::vector<std::string> calendar;
    for (const auto &l: Income::compute(mixed, today)) if (l.rfind("IX;", 0) == 0) calendar.push_back(l);
    CHECK((calendar == std::vector<std::string>{"IX;2026-02-01;IE00B3XXRP09;1", "IX;2026-09-01;US0378331005;1"}));
}

void testIncome() {
    testIncomeRhythm();
    testIncomeSameDayAndReversal();
    testIncomeForeignRate();
    testIncomeFlags();
    testIncomeCadenceAndProjection();
    testIncomeTradeRepublicExport();
    testIncomeTradeRepublicStatement();
}
