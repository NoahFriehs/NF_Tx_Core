// Core unit tests: the look-through (positions spread over their funds'
// compositions) and the manual fund split (sheet kind FS).

#include "test_util.h"
#include <algorithm>
#include "../LookThrough.h"

static bool has(const std::vector<std::string> &lines, const std::string &line) {
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

//! The slice [key] of [lines] in EUR, -1 = none.
static double slice(const std::vector<std::string> &lines, const std::string &key) {
    for (const auto &l: lines) {
        if (l.rfind("LT;" + key + ";", 0) != 0) continue;
        const size_t a = l.find(';', 3);
        const size_t b = l.find(';', a + 1);
        return std::stod(l.substr(a + 1, b - a - 1));
    }
    return -1;
}

static void testLookThroughSlices() {
    SECTION("look-through: funds by composition, manual wins, stocks direct, crypto and cash, hand-computed");
    const std::map<std::string, double> values = {
            {"IE00B4L5Y983", 1000}, {"LU1681043599", 500}, {"US0378331005", 200},
            {"BTC", 300}, {"EUR", 100}, {"ETH", 0},
    };
    // 90 % published: the rest is OTHER.
    const auto fetched = LookThrough::parseFetched(
            "FC;IE00B4L5Y983;COUNTRY;US;60|FC;IE00B4L5Y983;COUNTRY;JP;10|FC;IE00B4L5Y983;COUNTRY;GB;20|"
            "FC;LU1681043599;COUNTRY;FR;100|FC;bad|FC;IE00B4L5Y983;SECTOR;IT;-5");
    const LookThrough::Compositions manual = {{"LU1681043599", {{"COUNTRY", {{"DE", 100}}}}}};

    const auto country = LookThrough::compute("COUNTRY", values, fetched, manual);
    CHECK_NEAR(slice(country, "US"), 800, 1e-9);   // 600 via the fund + the stock
    CHECK_NEAR(slice(country, "JP"), 100, 1e-9);
    CHECK_NEAR(slice(country, "GB"), 200, 1e-9);
    CHECK_NEAR(slice(country, "OTHER"), 100, 1e-9);
    CHECK_NEAR(slice(country, "DE"), 500, 1e-9);    // the manual split, not the fetched FR
    CHECK(slice(country, "FR") < 0);
    CHECK_NEAR(slice(country, "CRYPTO"), 300, 1e-9);
    CHECK_NEAR(slice(country, "CASH"), 100, 1e-9);
    CHECK(has(country, "LTOT;2100"));
    CHECK(has(country, "LF;IE00B4L5Y983;1000;FETCHED"));
    CHECK(has(country, "LF;LU1681043599;500;MANUAL"));
    CHECK(has(country, "LF;US0378331005;200;DIRECT"));
    CHECK(country.front().rfind("LT;US;800;", 0) == 0);   // the largest first
    double percent = 0;
    for (const auto &l: country)
        if (l.rfind("LT;", 0) == 0) percent += std::strtod(l.substr(l.rfind(';') + 1).c_str(), nullptr);
    CHECK_NEAR(percent, 100.0, 1e-3);
    CHECK_NEAR(std::strtod(country.front().substr(country.front().rfind(';') + 1).c_str(), nullptr), 800.0 / 2100.0 * 100.0, 1e-3);

    // REGION from the COUNTRY weights.
    const auto region = LookThrough::compute("REGION", values, fetched, manual);
    CHECK_NEAR(slice(region, "NORTH_AMERICA"), 800, 1e-9);
    CHECK_NEAR(slice(region, "EUROPE"), 700, 1e-9);
    CHECK_NEAR(slice(region, "JAPAN"), 100, 1e-9);

    // No sector data: the funds and the stock are UNKNOWN, not guessed.
    const auto sector = LookThrough::compute("SECTOR", values, fetched, manual);
    CHECK_NEAR(slice(sector, "UNKNOWN"), 1700, 1e-9);
    CHECK(has(sector, "LF;IE00B4L5Y983;1000;NONE"));

    // A single stock in HOLDING is itself.
    const auto holding = LookThrough::compute("HOLDING", values, fetched, manual);
    CHECK_NEAR(slice(holding, "US0378331005"), 200, 1e-9);
}

static void testLookThroughUnpriced() {
    SECTION("look-through: a held wallet without a price is named, in no slice and not in the total");
    const auto out = LookThrough::compute("COUNTRY", {{"BTC", 300}, {"VVS", 0}}, {}, {}, {"VVS"});
    CHECK(has(out, "LU;VVS"));
    CHECK(has(out, "LTOT;300"));
    CHECK_NEAR(slice(out, "CRYPTO"), 300, 1e-9);
    const auto none = LookThrough::compute("COUNTRY", {{"BTC", 300}}, {}, {});
    CHECK(std::none_of(none.begin(), none.end(), [](const std::string &l) { return l.rfind("LU;", 0) == 0; }));
}

static void testLookThroughScaling() {
    SECTION("look-through: published weights above 100 % scaled down");
    const auto fetched = LookThrough::parseFetched("FC;IE00B4L5Y983;SECTOR;IT;80|FC;IE00B4L5Y983;SECTOR;Health;40");
    const auto out = LookThrough::compute("SECTOR", {{"IE00B4L5Y983", 300}}, fetched, {});
    CHECK_NEAR(slice(out, "IT"), 200, 1e-9);
    CHECK_NEAR(slice(out, "Health"), 100, 1e-9);
    CHECK(slice(out, "OTHER") < 0);
    CHECK(has(out, "LS;IE00B4L5Y983;120"));
    // Issuer rounding is not worth a note.
    const auto rounded = LookThrough::compute(
            "SECTOR", {{"IE00B4L5Y983", 300}},
            LookThrough::parseFetched("FC;IE00B4L5Y983;SECTOR;IT;60.3|FC;IE00B4L5Y983;SECTOR;Health;40"), {});
    CHECK(std::none_of(rounded.begin(), rounded.end(), [](const std::string &l) { return l.rfind("LS;", 0) == 0; }));
    CHECK(LookThrough::regionOf("US") == "NORTH_AMERICA");
    CHECK(LookThrough::regionOf("JP") == "JAPAN");
    CHECK(LookThrough::regionOf("TW") == "ASIA_PACIFIC");
    CHECK(LookThrough::regionOf("BR") == "LATIN_AMERICA");
    CHECK(LookThrough::regionOf("ZA") == "MIDDLE_EAST_AFRICA");
    CHECK(LookThrough::regionOf("AT") == "EUROPE");
    CHECK(LookThrough::regionOf("XX") == "OTHER");
}

static void testFundSplitSheet() {
    SECTION("look-through: the FS sheet kind - validated, listed, saved, deleted");
    BalanceSheet sheet;
    CHECK(sheet.setLine("FS;f1;LU1681043599;COUNTRY;US=70|DE=30"));
    CHECK(!sheet.setLine("FS;f2;LU1681043599;COUNTRY;US=70|DE=40"));    // above 100
    CHECK(!sheet.setLine("FS;f2;LU1681043599;HOLDING;Apple=10"));       // not a split dimension
    CHECK(!sheet.setLine("FS;f2;NOTANISIN;COUNTRY;US=10"));
    CHECK(!sheet.setLine("FS;f2;LU1681043599;COUNTRY;US=0"));
    CHECK(!sheet.setLine("FS;f2;LU1681043599;COUNTRY;=10"));
    CHECK(sheet.listLines("FS", SheetSerde::todayWallClock()) == std::vector<std::string>{"FS;f1;LU1681043599;COUNTRY;US=70|DE=30"});
    CHECK(sheet.getFundSplits().size() == 1 && sheet.getFundSplits()[0].weights.size() == 2);
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(SheetSerde::todayWallClock())) == 0);
    CHECK(copy.getFundSplits().size() == 1 && copy.getFundSplits()[0].dimension == "COUNTRY");
    CHECK(sheet.deleteEntry("FSf1"));
    CHECK(sheet.getFundSplits().empty());
}

static void testLookThroughRawFields() {
    SECTION("look-through: a fetched line with a stray ';' is skipped, not shifted");
    const auto fetched = LookThrough::parseFetched(
            "FC;IE00B4L5Y983;SECTOR;IT;80|FC;IE00B4L5Y983;SECTOR;Real;Estate;20|FC;IE00B4L5Y983;SECTOR;;5");
    CHECK(fetched.size() == 1 && fetched.at("IE00B4L5Y983").at("SECTOR").size() == 1);
    CHECK_NEAR(fetched.at("IE00B4L5Y983").at("SECTOR").at("IT"), 80, 1e-9);
}

static void testLookThroughStockSplit() {
    SECTION("look-through: a sector entered for one stock leaves its country, region and holding");
    const std::map<std::string, double> values = {{"US0378331005", 200}};
    const LookThrough::Compositions manual = {{"US0378331005", {{"SECTOR", {{"IT", 100}}}}}};
    CHECK_NEAR(slice(LookThrough::compute("SECTOR", values, {}, manual), "IT"), 200, 1e-9);
    CHECK_NEAR(slice(LookThrough::compute("COUNTRY", values, {}, manual), "US"), 200, 1e-9);
    CHECK_NEAR(slice(LookThrough::compute("REGION", values, {}, manual), "NORTH_AMERICA"), 200, 1e-9);
    CHECK_NEAR(slice(LookThrough::compute("HOLDING", values, {}, manual), "US0378331005"), 200, 1e-9);
}

static void testLookThroughUnknownFunds() {
    SECTION("look-through: a fund without a split is unknown, a position below zero is no part of the whole");
    // An Irish fund nobody has data for, and a US fund with sectors but no countries: neither is a stock of its country.
    const std::map<std::string, double> values = {{"IE00B4L5Y983", 300}, {"US9229087690", 100}, {"BTC", 100}, {"ETH", -50}};
    const auto fetched = LookThrough::parseFetched("FC;US9229087690;SECTOR;IT;100");
    const auto lines = LookThrough::compute("COUNTRY", values, fetched, {});
    CHECK_NEAR(slice(lines, "UNKNOWN"), 400, 1e-9);
    CHECK_NEAR(slice(lines, "CRYPTO"), 100, 1e-9);
    CHECK(lines.back() == "LTOT;500");
    CHECK(std::count(lines.begin(), lines.end(), "LF;IE00B4L5Y983;300;NONE") == 1);
    CHECK(std::count(lines.begin(), lines.end(), "LF;US9229087690;100;NONE") == 1);
}

void testLookThrough() {
    testLookThroughUnknownFunds();
    testLookThroughRawFields();
    testLookThroughSlices();
    testLookThroughScaling();
    testLookThroughUnpriced();
    testFundSplitSheet();
    testLookThroughStockSplit();
}
