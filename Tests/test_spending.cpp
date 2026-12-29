// Core unit tests: CSV export, return metrics, mode detection, spending, watchlist, manual entry.

#include "test_util.h"
#include "../ReturnMetrics.h"
#include <sstream>
#include <algorithm>
#include <cmath>
#include <array>

void testCsvExport() {
    DataHolder::getInstance().resetForTests();
    SECTION("csv export: the byte-frozen contract (header, rows, sheet, stamp)");
    {
        // The full fixture state: rows in ALL THREE wallet maps (the
        // withdrawal lands in the inner AND the outside wallet, a
        // same-name/timestamp tie), an escaped ';' in both free-text
        // columns, a midnight timestamp, an empty description, and one
        // sheet entry per collection.
        auto tm = std::make_unique<TransactionManager>();
        std::vector<std::string> cryptoLines{
                CDC_HEADER,
                cdcLine("2026-03-01 00:00:00", "BTC", "-0.5", "-500", "crypto_withdrawal",
                        "Exchange out"),
                cdcLine("2026-03-02 09:00:00", "BTC", "0.5", "500", "crypto_purchase",
                        "Coinbase; buy"),
                cdcLine("2026-03-05 08:00:00", "ETH", "1", "3000",
                        "crypto_earn_interest_paid", ""),
                // crypto_purchase on the internal EUR buffer: the row joins
                // the wallet (a supercharger_deposit would not - the export
                // is the per-wallet state, exactly what the core shows).
                cdcLine("2026-03-03 14:15:00", "EUR", "500", "500", "crypto_purchase",
                        "Salary in"),
        };
        TransactionParser cryptoParser(cryptoLines);
        cryptoParser.parseFromCsv(Mode::CDC);
        tm->setTransactions(cryptoParser.getTransactions(), Mode::CDC);

        // Card: no header (the parser skips it only when it matches).
        TransactionParser cardParser({
                "2026-03-04 16:20:00,Grocery Store Pay; loyalty,VISA,10.50,,,,-10.50,0,",
                "2026-03-01 11:11:11,EUR -> EUR,EUR,25,,,,25,0,",
        });
        cardParser.parseFromCsv(Mode::Card);
        tm->setTransactions(cardParser.getTransactions(), Mode::Card);
        tm->processTransactions();

        BalanceSheet sheet;
        CHECK(sheet.setLine("L;fx-1;Mortgage;100000;4.8;2025-01-01;-;800"));
        CHECK(sheet.setLine("A;fx-2;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-"));
        CHECK(sheet.setLine("G;fx-3;Target;1000;-;NET_WORTH"));

        // The Pinned instant: the liability trailer and the export stamp
        // share it, so the WHOLE file is byte-deterministic (the hand
        // value: n=15 months, i=0.004, P=100000, M=800 ->
        // 100000*1.004^15 - 800*(1.004^15-1)/0.004 = 93829.052746... ->
        // 93829.05275 at 10 significant digits).
        std::tm now{};
        now.tm_year = 2026 - 1900;
        now.tm_mon = 3;
        now.tm_mday = 1;
        now.tm_hour = 12;
        now.tm_min = 0;
        now.tm_sec = 0;

        CHECK(std::string(CsvExport::kHeaderLine) ==
              "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;balance_delta;bonus_delta;spent;group;type;to_currency;to_amount;native_amount;amount_bonus;flags;hash;notes;primary");
        CHECK(std::string(CsvExport::kHeaderLineV2) ==
              "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;balance_delta;bonus_delta;spent");
        CHECK(std::string(CsvExport::kHeaderLineV1) ==
              "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description");

        const std::string file = CsvExport::buildCsvFile(*tm, sheet, now);

        // The WHOLE file, byte-exact. Row order = (wallet name, date,
        // time); the inner/outside tie of the withdrawal keeps the
        // collection order (crypto inner before outside); a midnight
        // timestamp renders an empty time, held seconds HH:MM:SS; the
        // withdrawal's two copies share group 1 and the outside copy (the
        // row as parsed) is the primary one; the sheet section rides the
        // line serde (L with the core-computed trailer); the stamp is
        // the pinned instant.
        const std::string expected =
              "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;balance_delta;bonus_delta;spent;group;type;to_currency;to_amount;native_amount;amount_bonus;flags;hash;notes;primary\n"
              "2026-03-01;;BTC;crypto;crypto_withdrawal;-0.5;BTC;BTC;Exchange out;-0.5;0;0;1;9;;0;0;0;0;;USD;0\n"
              "2026-03-01;;BTC;outside;crypto_withdrawal;-0.5;BTC;BTC;Exchange out;0.5;0;500;1;9;;0;-500;0;0;;USD;1\n"
              "2026-03-02;09:00;BTC;crypto;crypto_purchase;0.5;BTC;BTC;Coinbase;; buy;0.5;0;500;2;0;;0;500;0;0;;USD;1\n"
              "2026-03-05;08:00;ETH;crypto;crypto_earn_interest_paid;1;ETH;ETH;;1;1;3000;3;6;;0;3000;1;0;;USD;1\n"
              "2026-03-03;14:15;EUR;crypto;crypto_purchase;500;EUR;;Salary in;500;0;500;4;0;;0;500;0;0;;USD;1\n"
              "2026-03-01;11:11:11;EUR -> EUR;card;EUR -> EUR;25;EUR;;EUR -> EUR;25;0;25;5;25;;0;25;0;0;;;1\n"
              // The card wallet name is the payment text itself (the wallet
              // map key), so it - and the tx_kind - carry the escaped ';';
              // the card's "currency" column holds the CARD name (VISA),
              // which is not fiat, so the symbol column repeats it.
              "2026-03-04;16:20;Grocery Store Pay;; loyalty;card;Grocery Store Pay;; loyalty;10.5;VISA;VISA;Grocery Store Pay;; loyalty;10.5;0;-10.5;6;25;;0;-10.5;0;0;;;1\n"
              "# balance sheet\n"
              "L;fx-1;Mortgage;100000;4.8;2025-01-01;-;800;bal;93829.05275\n"
              "A;fx-2;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-\n"
              "G;fx-3;Target;1000;-;NET_WORTH\n"
              "# exported 2026-04-01T12:00:00 by cdcsvparser\n";
        CHECK(file == expected);
    }

    SECTION("csv export: empty state is header + marker + stamp only");
    {
        TransactionManager tm;
        BalanceSheet sheet;
        std::tm now{};
        now.tm_year = 2027 - 1900;
        now.tm_mon = 11;
        now.tm_mday = 31;
        now.tm_hour = 23;
        now.tm_min = 59;
        now.tm_sec = 59;
        CHECK(CsvExport::buildCsvFile(tm, sheet, now) ==
              "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;balance_delta;bonus_delta;spent;group;type;to_currency;to_amount;native_amount;amount_bonus;flags;hash;notes;primary\n"
              "# balance sheet\n"
              "# exported 2027-12-31T23:59:59 by cdcsvparser\n");
    }

    SECTION("csv export: the C surface rides the live holder state");
    {
        auto &dh = DataHolder::getInstance();
        // Sanitize the holder's sheet (the earlier tests leave it in
        // their own states): every entry of every active kind goes.
        for (const std::string kind: {"L", "A", "G"}) {
            for (const auto &line: dh.sheetList(kind)) {
                const size_t semi = line.find(';');
                CHECK(semi != std::string::npos);
                if (semi == std::string::npos) continue;
                CHECK(dh.sheetDelete(kind + line.substr(1, semi - 1)));
            }
            CHECK(dh.sheetList(kind).empty());
        }

        // A live but never-processed manager: no rows, an empty sheet ->
        // exactly the three skeleton lines (the stamp value is the wall
        // clock, so the structure - not the value - is pinned here).
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        const std::string file = exportCsv();   // the plain C surface
        std::vector<std::string> lines;
        {
            size_t start = 0;
            while (true) {
                const size_t end = file.find('\n', start);
                if (end == std::string::npos) break;
                lines.push_back(file.substr(start, end - start));
                start = end + 1;
            }
            CHECK(file.substr(file.size() - 1) == "\n");   // trailing newline
        }
        CHECK(lines.size() == 3);
        CHECK(lines[0] ==
              "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;balance_delta;bonus_delta;spent;group;type;to_currency;to_amount;native_amount;amount_bonus;flags;hash;notes;primary");
        CHECK(lines[1] == "# balance sheet");
        CHECK(lines[2].size() == 45);   // "# exported " + ISO-8601 (19) + " by cdcsvparser"
        CHECK(lines[2].rfind("# exported ", 0) == 0);
        CHECK(lines[2].ends_with(" by cdcsvparser"));

        // Leave the C surface on a never-ready manager again.
        dh.setTransactionManager(std::make_unique<TransactionManager>());
    }
}


// --------------------------------------------------- return-metric tests ---
//
// The TWR + MWR/IRR contract of the core's pure return metric, pinned
// against hand-computed fixtures (every expected figure derived
// independently of the code under test): the chain-of-periods TWR, the
// bisection MWR (the window-rate equation V_end = V_0*x + the grown
// post-start flows), the 365-geometric annualization, and the honesty
// markers (<30-day span, all-zero CF stream, non-computable periods).

//! The TWR / MWR (and benchmark) lines without the PNL line - the
//! fixtures below pin the rates; PNL has its own checks.
static std::string rates(const std::string &result) {
    std::string out;
    size_t start = 0;
    while (start <= result.size()) {
        const size_t nl = result.find('\n', start);
        const std::string line = result.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        if (line.rfind("PNL;", 0) != 0) out += (out.empty() ? "" : "\n") + line;
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

static void testReturnsWithNegativeDust() {
    SECTION("returns: a sold-out wallet a hair below zero backs the return, a real minus does not");
    const auto twr = [](const char *rest) {
        std::string series = "R;2025-01-01;1000.000000;0.000000\nR;2025-02-15;1100.000000;0.000000\n"
                             "R;2025-03-01;";
        return ReturnMetrics::compute(series + rest + ";-1100.000000\nR;2025-03-20;" + rest + ";0.000000");
    };
    CHECK(twr("-0.090000").find("VALUATION") == std::string::npos);
    CHECK(twr("-0.090000").rfind("TWR;0.0999", 0) == 0 || twr("-0.090000").rfind("TWR;0.1", 0) == 0);
    CHECK(twr("-20.000000").find("VALUATION") != std::string::npos);
}

static void testExportTextIsNoFormula() {
    SECTION("export: a text a spreadsheet would run or misquote goes out marked and comes back as it was");
    for (const char *text: {"=1+1", "+43 660", "-5 Rabatt", "@home", "\"half quote", "%3Dplain", "100% =ok"}) {
        auto tm = buildTmFromCdcLines({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "BTC", "1", "100", "crypto_purchase")});
        TransactionStruct s = tm->getTransactions().front().getTransactionData().getTransactionStruct();
        s.description = text;
        BaseTransaction tx;
        tx.setTransactionData(s);
        TransactionManager one;
        std::vector<BaseTransaction> rows{tx};
        one.setTransactions(rows, Mode::CDC);
        one.processTransactions();
        const std::string file = CsvExport::buildCsvFile(one, BalanceSheet(), SheetSerde::todayWallClock());
        for (const char first: {'=', '+', '-', '@', '"'}) CHECK(file.find(std::string(";BTC;") + first) == std::string::npos);
        std::vector<std::string> lines;
        std::istringstream in(file);
        for (std::string line; std::getline(in, line);) lines.push_back(line);
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData(lines, static_cast<int>(Mode::OwnExport), "tests.log", 0));
        const auto &back = DataHolder::getInstance().getTransactionManager()->getTransactions();
        CHECK(back.size() == 1 && back.front().getTransactionData().description == text);
        DataHolder::getInstance().resetForTests();
    }
}

static void testReturnEdges() {
    SECTION("returns: a total loss, the 30-day limit, Windows line ends");
    // 100, 50 more after 30 days, worthless after 60: no yearly rate explains it for the money.
    const std::string loss = "R;2025-01-01;100;0\nR;2025-01-31;150;50\nR;2025-03-02;0;0";
    CHECK(ReturnMetrics::compute(loss) == "TWR;-1.0000;-1.0000;2;0\nMWR;INSUFFICIENT;60\nPNL;-150.00");
    CHECK(ReturnMetrics::compute("R;2025-01-01;100;0\r\nR;2025-01-31;150;50\r\n\r\nR;2025-03-02;0;0\r\n") == ReturnMetrics::compute(loss));
    CHECK(ReturnMetrics::compute("R;2025-01-01;100;0\nR;2025-01-31;110;0").rfind("TWR;0.1000;", 0) == 0);
    CHECK(ReturnMetrics::compute("R;2025-01-01;100;0\nR;2025-01-30;110;0") == "TWR;INSUFFICIENT;1;0\nMWR;INSUFFICIENT;29\nPNL;10.00");
    // A flow in 30 days exactly: 100 + 100 after 15 days, 210 at the end.
    CHECK(ReturnMetrics::compute("R;2025-01-01;100;0\nR;2025-01-16;200;100\nR;2025-01-31;210;0").find("MWR;INSUFFICIENT") == std::string::npos);
}

void testReturnMetrics() {
    testReturnEdges();
    testReturnsWithNegativeDust();
    testExportTextIsNoFormula();
    SECTION("portfolio-return metric: hand-computed TWR + MWR/IRR fixtures");

    // Two-deposit drift: +10 % price, a 50 EUR deposit mid-way, +10 % on
    // both blocks. Hand: TWR = 1.1 * 1.0 * 1.1 - 1 = 0.21 exactly; the
    // MWR root of 176 - 100x - 50*sqrt(x) = 0 is x = 1.21 exactly (the
    // quadratic in y = sqrt(x): 50y^2 - 25y - 88 = 0), so both metrics
    // agree here by construction.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0\n"
                  "R;2023-02-10;110;0\n"
                  "R;2023-02-20;160;50\n"
                  "R;2023-04-11;176;0")) == "TWR;0.2100;1.0052;3;0\nMWR;0.2100;1.0052;100"));

    // Public-market equivalent: the same series with a benchmark close
    // per day (flat 10, then 12 at the end = +20 %). Hand: 10 units at
    // inception, 5 more with the deposit, 15 x 12 = 180 at the end.
    // BTWR = the benchmark's price return 12/10 - 1 = 0.20, annualized
    // 1.2^(365/100) - 1 = 0.9454; BMWR roots 180 - 100x - 50*sqrt(x) = 0
    // at x = 1.2426 (the later 50 EUR earned the same 20 % in half the time).
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0;10\n"
                  "R;2023-02-10;110;0;10\n"
                  "R;2023-02-20;160;50;10\n"
                  "R;2023-04-11;176;0;12")) ==
           "TWR;0.2100;1.0052;3;0\nMWR;0.2100;1.0052;100\n"
           "BTWR;0.2000;0.9454;3;0\nBMWR;0.2426;1.2098;100"));
    // A missing close ("-") carries the last one; none on the first day
    // = no benchmark lines at all.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0;10\n"
                  "R;2023-02-10;110;0;-\n"
                  "R;2023-02-20;160;50;-\n"
                  "R;2023-04-11;176;0;12")) ==
           "TWR;0.2100;1.0052;3;0\nMWR;0.2100;1.0052;100\n"
           "BTWR;0.2000;0.9454;3;0\nBMWR;0.2426;1.2098;100"));
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0;-\n"
                  "R;2023-04-11;121;0;12")) == "TWR;0.2100;1.0052;1;0\nMWR;INSUFFICIENT;100"));
    // Taking out more than the benchmark position holds: negative, marked.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0;10\n"
                  "R;2023-02-10;50;-60;5\n"
                  "R;2023-04-01;55;0;5"))
                   .find("\nBTWR;INSUFFICIENT;1;1;VALUATION\nBMWR;INSUFFICIENT;90;VALUATION") != std::string::npos));
    // A malformed close drops the line like any other malformed field
    // (the window then starts on the 2nd: 99 days, no benchmark lines).
    const std::string droppedClose = rates(computeReturns(
            "R;2023-01-01;100;100;abc\n"
            "R;2023-01-02;100;0\n"
            "R;2023-04-11;121;0"));
    CHECK(droppedClose.rfind("TWR;0.2100;", 0) == 0);
    CHECK(droppedClose.find("\nMWR;INSUFFICIENT;99") != std::string::npos);
    CHECK(droppedClose.find("BTWR") == std::string::npos);

    // Mid-hold withdrawal: +15 % price, a 15 EUR withdrawal, then a
    // smaller drift. Hand: TWR = 1.15 * 1.0 * (224.0601/215) - 1
    // = 0.1985 (four decimals); the MWR equation 224.0601 - 200x +
    // 15*x^(1/3) = 0 was built to root at x ~= 1.2 (r ~= 0.2), which a
    // withdrawal must pull ABOVE the TWR - the metrics diverge and each
    // pins its own figure.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;200;0\n"
                  "R;2023-01-31;230;0\n"
                  "R;2023-03-02;215;-15\n"
                  "R;2023-04-01;224.0601;0")) == "TWR;0.1985;1.0838;3;0\nMWR;0.2000;1.0947;90"));

    // A large payment into a small pot: the day's gain is over the money
    // that worked in it (100 there + 900 paid in), so a loss of 50 is -5 %,
    // not -50 %. The benchmark's own TWR stays its price return (10 -> 9).
    const std::string paidIn = computeReturns(
            "R;2023-01-01;100;0;10\n"
            "R;2023-01-02;950;900;9\n"
            "R;2023-04-11;950;0;9");
    CHECK(paidIn.rfind("TWR;-0.0500;", 0) == 0);
    CHECK(paidIn.find("\nBTWR;-0.1000;") != std::string::npos);
    CHECK(paidIn.find("\nPNL;-50.00") != std::string::npos);

    // Zero-CF drift: the all-zero flow stream -> the MWR line carries the
    // marker (the IRR carries nothing beyond the TWR), while the TWR
    // degrades to the price return: 54/50 - 1 = 0.08 exactly.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;50;0\n"
                  "R;2023-02-10;60;0\n"
                  "R;2023-04-01;54;0")) == "TWR;0.0800;0.3663;2;0\nMWR;INSUFFICIENT;90"));

    // Single deposit at inception (the deposit rides the inception
    // value; V_0 already values it, so the post-start CF stream is
    // empty): the MWR reduces to x = V_end/V_0 and MUST equal the TWR
    // (121/100 - 1 = 0.21, the convergence the metric must show).
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;100\n"
                  "R;2023-04-11;121;0")) == "TWR;0.2100;1.0052;1;0\nMWR;0.2100;1.0052;100"));

    // Two-year annualization: +20 % per 365 days over exactly 730 days.
    // Hand: absolute = 1.44 - 1 = 0.44, annualized = sqrt(1.44) - 1
    // = 0.20 EXACTLY (the 365-geometric over 730 days is a square
    // root); the all-zero CF stream keeps the MWR marked.
    CHECK((rates(computeReturns(
                  "R;2022-01-01;100;0\n"
                  "R;2023-01-01;120;0\n"
                  "R;2024-01-01;144;0")) == "TWR;0.4400;0.2000;2;0\nMWR;INSUFFICIENT;730"));

    // Valuation guard, negative value: a day valued below zero is the
    // partial-export signal (negative balances) - neither metric is
    // backed, both carry the VALUATION reason; the counts stay honest
    // (one computable period, two skipped).
    CHECK((rates(computeReturns(
                  "R;2023-01-01;-5;0\n"
                  "R;2023-01-11;-2;0\n"
                  "R;2023-01-31;30;37\n"
                  "R;2023-03-22;45;0")) ==
           "TWR;INSUFFICIENT;1;2;VALUATION\nMWR;INSUFFICIENT;80;VALUATION"));

    // Valuation guard, unvalued share: no negative day, but two of the
    // three periods start at V = 0 (> 25 %) - marked the same way.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;0;0\n"
                  "R;2023-01-11;0;0\n"
                  "R;2023-01-21;100;100\n"
                  "R;2023-03-22;110;0")) ==
           "TWR;INSUFFICIENT;1;2;VALUATION\nMWR;INSUFFICIENT;80;VALUATION"));

    // Exactly 25 % unvalued (one of four periods) is still numbered:
    // TWR = 1.1 * 1.1 * 1.0 - 1 = 0.21 over 60 days; with V_0 = 0 the
    // MWR solves 121 = 100 * x^(50/60), x = 1.21^1.2.
    CHECK((rates(computeReturns(
                  "R;2023-01-01;0;0\n"
                  "R;2023-01-11;100;100\n"
                  "R;2023-01-21;110;0\n"
                  "R;2023-02-10;121;0\n"
                  "R;2023-03-02;121;0")) == "TWR;0.2100;2.1887;3;1\nMWR;0.2570;3.0210;60"));

    // Sub-30-day window: neither metric may emit a percentage (no
    // silent, no unqualified figures) - both lines carry the marker,
    // the counts stay honest (two computable periods, 20-day span).
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0\n"
                  "R;2023-01-11;110;10\n"
                  "R;2023-01-21;130;0")) == "TWR;INSUFFICIENT;2;0\nMWR;INSUFFICIENT;20"));

    // Malformed lines (foreign prefix, impossible calendar day 2023-02-
    // 30, a short line, a non-numeric value) are skipped, not fatal: the
    // metric runs over the three valid lines (span 96, TWR = 1.3 - 1
    // = 0.30 exactly).
    CHECK((rates(computeReturns(
                  "R;2023-01-01;100;0\n"
                  "not-a-metrics-line\n"
                  "R;2023-02-30;105;0\n"
                  "R;2023-01-05\n"
                  "R;2023-01-06;abc;0\n"
                  "R;2023-01-07;110;10\n"
                  "R;2023-04-07;143;0")) == "TWR;0.3000;1.7116;2;0\nMWR;0.3019;1.7270;96"));

    // Empty input has no honest number: the result is empty (the caller
    // shows its own not-ready state), not a marker pair.
    CHECK(computeReturns("").empty());

    // One line is a zero-day window: the metrics are INSUFFICIENT with
    // the honest zero counts (no period, no span).
    CHECK((rates(computeReturns("R;2023-01-01;100;0")) ==
            "TWR;INSUFFICIENT;0;0\nMWR;INSUFFICIENT;0"));

    SECTION("portfolio-return metric: a late deposit with an ordinary gain still has an IRR");
    // 25 flat for 1800 days, then 5000 in, +40 % by day 2000. At 66.93 % a year
    // the 25 grow to 415 over 2000 days and the 5000 to 6621: 7035.
    {
        const std::string late = computeReturns("R;2018-01-01;25;0\nR;2022-12-06;5025;5000\nR;2023-06-24;7035;0");
        const auto lines = TextUtil::splitRaw(late, '\n');
        CHECK(lines.size() > 1 && lines[1].rfind("MWR;INSUFFICIENT", 0) != 0);
        const auto mwr = TextUtil::splitRaw(lines[1], ';');
        CHECK(mwr.size() == 4);
        if (mwr.size() == 4) CHECK_NEAR(std::stod(mwr[2]), 0.6693, 0.0005);
    }

    SECTION("portfolio-return metric: the days after everything was sold are no missing prices");
    {
        std::string sold = "R;2023-01-01;100;100\nR;2023-07-01;150;0\nR;2023-10-28;0;-150";
        const std::string atSale = rates(computeReturns(sold));
        CHECK(atSale.rfind("TWR;0.5000;", 0) == 0);
        for (int d = 1; d <= 28; ++d) {
            char day[40];
            std::snprintf(day, sizeof day, "\nR;2024-02-%02d;0;0", d);
            sold += day;
        }
        CHECK(rates(computeReturns(sold)) == atSale);
        // Bought again: the empty days in between are no gap either.
        const std::string again = rates(computeReturns(sold + "\nR;2024-03-01;200;200\nR;2024-05-01;220;0"));
        CHECK(again.rfind("TWR;0.6500;", 0) == 0);
    }

    SECTION("portfolio-return metric: everything sold on a day that paid in as much is a loss, no total one");
    {
        // 500 held, 1000 bought and all of it sold for 990: 510 of 1500 are gone.
        std::string sold = "R;2023-01-01;400;400\nR;2023-07-01;500;0\nR;2023-10-28;0;10;C1000";
        const std::string atSale = rates(computeReturns(sold));
        CHECK(atSale.rfind("TWR;-0.1750;", 0) == 0);
        for (int d = 1; d <= 28; ++d) {
            char day[40];
            std::snprintf(day, sizeof day, "\nR;2024-02-%02d;0;0;C0", d);
            sold += day;
        }
        CHECK(rates(computeReturns(sold)) == atSale);
        // Bought again above the close: the spread counts, the empty days do not.
        CHECK(rates(computeReturns(sold + "\nR;2024-03-01;180;200\nR;2024-05-01;180;0")).rfind("TWR;-0.2575;", 0) == 0);
    }

    SECTION("portfolio-return metric: a window that opens with nothing held starts at the money paid");
    {
        const std::string r = computeReturns("R;2022-12-31;0;0;-;C0\nR;2023-01-01;970;1000\nR;2023-12-31;1000;0");
        CHECK(r.rfind("TWR;0.0000;", 0) == 0);
        CHECK(r.find("\nMWR;0.0000;") != std::string::npos);
        CHECK(r.find("\nPNL;0.00") != std::string::npos);
        // A payout after the last sale still counts for the money.
        CHECK(computeReturns("R;2022-12-31;0;0;C0\nR;2023-01-01;100;100\nR;2023-06-01;0;-100;C0\nR;2023-07-01;0;-5;C0")
                      .find("\nPNL;5.00") != std::string::npos);
    }

    SECTION("portfolio-return metric: the window's profit in EUR (PNL)");
    // Two-deposit drift: 176 - 100 - 50 = 26 EUR earned.
    CHECK(computeReturns("R;2023-01-01;100;0\nR;2023-02-10;110;0\nR;2023-02-20;160;50\nR;2023-04-11;176;0")
                  .find("\nPNL;26.00") != std::string::npos);
    // Withdrawal: 224.0601 - 200 + 15 = 39.06; a short window still has one.
    CHECK(computeReturns("R;2023-01-01;200;0\nR;2023-01-31;230;0\nR;2023-03-02;215;-15\nR;2023-04-01;224.0601;0")
                  .find("\nPNL;39.06") != std::string::npos);
    CHECK(computeReturns("R;2023-01-01;100;0\nR;2023-01-05;90;0").find("\nPNL;-10.00") != std::string::npos);
    // The PNL sits between the portfolio's and the benchmark's lines.
    CHECK(computeReturns("R;2023-01-01;100;0;10\nR;2023-04-11;121;0;12")
                  .find("MWR;INSUFFICIENT;100\nPNL;21.00\nBTWR;") != std::string::npos);
}

void testUtf16Boundary() {
    SECTION("JNI boundary: UTF-8 <-> UTF-16 keeps 4-byte characters intact");

    // Plain ASCII, a 2-byte and a 3-byte character.
    CHECK(utf16ToUtf8(utf8ToUtf16("Depot")) == "Depot");
    CHECK(utf8ToUtf16("\xC3\xA4") == std::u16string(u"ä"));
    CHECK(utf16ToUtf8(utf8ToUtf16("\xE2\x82\xAC 5")) == "\xE2\x82\xAC 5");

    // U+1F680 (rocket): one 4-byte UTF-8 sequence = one surrogate pair.
    const std::string rocket = "\xF0\x9F\x9A\x80";
    const std::u16string pair = utf8ToUtf16(rocket);
    CHECK(pair.size() == 2);
    CHECK(pair[0] == 0xD83D && pair[1] == 0xDE80);
    CHECK(utf16ToUtf8(pair) == rocket);

    // A label as the app sends it: emoji next to the sheet escape rule.
    const std::string label = "L;id-1;Car \xF0\x9F\x9A\x97;;loan;1000;0;2024-01-01;2025-01-01;10";
    CHECK(utf16ToUtf8(utf8ToUtf16(label)) == label);

    // Modified UTF-8 left in older saves (the surrogates as two 3-byte
    // sequences) decodes to the same pair, so it re-encodes as standard.
    const std::string cesu = "\xED\xA0\xBD\xED\xBA\x80";
    CHECK(utf8ToUtf16(cesu) == pair);
    CHECK(utf16ToUtf8(utf8ToUtf16(cesu)) == rocket);

    // Modified UTF-8 NUL, malformed bytes and lone surrogates degrade
    // without throwing.
    CHECK(utf8ToUtf16(std::string("\xC0\x80", 2)) == std::u16string(1, u'\0'));
    CHECK(utf8ToUtf16("a\xFFz") == std::u16string(u"a�z"));
    CHECK(utf8ToUtf16("\xF0\x9F") == std::u16string(u"��"));
    const char16_t lone[] = {u'x', 0xD83D, u'y'};
    CHECK(utf16ToUtf8(lone, 3) == "x\xEF\xBF\xBDy");
    CHECK(utf8ToUtf16("").empty());
}

void testDetectMode() {
    SECTION("detectMode: the file content picks the parse mode");
    CHECK(detectMode(loadFixture("blockpit_export.csv")) == Mode::BlockPit);
    CHECK(detectMode(loadFixture("kraken_trades.csv")) == Mode::Kraken);
    CHECK(detectMode(loadFixture("curve_card.csv")) == Mode::CurveCard);
    // The shared Crypto.com header: the first data line decides.
    CHECK(detectMode(loadFixture("cdc_crypto.csv")) == Mode::CDC);
    CHECK(detectMode(loadFixture("cdc_card.csv")) == Mode::Card);

    // BOM + CRLF on the header, blank lines before the first row.
    const std::string bom = "\xEF\xBB\xBF";
    CHECK(detectMode({bom + CDC_HEADER + "\r", "", "  ",
                      "2023-05-10 08:00:00,Card purchase,EUR,-5,,,EUR,-5,-5.4,0,"}) == Mode::Card);
    CHECK(detectMode({CDC_HEADER,
                      cdcLine("2023-05-10 08:00:00", "BTC", "2.5", "100", "crypto_purchase")}) == Mode::CDC);
    // A quoted comma in the description is one field: the kind stays the
    // tenth column.
    CHECK(detectMode({CDC_HEADER,
                      "2023-04-01 12:34:56,\"Buy, then sell\",EUR,-5,,,EUR,-5,-5.4,0,"}) == Mode::Card);
    // A header detection accepts (an extra trailing column) is also stripped
    // by the parser, not read as the first failed line.
    {
        const std::vector<std::string> lines = {std::string(CDC_HEADER) + ",Note",
                                                cdcLine("2023-05-10 08:00:00", "BTC", "2.5", "100", "crypto_purchase")};
        CHECK(detectMode(lines) == Mode::CDC);
        TransactionParser parser(lines);
        parser.parseFromCsv(Mode::CDC);
        CHECK(parser.getTransactions().size() == 1);
        CHECK(parser.getFailedLines() == 0);
    }
    // A card export with an extra trailing column: the kind is the parser's column, not the second-to-last.
    CHECK(detectMode({std::string(CDC_HEADER) + ",Note",
                      "2023-04-01 12:34:56,\"Buy, then sell\",EUR,-5,,,EUR,-5,-5.4,0,,memo"}) == Mode::Card);
    // Header only: the crypto default.
    CHECK(detectMode({CDC_HEADER}) == Mode::CDC);
    // Undecided: empty, blank, unknown header.
    CHECK(detectMode({}) == -1);
    CHECK(detectMode({"   "}) == -1);
    CHECK(detectMode({"a,b,c", "1,2,3"}) == -1);
}

static SpendRow spendRow(const std::string &merchant, int y, int m, int d, double eur) {
    SpendRow r;
    r.merchant = merchant;
    r.key = Spending::merchantKey(merchant);
    r.year = y;
    r.month = m;
    r.epochDay = DateUtil::epochDay(y, m, d);
    r.eur = eur;
    return r;
}

void testCurveAmbiguousHeader() {
    SECTION("curve: a header naming one role twice is not read as Curve");
    BaseTransaction::CurveColumns c;
    CHECK(BaseTransaction::CurveColumns::fromHeader(
            "Date (YYYY-MM-DD as UTC),Merchant,Txn Amount (Funding Card),Txn Currency (Funding Card),Type", c));
    CHECK(!BaseTransaction::CurveColumns::fromHeader(
            "Date (YYYY-MM-DD as UTC),Merchant,Txn Amount (Funding Card),Txn Currency (Funding Card),Type,"
            "Date of export", c));
}

void testCurveTwelveColumns() {
    DataHolder::getInstance().resetForTests();
    SECTION("curve: the current export layout (Export Format .. Fees, header mapped by name)");
    // The header exactly as a 2026 Curve export carries it (14 columns).
    const std::vector<std::string> data = {
            "Export Format,Date (YYYY-MM-DD as UTC),Time (HH:MM:SS as UTC),Merchant,"
            "Txn Amount (Funding Card),Txn Currency (Funding Card),Txn Amount (Foreign Spend),"
            "Txn Currency (Foreign Spend),Card Name,Card Last 4 Digits,Type,Category,Notes,Fees",
            // Notes and Fees empty: both trailing fields are dropped by the split.
            "v2,2026-04-01,09:30:00,BILLA,42.50,EUR,42.50,EUR,Curve Blue,1111,Approved,Groceries,,",
            "v2,2026-04-02,18:05,Ristorante,125.00,EUR,118.00,USD,Curve Blue,1111,Approved,Eating Out,Dinner,0.00",
            "v2,2026-04-03,10:00:00,Shop,10.00,EUR,10.00,EUR,Curve Blue,1111,Declined,Shopping,,",
            // A German export names the statuses in German.
            "v2,2026-04-03,11:00:00,Shop,7.00,EUR,7.00,EUR,Curve Blue,1111,Abgelehnte Zahlung,Shopping,,",
            "v2,2026-04-03,12:00:00,Shop,8.00,EUR,8.00,EUR,Curve Blue,1111,Erstattet,Shopping,,",
            // Too short for its trailing commas: a broken row.
            "v2,2026-04-04,10:00:00,Shop,10.00,EUR",
    };
    CHECK(TransactionParser::detectMode(data) == static_cast<int>(Mode::CurveCard));
    TransactionParser parser(data);
    parser.parseFromCsv(Mode::CurveCard);
    CHECK(parser.getFailedLines() == 1);
    CHECK(parser.getTransactions().size() == 5);
    const TransactionData second = parser.getTransactions()[1].getTransactionData();
    CHECK(second.description == "Ristorante");
    CHECK(second.transactionDate.tm_hour == 18 && second.transactionDate.tm_min == 5);
    CHECK(second.notes == "Eating Out: Dinner");
    CHECK(parser.getTransactions()[2].isExcludedFromTotals());
    CHECK(parser.getTransactions()[3].isExcludedFromTotals());
    CHECK(parser.getTransactions()[4].isExcludedFromTotals());
    CHECK(!parser.getTransactions()[0].isExcludedFromTotals());
    CHECK(initWithData(data, static_cast<int>(Mode::CurveCard), "tests.log", 0));
    CHECK((coreQuery("SPEND;2026-04") == std::vector<std::string>{"CAT;GROCERIES;42.5;1", "CAT;DINING;125;1"}));
}

static void testMerchantRules() {
    SECTION("spending: a shop's name inside another word is not that shop");
    const auto categoryFor = [](const std::string &name) {
        return std::string(spendCategoryToken(Spending::categoryOf(spendRow(name, 2025, 1, 2, 10), {})));
    };
    CHECK(categoryFor("Craft Brewery") != "GROCERIES");
    CHECK(categoryFor("Ristorante Garibaldi") == "DINING");
    CHECK(categoryFor("Billabong") != "GROCERIES");
    CHECK(categoryFor("Verkehrsverbund Ost-Region") == "TRANSPORT");
    CHECK(categoryFor("Stromboli") == "DINING");
    CHECK(categoryFor("Zaragoza") != "SHOPPING");
    CHECK(categoryFor("REWE Markt") == "GROCERIES" && categoryFor("ALDI SÜD") == "GROCERIES");
    CHECK(categoryFor("BILLA PLUS 1234") == "GROCERIES" && categoryFor("Verbund AG") == "UTILITIES");
    CHECK(categoryFor("Stromrechnung") == "UTILITIES" && categoryFor("ZARA Wien") == "SHOPPING");

    SECTION("spending: the words of an Austrian bank statement");
    for (const char *text: {"TABAK TRAFIK MUSTER", "TRAFIK-LOTTO-TOTO HAUP", "TABAKFACHGESCHAFT MUS", "ALTERNATE GmbH", "WISH.COM"})
        CHECK(categoryFor(text) == "SHOPPING");
    CHECK(categoryFor("ORF-Beitrags Service GmbH") == "TAXES");
    for (const char *text: {"FLIX BERLIN DEU", "SHOP.ASFINAG.AT", "MUSTER BIODIESEL", "Klimaticket 2024"})
        CHECK(categoryFor(text) == "TRANSPORT");
    CHECK(categoryFor("NETFLIX.COM") == "SUBSCRIPTIONS" && categoryFor("SURFSHARK.COM") == "SUBSCRIPTIONS");
    CHECK(categoryFor("DELIVERY HERO PAYMENTS") == "DINING" && categoryFor("RAMEN HAUS") == "DINING");
    CHECK(categoryFor("OPTIK MUSTER") == "HEALTH" && categoryFor("ALBERT HEIJN") == "GROCERIES");
    CHECK(categoryFor("MADAME TUSSAUDS") == "ENTERTAINMENT");

    SECTION("spending: an order code after an underscore does not split a merchant");
    for (const char *text: {"EXAMPLE FOODS GMBH_ABCD", "EXAMPLE FOODS GMBH_", "EXAMPLE FOODS GmbH"}) {
        CHECK(Spending::merchantKey(text) == "example foods");
        CHECK(Spending::merchantKey(Spending::displayMerchant(text)) == "example foods");
    }
    CHECK(Spending::merchantKey("EXAMPLE_AT_ABC1-234D") == "example_at");
    CHECK(Spending::merchantKey("EXAMPLE_AT_XYZ9-87") == "example_at");
    CHECK(Spending::merchantKey("Example Bank AB (publ)") == Spending::merchantKey("Example Bank AB"));

    SECTION("spending: a merchant's shown name leads back to its rows");
    for (const char *text: {"SP*ALLBIRDS", "CRV*SP*ALLBIRDS", "SQ *SP Allbirds", "SP ALLBIRDS", "SP *ALLBIRDS", "Refund: SP*ALLBIRDS"}) {
        CHECK(Spending::merchantKey(text) == "allbirds");
        CHECK(Spending::merchantKey(Spending::displayMerchant(text)) == "allbirds");
    }

    SECTION("spending: a merchant stands under the category most of its money went to");
    SpendRow food = spendRow("Erika Muster", 2025, 1, 3, 45), rent = spendRow("Erika Muster", 2025, 1, 5, 700);
    food.keywordText = "Restaurant";
    rent.keywordText = "Miete";
    const auto list = Spending::merchants({food, rent}, {}, 2025, 1);
    CHECK(list.size() == 1 && list.front() == "MER;Erika Muster;HOUSING;745;2;0");

    SECTION("spending: a merchant without a readable text finds its rows by the text shown");
    const auto dash = Spending::merchants({spendRow(";", 2025, 1, 3, 5)}, {}, 0, 0);
    CHECK(dash.size() == 1 && dash.front() == "MER;-;OTHER;5;1;0");
    CHECK(Spending::merchantRows({spendRow(";", 2025, 1, 3, 5)}, "-").size() == 1);

    SECTION("spending: a payment on the month's last day goes back to the 31st");
    std::vector<SpendRow> ends;
    for (const auto &[y, m, d]: std::vector<std::array<int, 3>>{{2026, 10, 31}, {2026, 11, 30}, {2026, 12, 31}, {2027, 1, 31}, {2027, 2, 28}})
        ends.push_back(spendRow("Hosting", y, m, d, 9));
    const auto rec = Spending::recurring(ends, {}, DateUtil::epochDay(2027, 3, 2));
    CHECK(rec.size() == 1 && rec.front().find(";2027-02-28;2027-03-31;") != std::string::npos);

    SECTION("spending: a yearly payment is due a year later and weighs a twelfth in the order");
    std::vector<SpendRow> due{spendRow("Insurance", 2024, 2, 29, 120), spendRow("Insurance", 2025, 2, 28, 120),
                              spendRow("Paper", 2025, 10, 31, 9), spendRow("Paper", 2025, 11, 30, 9), spendRow("Paper", 2025, 12, 31, 9),
                              spendRow("Milk", 2025, 12, 10, 3), spendRow("Milk", 2025, 12, 17, 3), spendRow("Milk", 2025, 12, 24, 3)};
    const auto order = Spending::recurring(due, {}, DateUtil::epochDay(2026, 1, 1));
    // 3 a week = 13 a month, 120 a year = 10, 9 a month.
    CHECK(order.size() == 3);
    if (order.size() == 3) {
        CHECK(order[0].rfind("REC;Milk;", 0) == 0 && order[0].find(";WEEKLY;2025-12-24;2025-12-31;3;7;0") != std::string::npos);
        CHECK(order[1].rfind("REC;Insurance;", 0) == 0 && order[1].find(";120;YEARLY;2025-02-28;2026-02-28;2;365;0") != std::string::npos);
        CHECK(order[2].rfind("REC;Paper;", 0) == 0 && order[2].find(";9;MONTHLY;2025-12-31;2026-01-31;3;30;0") != std::string::npos);
    }
    // Every 45 days for 15 = 10.15 a month: between the weekly and the yearly one.
    for (const auto &[y, m, d]: std::vector<std::array<int, 3>>{{2025, 8, 1}, {2025, 9, 15}, {2025, 10, 30}, {2025, 12, 14}}) due.push_back(spendRow("Coffee", y, m, d, 15));
    const auto more = Spending::recurring(due, {}, DateUtil::epochDay(2026, 1, 1));
    CHECK(more.size() == 4 && more[1].rfind("REC;Coffee;", 0) == 0 && more[1].find(";15;DAYS;2025-12-14;2026-01-28;4;45;0") != std::string::npos);

    SECTION("spending: visits that random days explain as well are no rhythm");
    const auto visits = [](const std::vector<int> &gaps) {
        long long at = DateUtil::epochDay(2025, 1, 10);
        std::vector<SpendRow> rows;
        const auto pay = [&] {
            int y, m, d;
            DateUtil::civilFromEpochDay(at, y, m, d);
            rows.push_back(spendRow("Tabak", y, m, d, 6));
        };
        pay();
        for (int gap: gaps) {
            at += gap;
            pay();
        }
        return Spending::recurring(rows, {}, at).size();
    };
    CHECK(visits({17, 15}) == 0);
    CHECK(visits({18, 18, 30}) == 0);
    CHECK(visits({38, 60, 38, 36}) == 0);
    CHECK(visits({63, 56, 70}) == 1);                  // a fee every two months, from the 4th payment on
    CHECK(visits({91, 91, 94, 92, 90}) == 1);
    CHECK(visits({45, 45, 90, 45, 45, 44, 46}) == 1);  // one skipped payment in a long run
    // Back after a pause: exempt with six payments before it, not with five.
    CHECK(visits({42, 42, 42, 43, 42, 300, 42, 84, 42}) == 1);
    CHECK(visits({42, 42, 42, 43, 300, 42, 84, 42}) == 0);
    CHECK(visits({31, 28}) == 1 && visits({7, 7}) == 1 && visits({365}) == 1);

    SECTION("spending: a card top-up, a zero and a row without a date are no spending");
    {
        TransactionStruct t;
        t.transactionDate = TimestampConverter::stringToTm("2025-05-05 10:00:00");
        t.currencyType = "EUR";
        t.description = "Top up";
        t.amount = t.nativeAmount = -50;
        t.source = RowSourceTag::kCard;
        const auto rowsOf = [](TransactionStruct x) {
            BaseTransaction tx;
            tx.fromTransactionStruct(x);
            return Spending::rowsFrom({tx}, false).size();
        };
        CHECK(rowsOf(t) == 1);
        TransactionStruct topUp = t, zero = t, undated = t, credit = t;
        topUp.transactionTypeString = "EUR -> EUR";
        zero.amount = zero.nativeAmount = 0;
        undated.transactionDate = std::tm{};
        credit.amount = credit.nativeAmount = 50;
        CHECK(rowsOf(topUp) == 0 && rowsOf(zero) == 0 && rowsOf(undated) == 0 && rowsOf(credit) == 0);
    }
    int y = 0, m = 0;
    CHECK(Spending::parseMonth("2025-07", y, m) && y == 2025 && m == 7);
    for (const char *bad: {"2025-7", "2025/07", "2o25-07", "2025-13", "2025-00", ""}) CHECK(!Spending::parseMonth(bad, y, m));

    SECTION("spending: a merge names the merchant that joined, never the group itself");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "EUR", "-5", "-5", "", "yfood.eu berlin"),
                        cdcLine("2024-02-01 10:00:00", "EUR", "-5", "-5", "", "yfood shake")}, static_cast<int>(Mode::Card), "tests.log", 0));
    CHECK(sheetSet("MA;m1;yfood shake;yfood.eu berlin"));
    const auto merges = coreQuery("MERGES");
    CHECK(merges.size() == 1 && merges.front() == "MRG;m1;yfood.eu berlin;yfood shake");
    DataHolder::getInstance().resetForTests();
}

void testSpending() {
    testMerchantRules();
    DataHolder::getInstance().resetForTests();
    SECTION("spending: merchant keys and the category table");
    CHECK(Spending::merchantKey("  Crv*SPOTIFY   AB ") == "spotify");
    // Curve only routes a payment: the shop behind it is the merchant, however Curve is spelled.
    for (const char *raw: {"Curve*Spotify AB", "CURVE *Spotify", "CRV* Spotify", "CRV *Spotify", "Crv Spotify", "Curve Spotify",
                           "Curve - Spotify", "Curve: Spotify", "CURVE/Spotify", "Curve*CRV*Spotify", "Refund: Curve*Spotify"}) {
        CHECK(Spending::merchantKey(raw) == "spotify");
        CHECK(Spending::displayMerchant(raw).rfind("Spotify", 0) == 0);
    }
    // A payment to Curve itself stays Curve; a word that only starts like it is another shop.
    for (const char *raw: {"Curve", "CURVE UK LIMITED", "Curve Europe UAB", "Curve Subscription", "Curve Metal", "Curve Top Up"})
        CHECK(Spending::merchantKey(raw).rfind("curve", 0) == 0);
    CHECK(Spending::merchantKey("Curves Fitness") == "curves fitness");
    // One vendor, one key: web suffixes and trailing legal forms / channel words go.
    CHECK(Spending::merchantKey("yfood labs gmbh") == "yfood");
    CHECK(Spending::merchantKey("YFOOD.EU") == "yfood");
    CHECK(Spending::merchantKey("www.Zalando.de") == "zalando");
    // Upper-case umlauts are the same merchant and match the keywords.
    CHECK(Spending::merchantKey("M\u00DCLLER") == Spending::merchantKey("M\u00FCller"));
    CHECK(Spending::categorize("\u00D6BB", "") == Spending::categorize("\u00F6bb", ""));
    CHECK(Spending::categorize("\u00D6BB Ticketshop", "") == SpendCategory::Transport);
    CHECK(Spending::merchantKey("CAF\u00C9 CENTRAL") == "caf\u00E9 central");
    CHECK(Spending::merchantKey("3 \u00D7 4") == "3 \u00D7 4");
    CHECK(Spending::merchantKey("Example Foods GmbH & Co KG") == "example foods");
    CHECK(Spending::merchantKey("Acme Online Shop") == "acme");
    CHECK(Spending::merchantKey("PAYPAL *NETFLIX.COM 1111111") == "paypal netflix");
    // One word always stays; a short name keeps its suffix.
    CHECK(Spending::merchantKey("Shop") == "shop");
    CHECK(Spending::merchantKey("Store GmbH") == "store");
    CHECK(Spending::merchantKey("x.com") == "x.com");
    CHECK(Spending::merchantKey("Bar Rosso") == "bar rosso");
    // The keywords still read the full text: a domain-named subscription stays one.
    CHECK(Spending::categorize("APPLE.COM/BILL", "") == SpendCategory::Subscriptions);
    CHECK(Spending::categorize("Booking.com Hotel", "") == SpendCategory::Travel);
    CHECK(Spending::merchantKey("Refund: Billa 12") == "billa 12");
    // Per-payment references do not split a merchant.
    CHECK(Spending::merchantKey("PAYPAL *NETFLIX 1111111111") == "paypal netflix");
    CHECK(Spending::merchantKey("AMZN Mktp DE*A1B2C3D4") == "amzn mktp de");
    CHECK(Spending::merchantKey("BILLA DANKT #1234") == "billa dankt");
    CHECK(Spending::merchantKey("A1 Telekom") == "a1 telekom");
    CHECK(Spending::merchantKey("123456") == "123456");   // nothing left: the text stays
    CHECK(Spending::displayMerchant("Crv*PAYPAL *Spotify AB 1111111111") == "PAYPAL Spotify AB");
    // Card-text shapes with synthetic ids: reference suffixes, order ids, prefixes.
    CHECK(Spending::displayMerchant("Spotify P4X7Q1Z8") == "Spotify");
    CHECK(Spending::displayMerchant("Interspar dankt 1234567") == "Interspar dankt");
    CHECK(Spending::displayMerchant("Ebay O*1-1234567-8") == "Ebay O");
    CHECK(Spending::displayMerchant("Example Foods At Example_foods_") == "Example Foods At Example_foods_");
    // An override is written with the shown label: it must key like the raw text.
    for (const char *raw: {"Crv*PAYPAL *Spotify AB 1111111111", "Spotify P4X7Q1Z8", "Interspar dankt 1234567",
                           "Ebay O*1-1234567-8", "CRV*AMZN Mktp DE*A1B2C3D4", "PAYPAL *NETFLIX 1111111111",
                           "BILLA #1234", "crv*billa 0815 wien"})
        CHECK(Spending::merchantKey(Spending::displayMerchant(raw)) == Spending::merchantKey(raw));
    CHECK(Spending::displayMerchant("Sp Sample Foods Gmbh") == "Sample Foods Gmbh");
    CHECK(Spending::merchantKey("Spotify P4X7Q1Z8") == Spending::merchantKey("Spotify P9K2M5R3"));
    CHECK(Spending::categorize("Sp Fitnessland", "") == SpendCategory::Health);
    CHECK(Spending::categorize("Interspar dankt 1234567", "") == SpendCategory::Groceries);
    CHECK(Spending::categorize("Crv*SPOTIFY AB", "") == SpendCategory::Subscriptions);
    CHECK(Spending::categorize("BP Tankstelle Wien", "") == SpendCategory::Transport);
    CHECK(Spending::categorize("BPOST shop", "") == SpendCategory::Shopping);   // "bp" is a whole word only
    CHECK(Spending::categorize("Amazon Prime*AB12", "") == SpendCategory::Subscriptions);
    CHECK(Spending::categorize("AMAZON MKTP DE", "") == SpendCategory::Shopping);
    CHECK(Spending::categorize("BILLA DANKT 1234", "") == SpendCategory::Groceries);
    CHECK(Spending::categorize("Random Holding LLC", "") == SpendCategory::Other);
    // The bank statement's costs: their words win over a shop name in them;
    // a credit-card statement is no loan.
    CHECK(Spending::categorize("Merkur Versicherung AG", "") == SpendCategory::Insurance);
    CHECK(Spending::categorize("SVS Sozialversicherung", "") == SpendCategory::Taxes);
    CHECK(Spending::categorize("Kreditkartenabrechnung 03/2025", "") == SpendCategory::Other);
    CHECK(Spending::categorize("Wohnbau GmbH Betriebskosten", "") == SpendCategory::Housing);
    // Words that are also parts of common names match whole words only.
    CHECK(Spending::categorize("SPAR DANKT 1234", "") == SpendCategory::Groceries);
    CHECK(Spending::categorize("EUROSPAR Wien", "") == SpendCategory::Groceries);
    CHECK(Spending::categorize("Erste Bank und Sparkasse", "") == SpendCategory::Other);
    CHECK(Spending::categorize("Autohaus Huber", "") == SpendCategory::Other);
    CHECK(Spending::categorize("UBER *TRIP", "") == SpendCategory::Transport);
    CHECK(Spending::categorize("Tierarzt Dr. Maier", "") == SpendCategory::Health);
    CHECK(Spending::categorize("TIER Mobility", "") == SpendCategory::Transport);
    CHECK(Spending::categorize("Ristorante Milano", "Travel") == SpendCategory::Travel);   // the export wins
    SpendCategory parsed;
    CHECK(spendCategoryFromToken("DINING", parsed) && parsed == SpendCategory::Dining);
    CHECK(!spendCategoryFromToken("dining", parsed));
    int y, m, d;
    DateUtil::civilFromEpochDay(DateUtil::epochDay(2024, 2, 29), y, m, d);
    CHECK(y == 2024 && m == 2 && d == 29);
    CHECK(DateUtil::epochDay(1970, 1, 1) == 0);

    SECTION("spending: per category from the card fixtures (both sign conventions)");
    CHECK(initWithData(loadFixture("curve_card.csv"), static_cast<int>(Mode::CurveCard), "tests.log", 0));
    // REFUNDED / Declined rows are excluded; Curve books payments positive,
    // in the funding EUR (the 118 USD lunch cost 125 EUR).
    CHECK((coreQuery("SPEND;2026-03") == std::vector<std::string>{
            "CAT;GROCERIES;57.75;2", "CAT;DINING;25;1", "CAT;SHOPPING;1234.56;1", "CAT;TRAVEL;125;1"}));
    CHECK((coreQuery("MONTHS") == std::vector<std::string>{"2026-03"}));
    CHECK(coreQuery("SPEND;2026-13").empty());
    CHECK(coreQuery("NOPE").empty());
    CHECK(coreQuery("CATEGORIES").size() == 15);

    CHECK(initWithData(loadFixture("cdc_card.csv"), static_cast<int>(Mode::Card), "tests.log", 0));
    CHECK((coreQuery("SPEND;2024-04") == std::vector<std::string>{
            "CAT;GROCERIES;52;2", "CAT;DINING;15;1", "CAT;SUBSCRIPTIONS;5;1"}));

    SECTION("spending: a merchant override re-files every view");
    CHECK(sheetSet("CM;o1;Cafeteria;GROCERIES"));
    CHECK((coreQuery("SPEND;2024-04") == std::vector<std::string>{
            "CAT;GROCERIES;67;3", "CAT;SUBSCRIPTIONS;5;1"}));
    const auto merchantsApril = coreQuery("MERCHANTS;2024-04");
    CHECK(merchantsApril.size() == 4);
    CHECK(merchantsApril[0] == "MER;Groceries;GROCERIES;42;1;0");
    CHECK(std::find(merchantsApril.begin(), merchantsApril.end(),
                    "MER;Cafeteria;GROCERIES;15;1;1") != merchantsApril.end());
    // A second override for the same merchant replaces the first.
    CHECK(sheetSet("CM;o2;CAFETERIA;HEALTH"));
    CHECK(sheetList("CM").size() == 1);
    CHECK(!sheetSet("CM;o3;Cafeteria;FOOD"));
    CHECK(sheetDelete("CMo2"));
    CHECK(coreQuery("SPEND;2024-04")[1] == "CAT;DINING;15;1");

    SECTION("spending: a merchant merge groups two spellings under the newer one");
    // Supermarket (04-01) joins Groceries (04-04): one merchant, the newer text.
    CHECK(sheetSet("MA;a1;Supermarket;Groceries"));
    const auto merged = coreQuery("MERCHANTS;2024-04");
    CHECK(merged.size() == 3);
    CHECK(!merged.empty() && merged[0] == "MER;Groceries;GROCERIES;52;2;0");
    // The latest override on any name of the group wins.
    CHECK(sheetSet("CM;o5;Groceries;SHOPPING"));
    CHECK(sheetSet("CM;o6;Supermarket;DINING"));
    CHECK(coreQuery("MERCHANTS;2024-04")[0] == "MER;Groceries;DINING;52;2;1");
    CHECK(sheetDelete("CMo5") && sheetDelete("CMo6"));
    // Merges chain into one group: Cafeteria + Supermarket joins Groceries too.
    CHECK(sheetSet("MA;a2;Cafeteria;Supermarket"));
    CHECK(coreQuery("MERCHANTS;2024-04")[0] == "MER;Groceries;GROCERIES;67;3;0");
    CHECK((coreQuery("SPEND;2024-04") == std::vector<std::string>{
            "CAT;GROCERIES;67;3", "CAT;SUBSCRIPTIONS;5;1"}));
    // A merged merchant's own override applies to the group.
    CHECK(sheetSet("CM;o4;Cafeteria;HEALTH"));
    CHECK(coreQuery("MERCHANTS;2024-04")[0] == "MER;Groceries;HEALTH;67;3;1");
    CHECK(sheetDelete("CMo4"));
    // Refused: two names already in one group, a merge into its own key, a bad shape.
    CHECK(!sheetSet("MA;a3;Groceries;Cafeteria"));
    CHECK(!sheetSet("MA;a4;Groceries;GROCERIES"));
    CHECK(!sheetSet("MA;a5;Groceries"));
    CHECK(sheetList("MA").size() == 2);
    // Undoing a merge splits its group again.
    CHECK(sheetDelete("MAa2"));
    CHECK(sheetSet("MA;a6;CAFETERIA;Streaming"));
    CHECK((sheetList("MA") == std::vector<std::string>{"MA;a1;Supermarket;Groceries", "MA;a6;CAFETERIA;Streaming"}));
    CHECK(coreQuery("MERCHANTS;2024-04")[0] == "MER;Groceries;GROCERIES;52;2;0");
    // Each merge names its group as the merchant list shows it.
    CHECK((coreQuery("MERGES") == std::vector<std::string>{"MRG;a1;Supermarket;Groceries",
                                                          "MRG;a6;CAFETERIA;Streaming"}));
    // The merges survive a save + load.
    {
        BalanceSheet a;
        CHECK(a.setLine("MA;x1;Supermarket;Groceries"));
        CHECK(a.setLine("MA;x2;Cafeteria;Supermarket"));
        BalanceSheet b;
        CHECK(b.parse(a.serialize(SheetSerde::todayWallClock())) == 0);
        const std::tm asOf = SheetSerde::todayWallClock();
        CHECK(b.listLines("MA", asOf) == a.listLines("MA", asOf));
        CHECK((b.aliasMap() == std::map<std::string, std::string>{{"groceries", "cafeteria"},
                                                                   {"supermarket", "cafeteria"}}));
        // A hand-edited duplicate link loads and changes nothing.
        BalanceSheet c;
        CHECK(c.parse("MA;y1;Alpha;Beta\nMA;y2;Beta;Alpha") == 0);
        CHECK((c.aliasMap() == std::map<std::string, std::string>{{"beta", "alpha"}}));
        // A merge whose spellings share one key by now loads as no merge, not as an error.
        BalanceSheet d;
        CHECK(d.parse("MA;z1;yfood labs gmbh;yfood.eu") == 0);
        CHECK(d.getMerchantAliases().empty());
    }
    CHECK(sheetDelete("MAa1"));
    CHECK(sheetDelete("MAa6"));
    CHECK(!sheetDelete("MAa6"));
    CHECK(coreQuery("MERCHANTS;2024-04").size() == 4);
    CHECK(coreQuery("MERGES").empty());

    SECTION("spending: recurring payments");
    {
        std::vector<SpendRow> rows;
        for (int month = 1; month <= 5; ++month) rows.push_back(spendRow("NETFLIX.COM", 2026, month, 3, 12.99));
        for (int week = 0; week < 4; ++week) rows.push_back(spendRow("Gym Club", 2026, 5, 1 + 7 * week, 9.90));
        rows.push_back(spendRow("Random Shop", 2026, 1, 5, 20.0));
        rows.push_back(spendRow("Random Shop", 2026, 3, 20, 80.0));
        rows.push_back(spendRow("Random Shop", 2026, 4, 2, 15.0));
        // Monthly with one odd amount among 4 (allowed), and a stale one.
        for (int month = 1; month <= 4; ++month) {
            rows.push_back(spendRow("Strom AG", 2026, month, 10, month == 2 ? 140.0 : 60.0));
        }
        for (int month = 1; month <= 3; ++month) rows.push_back(spendRow("Old Mag", 2025, month, 1, 5.0));
        // A subscription whose text changes per payment: still one merchant.
        rows.push_back(spendRow("PAYPAL *SPOTIFY 1111111", 2026, 3, 15, 10.99));
        rows.push_back(spendRow("PAYPAL *SPOTIFY 2222222", 2026, 4, 15, 10.99));
        rows.push_back(spendRow("PAYPAL *SPOTIFY 3333333", 2026, 5, 15, 10.99));
        const long long today = DateUtil::epochDay(2026, 5, 25);
        const auto rec = Spending::recurring(rows, {}, today);
        // Judged where the data ends: half a year later the same rows still
        // show their subscriptions (the export simply stops in May).
        CHECK(Spending::recurring(rows, {}, DateUtil::epochDay(2026, 11, 30)).size() == 4);

        // A delivery every ~6 weeks with changing baskets (the yfood shape,
        // 11 payments): a DAYS rhythm with a variable amount.
        std::vector<SpendRow> orders;
        long long day = DateUtil::epochDay(2025, 1, 10);
        const int gapsDays[] = {41, 43, 42, 40, 44, 42, 41, 43, 42, 42};
        const double amounts[] = {59.9, 72.5, 59.9, 88.0, 64.2, 59.9, 99.0, 59.9, 92.3, 61.0, 70.4};
        for (int i = 0; i < 11; ++i) {
            int y, m, dd;
            DateUtil::civilFromEpochDay(day, y, m, dd);
            orders.push_back(spendRow("yfood.eu", y, m, dd, amounts[i]));
            if (i < 10) day += gapsDays[i];
        }
        const auto deliveries = Spending::recurring(orders, {}, day + 5);
        CHECK(deliveries.size() == 1);
        CHECK(deliveries.size() == 1 && deliveries[0].find(";DAYS;") != std::string::npos &&
              deliveries[0].substr(deliveries[0].size() - 5) == ";42;1");
        // The varying basket shows its average (787 / 11), not the median 64.2.
        CHECK(deliveries.size() == 1 && deliveries[0].find(";71.55;DAYS;") != std::string::npos);
        // The vendor renamed itself after four orders: one key, the newer name shown.
        std::vector<SpendRow> renamed = orders;
        for (int i = 0; i < 4; ++i) {
            renamed[i].merchant = "YFOOD LABS GMBH";
            renamed[i].key = Spending::merchantKey(renamed[i].merchant);
        }
        Spending::applyAliases(renamed, {});
        const auto joined = Spending::recurring(renamed, {}, day + 5);
        CHECK(joined.size() == 1 && joined[0].rfind("REC;yfood.eu;", 0) == 0 &&
              joined[0].find(";71.55;DAYS;") != std::string::npos);

        // A five-month pause ends a run: the gym that restarted is judged on
        // its four payments since then.
        std::vector<SpendRow> holed;
        for (int month = 1; month <= 4; ++month) holed.push_back(spendRow("Gym", 2025, month, 3, 30.0));
        for (int month = 9; month <= 12; ++month) holed.push_back(spendRow("Gym", 2025, month, 3, 30.0));
        const auto restarted = Spending::recurring(holed, {}, DateUtil::epochDay(2025, 12, 20));
        CHECK(restarted.size() == 1 && restarted[0].find(";MONTHLY;2025-12-03;2026-01-03;4;") != std::string::npos);
        // One payment since the pause is no run yet.
        holed.resize(5);
        CHECK(Spending::recurring(holed, {}, DateUtil::epochDay(2025, 9, 20)).empty());
        // A 6-week delivery paused for 563 days, then back with one skip:
        // recurring on the run since the pause.
        std::vector<SpendRow> paused;
        long long shipped = DateUtil::epochDay(2023, 3, 1);
        const int pausedGaps[] = {42, 42, 42, 43, 42, 42, 563, 42, 84, 42};
        for (int i = 0; i <= 10; ++i) {
            int y, m, dd;
            DateUtil::civilFromEpochDay(shipped, y, m, dd);
            paused.push_back(spendRow("YFOOD.EU", y, m, dd, i % 2 ? 31.44 : 47.58));
            if (i < 10) shipped += pausedGaps[i];
        }
        const auto resumed = Spending::recurring(paused, {}, shipped + 13);
        CHECK(resumed.size() == 1 && resumed[0].find(";DAYS;") != std::string::npos &&
              resumed[0].substr(resumed[0].size() - 7) == ";4;42;0");
        // A delivery app ordered from every few days, quiet for 83 days, then
        // used steadily: recurring on the run since that pause.
        std::vector<SpendRow> takeaway;
        long long ordered = DateUtil::epochDay(2025, 1, 2);
        const int orderGaps[] = {2, 5, 7, 3, 11, 4, 6, 2, 9, 3, 5, 8, 1, 6, 83, 37, 19, 14};
        for (int i = 0; i <= 18; ++i) {
            int y, m, dd;
            DateUtil::civilFromEpochDay(ordered, y, m, dd);
            takeaway.push_back(spendRow("Takeaway App", y, m, dd, 20.0));
            if (i < 18) ordered += orderGaps[i];
        }
        const auto steadyAgain = Spending::recurring(takeaway, {}, ordered + 10);
        CHECK(steadyAgain.size() == 1 && steadyAgain[0].find(";DAYS;") != std::string::npos &&
              steadyAgain[0].substr(steadyAgain[0].size() - 7) == ";4;19;0");
        // One skipped month charged two days late (62 days, over twice the
        // 30-day rhythm) is still monthly.
        std::vector<SpendRow> skipped;
        long long charged = DateUtil::epochDay(2025, 1, 3);
        for (int i = 0; i < 12; ++i) {
            int y, m, dd;
            DateUtil::civilFromEpochDay(charged, y, m, dd);
            skipped.push_back(spendRow("Stream", y, m, dd, 13.0));
            charged += i == 6 ? 62 : 30;
        }
        const auto skippedHits = Spending::recurring(skipped, {}, charged);
        CHECK(skippedHits.size() == 1 && skippedHits[0].find(";MONTHLY;") != std::string::npos);
        // 20 monthly payments with three odd gaps: one per four payments is
        // tolerated however long the series.
        std::vector<SpendRow> odd;
        long long at = DateUtil::epochDay(2024, 1, 5);
        for (int i = 0; i < 20; ++i) {
            int y, m, dd;
            DateUtil::civilFromEpochDay(at, y, m, dd);
            odd.push_back(spendRow("Shop", y, m, dd, 20.0));
            at += (i == 3 || i == 9 || i == 15) ? 45 : 30;
        }
        CHECK(Spending::recurring(odd, {}, at).size() == 1);
        // A ~6-week buy that has been skipped and postponed (98 days) stays
        // active while the wait is within that gap, not only two rhythms.
        std::vector<SpendRow> slipping;
        long long bought = DateUtil::epochDay(2025, 1, 5);
        const int slips[] = {42, 42, 49, 42, 98, 42, 56, 42, 42};
        for (int i = 0; i <= 9; ++i) {
            int y, m, dd;
            DateUtil::civilFromEpochDay(bought, y, m, dd);
            slipping.push_back(spendRow("Shake Box", y, m, dd, 64.0));
            if (i < 9) bought += slips[i];
        }
        const auto waitAt = [&](long long days) {
            auto withEnd = slipping;
            int y, m, dd;
            DateUtil::civilFromEpochDay(bought + days, y, m, dd);
            withEnd.push_back(spendRow("Bakery", y, m, dd, 3.0));
            return Spending::recurring(withEnd, {}, bought + days).size();
        };
        CHECK(waitAt(95) == 1);
        CHECK(waitAt(99) == 0);
        // Month by month, gap months as 0, one category or all of them.
        CHECK((Spending::history(rows, {}, false, SpendCategory::Subscriptions) == std::vector<std::string>{
                "HIS;2025-01;0", "HIS;2025-02;0", "HIS;2025-03;0", "HIS;2025-04;0", "HIS;2025-05;0",
                "HIS;2025-06;0", "HIS;2025-07;0", "HIS;2025-08;0", "HIS;2025-09;0", "HIS;2025-10;0",
                "HIS;2025-11;0", "HIS;2025-12;0", "HIS;2026-01;12.99", "HIS;2026-02;12.99",
                "HIS;2026-03;23.98", "HIS;2026-04;23.98", "HIS;2026-05;23.98"}));
        const auto allMonths = Spending::history(rows, {}, true, SpendCategory::Other);
        CHECK(allMonths.size() == 17);
        CHECK(allMonths.front() == "HIS;2025-01;5");
        CHECK(allMonths.back() == "HIS;2026-05;63.58");
        CHECK(Spending::history({}, {}, true, SpendCategory::Other).empty());
        // First hit wins: an entry after a broader one of another category
        // (or one the merchant key cannot carry) would never match.
        for (const auto &[word, category]: Spending::keywords()) {
            const bool reached = Spending::categorize(word, "") == category;
            if (!reached) std::cerr << "keyword '" << word << "' is shadowed or never matches\n";
            CHECK(reached);
        }
        // A card row without a date (1900, from a save of an earlier build) is
        // left out, so the history is one month, not a century of empty ones.
        {
            BaseTransaction undated, dated;
            undated.parseCard("2026-02-01 09:00:00,coffee,EUR,-3.20,EUR,-3.20,EUR,-3.20,-3.20,card_purchase,");
            undated.setTransactionDate(std::tm{});
            dated.parseCard("2026-03-01 09:00:00,bakery,EUR,-2.50,EUR,-2.50,EUR,-2.50,-2.50,card_purchase,");
            const auto cardRows = Spending::rowsFrom({undated, dated});
            CHECK(cardRows.size() == 1);
            CHECK((Spending::history(cardRows, {}, true, SpendCategory::Other) ==
                   std::vector<std::string>{"HIS;2026-03;2.5"}));
            // The row's source decides the sign, not whether it has a hash:
            // a hashed CDC card payment is still a payment.
            dated.setTransactionHash("cdc-card-row-hash");
            const auto hashed = Spending::rowsFrom({dated});
            CHECK(hashed.size() == 1 && std::fabs(hashed[0].eur - 2.5) < 1e-9);
        }
        CHECK(rec.size() == 4);
        CHECK(rec[0] == "REC;Strom AG;UTILITIES;60;MONTHLY;2026-04-10;2026-05-10;4;30;0");
        CHECK(rec[1] == "REC;Gym Club;ENTERTAINMENT;9.9;WEEKLY;2026-05-22;2026-05-29;4;7;0");
        CHECK(rec[2] == "REC;NETFLIX.COM;SUBSCRIPTIONS;12.99;MONTHLY;2026-05-03;2026-06-03;5;30;0");
        CHECK(rec[3] == "REC;PAYPAL SPOTIFY;SUBSCRIPTIONS;10.99;MONTHLY;2026-05-15;2026-06-15;3;30;0");
    }

    SECTION("spending: budgets and their 80/100 % alerts (once per month and level)");
    {
        const std::tm today = SheetSerde::todayWallClock();
        char stamp[40];
        std::snprintf(stamp, sizeof(stamp), "%04d-%02d-01T09:00:00", today.tm_year + 1900, today.tm_mon + 1);
        char month[24];
        std::snprintf(month, sizeof(month), "%04d-%02d", today.tm_year + 1900, today.tm_mon + 1);
        CHECK(sheetSet("BG;b1;GROCERIES;100"));
        CHECK(!sheetSet("BG;b2;GROCERIES;0"));
        CHECK(sheetSet(std::string("T;s1;") + stamp + ";SPEND;Billa;0;85;-"));
        CHECK((coreQuery(std::string("BUDGETS;") + month) ==
               std::vector<std::string>{"BUD;b1;GROCERIES;100;85;85;0"}));
        CHECK((alertCheck() == std::vector<std::string>{"FIRED;BUDGET;b1;GROCERIES;80;85;100"}));
        // The month in one go: spending vs the previous month, its
        // categories, its budgets, and the crypto side.
        const auto wrap = coreQuery(std::string("WRAPUP;") + month);
        CHECK(!wrap.empty() && wrap[0].rfind("WSP;85;1;", 0) == 0);
        CHECK(std::find(wrap.begin(), wrap.end(), "CAT;GROCERIES;85;1") != wrap.end());
        CHECK(std::find(wrap.begin(), wrap.end(), "BUD;b1;GROCERIES;100;85;85;0") != wrap.end());
        CHECK(std::find_if(wrap.begin(), wrap.end(),
                           [](const std::string &l) { return l.rfind("WCR;", 0) == 0; }) != wrap.end());
        CHECK(coreQuery("WRAPUP;2026-13").empty());
        // The history ends with the category's budget; ALL carries none.
        const auto groceries = coreQuery("HISTORY;GROCERIES");
        CHECK(!groceries.empty() && groceries.back() == "LIM;100");
        CHECK(groceries.size() >= 2 && groceries[groceries.size() - 2] == std::string("HIS;") + month + ";85");
        const auto everything = coreQuery("HISTORY;ALL");
        CHECK(!everything.empty() && everything.back().rfind("HIS;", 0) == 0);
        CHECK(coreQuery("HISTORY;groceries").empty());
        CHECK(alertCheck().empty());
        CHECK(sheetSet(std::string("T;s2;") + stamp + ";SPEND;Spar;0;20;-"));
        CHECK((alertCheck() == std::vector<std::string>{"FIRED;BUDGET;b1;GROCERIES;100;105;100"}));
        CHECK(alertCheck().empty());
        // The latch is saved with the sheet and survives a parse round trip.
        const std::string text = DataHolder::getInstance().getSheet().serialize(today);
        CHECK(text.find(std::string("BX;b1;") + month + ";100") != std::string::npos);
        BalanceSheet copy;
        CHECK(copy.parse(text) == 0);
        CHECK(copy.budgetLatch("b1", month) == 100);
        CHECK(!sheetSet(std::string("BX;b1;") + month + ";80"));   // core-owned
        // Deleting the budget drops its latch on the next pass.
        CHECK(sheetDelete("Ts1"));
        CHECK(sheetDelete("Ts2"));
        CHECK(sheetDelete("BGb1"));
        CHECK(alertCheck().empty());
        CHECK(DataHolder::getInstance().getSheet().serialize(today).find("BX;") == std::string::npos);
    }
}

void testWatchlist() {
    SECTION("watchlist: the W kind (validated upsert, delete, saved with the sheet)");
    BalanceSheet sheet;
    CHECK(sheet.setLine("W;w1;BTC;2026-01-15"));
    CHECK(sheet.setLine("W;w2;EUNL.DE;2026-02-01"));
    CHECK(!sheet.setLine("W;w3;btc;2026-01-15"));         // lower case
    CHECK(!sheet.setLine("W;w3;BTC;2026-02-30"));         // no such day
    CHECK(!sheet.setLine("W;w3;BTC"));                    // short
    CHECK(!sheet.setLine("W;w3;TOOLONGSYMBOL12345;2026-01-01"));
    CHECK(sheet.setLine("W;w1;ETH;2026-03-01"));          // upsert by id
    const std::tm now = SheetSerde::todayWallClock();
    CHECK((sheet.listLines("W", now) == std::vector<std::string>{"W;w1;ETH;2026-03-01", "W;w2;EUNL.DE;2026-02-01"}));
    // Picked by name: its kind and name are kept, with a ';' in the name.
    CHECK(sheet.setLine("W;w3;SUI;2026-02-02;COIN;Sui;; the coin"));
    CHECK(sheet.listLines("W", now).back() == "W;w3;SUI;2026-02-02;COIN;Sui;; the coin");
    CHECK(!sheet.setLine("W;w3;SUI;2026-02-02;BOND;Sui"));
    CHECK(!sheet.setLine("W;w3;SUI;2026-02-02;COIN"));
    CHECK(sheet.deleteEntry("Ww3"));
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(now)) == 0);
    CHECK(copy.getWatchlist().size() == 2 && copy.getWatchlist()[1].symbol == "EUNL.DE");
    CHECK(sheet.deleteEntry("Ww1"));
    CHECK(!sheet.deleteEntry("Ww1"));
    CHECK(sheet.getWatchlist().size() == 1);
}

void testWrapUpCrypto() {
    DataHolder::getInstance().resetForTests();
    SECTION("wrap-up: the crypto side of a month from the wallet ledgers");
    CHECK(initWithData(loadFixture("cdc_crypto.csv"), static_cast<int>(Mode::CDC), "tests.log", 0));
    const auto wrap = coreQuery("WRAPUP;2024-01");
    // No card rows: zero spending. Purchases 231.03 + 12.37 + 99.41 (the
    // three rewards are not money put in); BTC 0.0001 + 0.0003, CRO 420 +
    // 3.51 + 282.30 - 38.90, ETH the reward.
    CHECK(!wrap.empty() && wrap[0] == "WSP;0;0;0");
    CHECK(wrap.size() == 5);
    CHECK(wrap.size() == 5 && wrap[1].rfind("WCR;342.81;", 0) == 0 && wrap[1].substr(wrap[1].size() - 2) == ";3");
    CHECK(wrap.size() == 5 && wrap[2] == "WMV;BTC;0.0004");
    CHECK(wrap.size() == 5 && wrap[3] == "WMV;CRO;666.91");
    CHECK(wrap.size() == 5 && wrap[4] == "WMV;ETH;0.0005");

    SECTION("wrap-up: a migrated coin's rewards are no rewards of that month");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({CDC_HEADER,
                        cdcLine("2024-02-10 10:39:40", "LUNC", "40", "7", "crypto_wallet_swap_credited"),
                        cdcLine("2024-02-10 10:39:40", "LUNA", "-40", "8", "crypto_wallet_swap_debited"),
                        cdcLine("2024-01-02 10:00:00", "LUNA", "10", "9", "crypto_earn_interest_paid"),
                        cdcLine("2024-01-01 10:00:00", "LUNA", "30", "100", "crypto_purchase")},
                       static_cast<int>(Mode::CDC), "tests.log", 0));
    const auto migrated = coreQuery("WRAPUP;2024-02");
    CHECK(migrated.size() == 4 && migrated[1] == "WCR;0;0;0");

    SECTION("wrap-up: a reward nothing prices is counted and named, once per coin");
    DataHolder::getInstance().resetForTests();
    CHECK(initWithData({CDC_HEADER,
                        cdcLine("2024-03-03 10:00:00", "QQZZX", "5", "0", "crypto_earn_interest_paid"),
                        cdcLine("2024-03-02 10:00:00", "QQZZX", "5", "0", "crypto_earn_interest_paid"),
                        cdcLine("2024-03-01 10:00:00", "BTC", "0.001", "50", "crypto_earn_interest_paid")},
                       static_cast<int>(Mode::CDC), "tests.log", 0));
    const auto unpriced = coreQuery("WRAPUP;2024-03");
    CHECK(unpriced.size() == 5 && unpriced[1].substr(unpriced[1].size() - 2) == ";3");
    CHECK(std::count(unpriced.begin(), unpriced.end(), "WUNP;QQZZX") == 1);
    CHECK(std::none_of(unpriced.begin(), unpriced.end(), [](const std::string &l) { return l == "WUNP;BTC"; }));
}

void testWrapUpJanuary() {
    DataHolder::getInstance().resetForTests();
    SECTION("wrap-up: January compares against the previous year's December");
    CHECK(initWithData(loadFixture("cdc_crypto.csv"), static_cast<int>(Mode::CDC), "tests.log", 0));
    CHECK(sheetSet("T;d1;2025-12-15T10:00:00;SPEND;Billa;0;40;-"));
    CHECK(sheetSet("T;d2;2026-01-10T10:00:00;SPEND;Billa;0;25;-"));
    CHECK(sheetSet("T;d3;2026-12-20T10:00:00;SPEND;Billa;0;99;-"));   // December of the wrong year
    const auto jan = coreQuery("WRAPUP;2026-01");
    CHECK(!jan.empty() && jan[0] == "WSP;25;1;40");
    const auto dec = coreQuery("WRAPUP;2025-12");
    CHECK(!dec.empty() && dec[0] == "WSP;40;1;0");
    DataHolder::getInstance().resetForTests();
}

void testLoadKeepsEachRowOnce() {
    DataHolder::getInstance().resetForTests();
    SECTION("load: a row stored in two wallets is listed once, as parsed");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests_once").string() + "/";
    std::filesystem::remove_all(dir);
    CHECK(initWithData(loadFixture("cdc_crypto.csv"), static_cast<int>(Mode::CDC), "tests.log", 0));
    const size_t parsed = getTransactionsAsStrings().size();
    CHECK(save(dir));
    loadData(dir);
    // The fixture parses 16 rows; 5 are kinds no wallet books (lockup,
    // supercharger, earn program, platform deposit) - the state file
    // keeps those - so all 16 come back, each ONCE (the withdrawal and
    // the exchange sit in two wallets and used to come back twice).
    CHECK(parsed == 16);
    CHECK(getTransactionsAsStrings().size() == 16);
    bool withdrawalNative = false;
    for (const auto &tx: DataHolder::getInstance().getTransactionManager()->getTransactions()) {
        if (tx.getTransactionType() == crypto_withdrawal) {
            withdrawalNative = std::fabs(static_cast<double>(tx.getNativeAmount()) - 14.19) < 1e-9;
        }
    }
    CHECK(withdrawalNative);
    std::filesystem::remove_all(dir);
}

static const Wallet &liveWallet(const std::string &currency) {
    return DataHolder::getInstance().getTransactionManager()->getWallets().at(currency);
}

void testManualEntry() {
    DataHolder::getInstance().resetForTests();
    SECTION("manual: serde (the T line) + validation");
    {
        BalanceSheet sheet;
        CHECK(sheet.setLine("T;m1;2024-03-01T10:30:00;BUY;BTC;0.5;40000;dca"));
        CHECK(sheet.setLine("T;m2;2024-03-02T08:00:00;SPEND;Cafe;;Bar;0;4.5;-"));
        CHECK(sheet.getManualTxs().size() == 2);
        CHECK(sheet.getManualTxs()[1].symbol == "Cafe;Bar");
        CHECK(sheet.getManualTxs()[1].amount == 4.5);   // SPEND: the EUR amount is the row
        CHECK(sheet.getManualTxs()[1].note.empty());
        CHECK(BalanceSheet::lineOf(sheet.getManualTxs()[0]) ==
              "T;m1;2024-03-01T10:30:00;BUY;BTC;0.5;40000;dca");
        CHECK(BalanceSheet::lineOf(sheet.getManualTxs()[1]) ==
              "T;m2;2024-03-02T08:00:00;SPEND;Cafe;;Bar;4.5;4.5;-");

        // Rejected: unknown type, zero crypto amount, zero SPEND EUR, a
        // non-alphanumeric symbol, a bad time, a wrong field count.
        CHECK(!sheet.setLine("T;b1;2024-03-01T10:30:00;SWAP;BTC;1;1;-"));
        CHECK(!sheet.setLine("T;b2;2024-03-01T10:30:00;BUY;BTC;0;1;-"));
        CHECK(!sheet.setLine("T;b3;2024-03-01T10:30:00;SPEND;Cafe;0;0;-"));
        CHECK(!sheet.setLine("T;b4;2024-03-01T10:30:00;BUY;BT-C;1;1;-"));
        CHECK(!sheet.setLine("T;b5;2024-02-30T10:30:00;BUY;BTC;1;1;-"));
        CHECK(!sheet.setLine("T;b6;2024-03-01T10:30:00;BUY;BTC;1;1"));
        CHECK(!sheet.setLine("T;b7;2024-03-01T10:30:00;BUY;BTC;1;-1;-"));
        // A merchant with a line break (would split the line on load) or a
        // card top-up wallet's name.
        CHECK(!sheet.setLine("T;b8;2024-03-01T10:30:00;SPEND;Ca\nfe;0;4.5;-"));
        CHECK(!sheet.setLine("T;b9;2024-03-01T10:30:00;SPEND;EUR -> EUR;0;4.5;-"));
        CHECK(!sheet.setLine("T;b10;2024-03-01T10:30:00;SPEND;EUR;0;4.5;-"));
        CHECK(!sheet.setLine("L;b11;Mort\tgage;1000;1;2020-01-01;-;-"));
        CHECK(sheet.getManualTxs().size() == 2);

        // Upsert in place, delete by "T"+id, the save text round-trips.
        CHECK(sheet.setLine("T;m1;2024-03-01T10:30:00;SELL;BTC;0.25;20000;-"));
        CHECK(sheet.getManualTxs()[0].type == ManualType::Sell);
        BalanceSheet copy;
        CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
        CHECK(copy.getManualTxs().size() == 2);
        CHECK(sheet.deleteEntry("Tm2"));
        CHECK(!sheet.deleteEntry("Tm2"));
        CHECK(sheet.listLines("T", SheetSerde::todayWallClock()).size() == 1);
    }

    SECTION("manual: rows mirror into the ledger; edit and delete restore the pre-state");
    {
        const int cdc = static_cast<int>(Mode::CDC);
        CHECK(initWithData(APPEND_FILE_A, cdc, "tests.log", 0));
        calculateBalances();
        auto *tm = DataHolder::getInstance().getTransactionManager();
        const auto preWallets = getWalletsAsStrings();
        const size_t preTx = getTransactionsAsStrings().size();
        const size_t preOut = tm->getOutWallets().size();

        CHECK(sheetSet("T;m1;2023-06-01T12:00:00;BUY;BTC;0.5;40;dca"));
        CHECK(getTransactionsAsStrings().size() == preTx + 1);
        CHECK_NEAR(liveWallet("BTC").getBalance(), 1.5, 1e-12);
        CHECK_NEAR(liveWallet("BTC").getMoneySpent(), 140.0, 1e-12);

        // An edit replaces the row (never a second one).
        CHECK(sheetSet("T;m1;2023-06-01T12:00:00;BUY;BTC;1;90;dca"));
        CHECK(getTransactionsAsStrings().size() == preTx + 1);
        CHECK_NEAR(liveWallet("BTC").getBalance(), 2.0, 1e-12);
        CHECK_NEAR(liveWallet("BTC").getMoneySpent(), 190.0, 1e-12);

        // A post (the valuation entry point) keeps the row and its id: a
        // screen holding the id must still find it.
        auto manualId = [&] {
            for (const auto &tx: tm->getTransactions()) {
                if (tx.getTransactionHash() == "manual:m1") return tx.getTransactionId();
            }
            return -1;
        };
        const int idBefore = manualId();
        calculateBalances();
        calculateBalances();
        CHECK(idBefore >= 0);
        CHECK(manualId() == idBefore);
        CHECK(getTransactionsAsStrings().size() == preTx + 1);
        CHECK_NEAR(liveWallet("BTC").getBalance(), 2.0, 1e-12);

        // Every crypto kind on ETH (pre: 2 ETH, 200 EUR).
        CHECK(sheetSet("T;m2;2023-06-02T12:00:00;TRANSFER_OUT;ETH;0.5;100;-"));
        CHECK(sheetSet("T;m3;2023-06-03T12:00:00;REWARD;ETH;0.1;20;-"));
        CHECK(sheetSet("T;m4;2023-06-04T12:00:00;SELL;ETH;0.2;50;-"));
        CHECK(sheetSet("T;m5;2023-06-05T12:00:00;TRANSFER_IN;SOL;3;0;-"));
        CHECK_NEAR(liveWallet("ETH").getBalance(), 1.4, 1e-12);
        // The reward's EUR value books like a CDC reward row (into spent).
        CHECK_NEAR(liveWallet("ETH").getMoneySpent(), 170.0, 1e-12);
        CHECK_NEAR(liveWallet("ETH").getBonusBalance(), 0.1, 1e-12);
        CHECK_NEAR(liveWallet("SOL").getBalance(), 3.0, 1e-12);
        CHECK(tm->getOutWallets().size() == preOut + 2);   // ETH + SOL outside sides
        CHECK(getTransactionsAsStrings().size() == preTx + 5);
        bool tagged = false;
        for (const auto &tx: tm->getTransactions()) {
            if (tx.getTransactionHash() == "manual:m4") tagged = true;
        }
        CHECK(tagged);

        // SPEND goes to the card bucket.
        CHECK(sheetSet("T;m6;2023-06-06T09:00:00;SPEND;Supermarket;0;12.5;-"));
        CHECK(getCardTransactionsAsStrings().size() == 1);
        CHECK_NEAR(std::fabs(getTotalMoneySpentCard()), 12.5, 1e-9);

        // Deleting every manual entry restores the wallets byte for byte.
        for (const char *id: {"Tm1", "Tm2", "Tm3", "Tm4", "Tm5", "Tm6"}) CHECK(sheetDelete(id));
        CHECK(getTransactionsAsStrings().size() == preTx);
        CHECK(getCardTransactionsAsStrings().empty());
        CHECK(tm->getOutWallets().size() == preOut);
        CHECK(getWalletsAsStrings() == preWallets);
    }

    SECTION("manual: rows survive a re-import and a save/load (never doubled)");
    {
        const int cdc = static_cast<int>(Mode::CDC);
        CHECK(sheetSet("T;r1;2023-06-01T12:00:00;BUY;BTC;1;90;-"));
        CHECK(initWithData(APPEND_FILE_A, cdc, "tests.log", 0));
        const size_t withManual = getTransactionsAsStrings().size();
        CHECK(withManual == APPEND_FILE_A.size());   // 2 file rows + 1 manual
        CHECK_NEAR(liveWallet("BTC").getBalance(), 2.0, 1e-12);
        CHECK(appendWithData(APPEND_FILE_B, cdc, "tests.log", 0));
        CHECK(sheetList("T").size() == 1);

        const std::string dir =
                (std::filesystem::temp_directory_path() / "nf_tx_core_tests_manual").string() + "/";
        std::filesystem::remove_all(dir);
        const size_t beforeSave = getTransactionsAsStrings().size();
        const auto walletsBeforeSave = getWalletsAsStrings();
        CHECK_NEAR(liveWallet("BTC").getBalance(), 5.0, 1e-12);
        CHECK(save(dir));
        loadData(dir);
        CHECK(getTransactionsAsStrings().size() == beforeSave);
        CHECK(getWalletsAsStrings() == walletsBeforeSave);
        CHECK(sheetList("T").size() == 1);
        // Undoing the manual row on the loaded wallets takes back exactly
        // its coins and cost - the counts alone would hide a sign error.
        CHECK(sheetDelete("Tr1"));
        CHECK(getTransactionsAsStrings().size() == beforeSave - 1);
        CHECK_NEAR(liveWallet("BTC").getBalance(), 4.0, 1e-12);
        CHECK_NEAR(liveWallet("BTC").getMoneySpent(), 400.0, 1e-9);
        std::filesystem::remove_all(dir);
    }

    SECTION("manual: a manual-only user gets a live ledger");
    {
        DataHolder::getInstance().setTransactionManager(std::make_unique<TransactionManager>());
        CHECK(!DataHolder::getInstance().isInitialized());
        CHECK(sheetSet("T;o1;2024-01-01T00:00:00;BUY;ADA;100;30;-"));
        CHECK(DataHolder::getInstance().isInitialized());
        CHECK(getTransactionsAsStrings().size() == 1);
        CHECK_NEAR(liveWallet("ADA").getBalance(), 100.0, 1e-12);
        CHECK(sheetDelete("To1"));
        CHECK(getTransactionsAsStrings().empty());
    }
}

// A save carries no wallet ledgers: the load rebuilds them from each stored
// row's apply path, and the rebuilt ledgers must equal what the live import
// booked (else every per-wallet series is empty after a plain load).

void testCoreLogLevel() {
    SECTION("LOGLEVEL query: read, set, refuse out of range, kept over a re-init");
    CHECK(coreQuery("LOGLEVEL") == std::vector<std::string>{"3"});
    CHECK(coreQuery("LOGLEVEL;2") == std::vector<std::string>{"2"});
    CHECK(coreQuery("LOGLEVEL;9") == std::vector<std::string>{"2"});
    CHECK(coreQuery("LOGLEVEL;x") == std::vector<std::string>{"2"});
    // A core with rows, whichever test ran before in this process.
    initWithData({CDC_HEADER, cdcLine("2024-01-01 10:00:00", "CRO", "1", "1", "crypto_purchase")}, Mode::CDC, "tests.log", 0);
    CHECK(init("tests.log", ""));
    CHECK(FileLog::getMaxLogLevel() == FileLog::kVerbose);
    CHECK(coreQuery("LOGLEVEL;3") == std::vector<std::string>{"3"});
    CHECK(FileLog::getMaxLogLevel() == FileLog::kDebug);
}

namespace {

//! One payment as Curve tells it, charged to any card.
std::string curvePay(const std::string &day, const std::string &shop, const std::string &amount,
                     const std::string &type = "Approved", const std::string &currency = "EUR") {
    return day + " 10:00:00," + shop + "," + amount + "," + currency + "," + amount + "," + currency +
           ",Some Card,1111," + type + ",Groceries,";
}

//! One row of the Crypto.com card's export; [amount] as it books it (a payment is negative).
std::string cardPay(const std::string &day, const std::string &text, const std::string &amount) {
    return day + " 12:00:00," + text + ",VISA," + amount + ",,,EUR," + amount + ",0,";
}

//! The export of [mode] (Curve or the Crypto.com card) with [rows].
std::vector<std::string> cardFileOf(int mode, const std::vector<std::string> &rows) {
    std::vector<std::string> lines{mode == Mode::CurveCard
            ? "Date (YYYY-MM-DD as UTC),Merchant,Txn Amount (Funding Card),Txn Currency (Funding Card),Txn Amount (Foreign Spend),"
              "Txn Currency (Foreign Spend),Card Name,Card Last 4 Digits,Type,Category,Notes"
            : std::string(CDC_HEADER)};
    lines.insert(lines.end(), rows.begin(), rows.end());
    return lines;
}

double spentInAll() {
    double sum = 0;
    for (const auto &line: coreQuery("SPEND;ALL")) {
        const size_t at = line.find(';', 4);
        if (line.rfind("CAT;", 0) == 0) sum += std::stod(line.substr(at + 1));
    }
    return std::round(sum * 100) / 100;
}

//! What all payments add up to, and how many rows were left out as doubles, after [files] one after the other.
std::pair<double, int> spentOver(const std::vector<std::pair<int, std::vector<std::string>>> &files) {
    DataHolder::getInstance().resetForTests();
    bool first = true;
    for (const auto &[mode, rows]: files) {
        const auto lines = cardFileOf(mode, rows);
        // A file that only repeats known rows adds none and says false.
        if (first) CHECK(initWithData(lines, mode, "tests.log", 0));
        else appendWithData(lines, mode, "tests.log", 0);
        first = false;
    }
    return {spentInAll(), static_cast<int>(getDuplicateSkips())};
}

//! What all payments add up to when the model of [files] is restored, from the save or from
//! the app's own export, and [next] (a file of [mode]) is imported on top.
double spentAfterRestore(bool ownExport, const std::vector<std::pair<int, std::vector<std::string>>> &files,
                         int mode, const std::vector<std::string> &next) {
    const double before = spentOver(files).first;
    if (ownExport) {
        std::vector<std::string> lines;
        std::istringstream file(exportCsv());
        for (std::string line; std::getline(file, line);) lines.push_back(line);
        DataHolder::getInstance().resetForTests();
        CHECK(initWithData(lines, Mode::OwnExport, "tests.log", 0));
    } else {
        const std::string dir = std::filesystem::temp_directory_path().string() + "/nf_curve_over_card/";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        CHECK(save(dir));
        DataHolder::getInstance().resetForTests();
        CHECK(init("tests.log", dir));
        std::filesystem::remove_all(dir);
    }
    CHECK(spentInAll() == before);
    appendWithData(cardFileOf(mode, next), mode, "tests.log", 0);
    return spentInAll();
}

} // namespace

void testCurveOverCard() {
    using Rows = std::vector<std::string>;
    const int kCurve = Mode::CurveCard, kCard = Mode::Card;
    const auto both = [&](const Rows &curve, const Rows &card) {
        const auto a = spentOver({{kCurve, curve}, {kCard, card}});
        const auto b = spentOver({{kCard, card}, {kCurve, curve}});
        CHECK(a == b);   // the order of the files changes nothing
        return a;
    };
    using Sum = std::pair<double, int>;

    SECTION("curve + card: a payment in both counts once, every other one counts");
    const Rows curve{curvePay("2026-03-01", "Billa", "42.50"), curvePay("2026-03-05", "Paid by another card", "7.00")};
    const Rows card{cardPay("2026-03-03", "CRV*BILLA DANKT", "-42.50"), cardPay("2026-03-04", "Never saw Curve", "-10.00"),
                    cardPay("2026-02-01", "CRV*Before the Curve export", "-5.00")};
    CHECK((both(curve, card) == Sum{64.5, 1}));
    // The row that stays is Curve's: it knows the category.
    const auto march = coreQuery("SPEND;2026-03");
    CHECK(std::count(march.begin(), march.end(), "CAT;GROCERIES;49.5;2") == 1);

    SECTION("curve + card: without Curve's name it is another payment");
    CHECK((both({curvePay("2026-03-01", "Billa", "42.50")}, {cardPay("2026-03-01", "Billa", "-42.50")}) == Sum{85, 0}));

    SECTION("curve + card: every row stands for one payment");
    CHECK((both({curvePay("2026-03-01", "Cafe", "3.60")},
                {cardPay("2026-03-01", "CRV*Cafe", "-3.60"), cardPay("2026-03-02", "CRV*Cafe", "-3.60")}) == Sum{7.2, 1}));
    CHECK((both({curvePay("2026-03-01", "Cafe", "3.60"), curvePay("2026-03-02", "Cafe", "3.60")},
                {cardPay("2026-03-02", "CRV*Cafe", "-3.60"), cardPay("2026-03-08", "CRV*Cafe", "-3.60")}) == Sum{7.2, 2}));
    // Pairing the last card row with the first payment would leave the other two alone.
    CHECK((both({curvePay("2026-03-01", "Cafe", "3.60"), curvePay("2026-03-07", "Cafe", "3.60")},
                {cardPay("2026-03-07", "CRV*Cafe", "-3.60"), cardPay("2026-03-12", "CRV*Cafe", "-3.60")}) == Sum{7.2, 2}));

    SECTION("curve + card: a payment settles within a week");
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00")}, {cardPay("2026-03-08", "CRV*Other name", "-20.00")}) == Sum{20, 1}));
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00")}, {cardPay("2026-03-09", "CRV*Other name", "-20.00")}) == Sum{40, 0}));
    // The card's day is never before the payment, but for the time zone.
    CHECK((both({curvePay("2026-03-05", "Shop", "20.00")}, {cardPay("2026-03-04", "CRV*Shop", "-20.00")}) == Sum{20, 1}));
    CHECK((both({curvePay("2026-03-05", "Shop", "20.00")}, {cardPay("2026-03-02", "CRV*Shop", "-20.00")}) == Sum{40, 0}));

    SECTION("curve + card: up to a month only for the same shop, and only when no other could be meant");
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00")}, {cardPay("2026-04-01", "CRV*Shop", "-20.00")}) == Sum{20, 1}));
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00")}, {cardPay("2026-04-02", "CRV*Shop", "-20.00")}) == Sum{40, 0}));
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00"), curvePay("2026-03-02", "Shop", "20.00")},
                {cardPay("2026-03-20", "CRV*Shop", "-20.00")}) == Sum{60, 0}));

    SECTION("curve + card: the same shop goes before a nearer row of another one");
    CHECK((both({curvePay("2026-03-01", "Bakery", "5.00"), curvePay("2026-03-02", "Florist", "5.00")},
                {cardPay("2026-03-03", "CRV*Florist", "-5.00")}) == Sum{10, 1}));

    SECTION("curve + card: refunds, declined payments, another currency");
    // Curve marks the payment itself as refunded; the card has it and the money back.
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00", "REFUNDED"), curvePay("2026-03-01", "Rest", "1.00")},
                {cardPay("2026-03-02", "CRV*Shop", "-20.00"), cardPay("2026-03-05", "Refund: CRV*Shop", "20.00")}) == Sum{1, 0}));
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00", "Declined")}, {cardPay("2026-03-02", "CRV*Shop", "-20.00")}) == Sum{20, 0}));
    CHECK((both({curvePay("2026-03-01", "Shop", "20.00", "Approved", "GBP")}, {cardPay("2026-03-02", "CRV*Shop", "-20.00")}) == Sum{40, 0}));

    SECTION("curve + card: files in parts and files read again");
    // The second part repeats the paired row and brings one Curve's export does not hold.
    const Rows part1{cardPay("2026-03-01", "CRV*Cafe", "-3.60")};
    const Rows part2{cardPay("2026-03-01", "CRV*Cafe", "-3.60"), cardPay("2026-03-02", "CRV*Cafe", "-3.60")};
    const Rows cafe{curvePay("2026-03-01", "Cafe", "3.60")};
    CHECK(spentOver({{kCurve, cafe}, {kCard, part1}, {kCard, part2}}).first == 7.2);
    CHECK(spentOver({{kCard, part1}, {kCurve, cafe}, {kCard, part2}}).first == 7.2);
    CHECK(spentOver({{kCurve, curve}, {kCard, card}, {kCard, card}, {kCurve, curve}}).first == 64.5);

    SECTION("curve + card: a Curve row that stands for a card row takes no second one after a restore");
    const Rows twoCafes{cardPay("2026-03-01", "CRV*Cafe", "-3.60"), cardPay("2026-03-04", "CRV*Cafe", "-3.60")};
    const Rows elsewhere{cardPay("2026-03-20", "Elsewhere", "-1.00")};
    const Rows netflix{curvePay("2026-03-01", "Netflix", "12.99")};
    const Rows twoMonths{cardPay("2026-03-01", "CRV*Netflix", "-12.99"), cardPay("2026-03-31", "CRV*Netflix", "-12.99")};
    for (const bool ownExport: {false, true}) {
        for (const bool curveFirst: {true, false}) {
            const auto restored = [&](const Rows &curveRows, const Rows &cardRows, int mode, const Rows &next) {
                if (curveFirst) return spentAfterRestore(ownExport, {{kCurve, curveRows}, {kCard, cardRows}}, mode, next);
                return spentAfterRestore(ownExport, {{kCard, cardRows}, {kCurve, curveRows}}, mode, next);
            };
            // A file about something else leaves the booked payments alone.
            CHECK(restored(cafe, twoCafes, kCard, elsewhere) == 8.2);
            CHECK(restored(netflix, twoMonths, kCard, elsewhere) == 26.98);
            // The second payment comes with the file itself.
            CHECK(restored(cafe, part1, kCard, {twoCafes[1]}) == 7.2);
            // The payment Curve's row stands for is still known, alone and beside the other one.
            CHECK(restored(cafe, twoCafes, kCard, part1) == 7.2);
            CHECK(restored(cafe, twoCafes, kCard, twoCafes) == 7.2);
            // Curve's later export still finds the open one.
            CHECK(restored(cafe, twoCafes, kCurve, {cafe[0], curvePay("2026-03-04", "Cafe", "3.60")}) == 7.2);
        }
    }

    SECTION("curve + card: the match rides the Curve row's notes, whatever the texts hold");
    const auto curveNotes = [] {
        for (const auto &tx: DataHolder::getInstance().getTransactionManager()->getCardTransactions())
            if (tx.getSource() == RowSourceTag::kCurve) return tx.getNotes();
        return std::string();
    };
    const Rows noted{curvePay("2026-03-01", "M\xC3\xBCller", "3.60") + "with Anna | twice: yes"};
    const Rows odd{cardPay("2026-03-01", "CRV*M\xC3\xBCller | S\xC3\xB6hne; Wien", "-3.60")};
    for (const bool ownExport: {false, true}) {
        // Read again after the restore, the card row is still the one Curve's row stands for.
        CHECK(spentAfterRestore(ownExport, {{kCurve, noted}, {kCard, odd}}, kCard, odd) == 3.6);
        const std::string notes = curveNotes();
        CHECK(notes.rfind("Groceries: with Anna | twice: yes | Card: 2026-03-01T12:00:00 CRV*M\xC3\xBCller", 0) == 0);
        CHECK(spentAfterRestore(!ownExport, {{kCard, odd}, {kCurve, noted}}, kCard, elsewhere) == 4.6);
        CHECK(curveNotes() == notes);
        const auto march = coreQuery("SPEND;2026-03");
        CHECK(std::count(march.begin(), march.end(), "CAT;GROCERIES;3.6;1") == 1);
    }

    SECTION("curve + card: shops that share a first word share a wallet, and each match is kept");
    for (const std::string other: {"Cafe West", "Cafe"}) {
        const Rows curveRows{curvePay("2026-02-01", other, "9.00"), curvePay("2026-03-01", "Cafe Central", "3.60")};
        const Rows paired{cardPay("2026-03-01", "CRV*Cafe Central", "-3.60")};
        const Rows later{cardPay("2026-03-04", "CRV*Cafe Central", "-3.60")};
        const auto marks = [](const auto &rows) {
            return std::count_if(rows.begin(), rows.end(), [](const BaseTransaction &tx) {
                return tx.getNotes().find("| Card: 2026-03-01T12:00:00 CRV*Cafe Central") != std::string::npos;
            });
        };
        const auto marksKept = [&] {
            const auto *tm = DataHolder::getInstance().getTransactionManager();
            long inWallets = 0;
            for (const auto &[name, wallet]: const_cast<TransactionManager *>(tm)->getCardWallets())
                inWallets += marks(wallet.transactionsView());
            return std::make_pair(static_cast<long>(marks(const_cast<TransactionManager *>(tm)->getCardTransactions())), inWallets);
        };
        for (const bool curveFirst: {true, false}) {
            const std::vector<std::pair<int, Rows>> files = curveFirst
                    ? std::vector<std::pair<int, Rows>>{{kCurve, curveRows}, {kCard, paired}}
                    : std::vector<std::pair<int, Rows>>{{kCard, paired}, {kCurve, curveRows}};
            CHECK(spentOver(files).first == 12.6);
            CHECK(marksKept() == std::make_pair(1L, 1L));
            for (const bool ownExport: {false, true})
                CHECK(spentAfterRestore(ownExport, files, kCard, later) == 16.2);
        }
        // Loaded between the two files, the wallet has the shared word as its name.
        CHECK(spentAfterRestore(false, {{kCurve, curveRows}}, kCard, paired) == 12.6);
        CHECK(marksKept() == std::make_pair(1L, 1L));
    }

    SECTION("curve + card: a model that booked both is right after the next file");
    TransactionManager old;
    std::vector<BaseTransaction> rows(2);
    rows[0].parseCard(cardPay("2026-03-03", "CRV*Billa", "-42.50"));
    BaseTransaction::CurveColumns columns;
    CHECK(BaseTransaction::CurveColumns::fromHeader(loadFixture("curve_card.csv")[0], columns));
    rows[1].parseCurve(curvePay("2026-03-01", "Billa", "42.50"), columns);
    old.setTransactions(rows, Mode::Card);
    old.processTransactions();
    std::vector<BaseTransaction> next(1);
    next[0].parseCard(cardPay("2026-03-09", "Elsewhere", "-1.00"));
    CHECK(old.appendTransactions(next, Mode::Card) == 1);
    CHECK(old.getCardTransactions().size() == 2);
}
