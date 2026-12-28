// Core unit tests: the balance sheet: lines, deemed distributions, net worth, alerts.

#include "test_util.h"
#include <array>

void testBalanceSheet() {
    DataHolder::getInstance().resetForTests();
    SECTION("serde: escape round trip, upsert, delete, validation");
    {
        BalanceSheet sheet;
        // The ';;' inside the label is the single escape-rule case (the
        // unescaped label is "Mort;gage").
        const std::string line = "L;uuid-1;Mort;;gage;150000;3.575;2019-02-01;2049-02-01;899.99";
        CHECK(sheet.setLine(line));
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 0;
        asof.tm_mday = 15;
        auto lines = sheet.listLines("L", asof);
        CHECK(lines.size() == 1);
        // The unescaped label survives the escape round trip inside the line.
        const std::vector<std::string> f = SheetSerde::splitLine(lines[0]);
        CHECK(f.size() == 10);   // 8 fields + "bal" + the balance value
        CHECK(f[2] == "Mort;gage");
        CHECK(f[8] == "bal");
        // The list form round-trips through set as-is (the trailer is
        // recomputed, so the set is an upsert, not an add).
        CHECK(sheet.setLine(lines[0]));
        CHECK(sheet.getLiabilities().size() == 1);

        // Upsert by id: same id, new label -> replaced in place.
        CHECK(sheet.setLine("L;uuid-1;Renovated;150000;3.575;2019-02-01;-;-") );
        CHECK(sheet.getLiabilities().size() == 1);
        CHECK(sheet.getLiabilities()[0].label == "Renovated");
        CHECK(!sheet.getLiabilities()[0].hasEndDate);
        CHECK(sheet.getLiabilities()[0].monthlyPaymentEur == 0.0);

        // A second, distinct entry keeps its stored position.
        CHECK(sheet.setLine("L;uuid-2;Car loan;20000;4.9;2024-05-01;-;-"));
        CHECK(sheet.getLiabilities().size() == 2);
        CHECK(sheet.getLiabilities()[1].id == "uuid-2");

        // Delete: the second entry goes, the first stays.
        CHECK(sheet.deleteEntry("Luuid-2"));
        CHECK(sheet.getLiabilities().size() == 1);
        CHECK(!sheet.deleteEntry("Luuid-2"));   // already gone
        CHECK(!sheet.deleteEntry("Xuuid-1"));   // unknown kind

        // Validation: every rejection leaves the sheet untouched (size 1).
        CHECK(!sheet.setLine("L;u3;X;100;1;2020-01-01;-;-;"));       // 9 fields
        CHECK(!sheet.setLine("L;u3;X;100;1;2020-01-01;-;"));          // trailing empty field
        CHECK(!sheet.setLine("A;u3;X;100;1;2020-01-01;-;-"));         // kind not active
        CHECK(!sheet.setLine("L;u3;X;abc;1;2020-01-01;-;-"));         // rate: not a number
        CHECK(!sheet.setLine("L;u3;X;100;1;2024-02-30;-;-"));         // no such day
        CHECK(!sheet.setLine("L;u3;X;100;1;2020-13-01;-;-"));         // month 13
        CHECK(!sheet.setLine("L;u3;X;100;1;2020-01-01;2019-01-01;-"));  // end before start
        CHECK(!sheet.setLine("L;u3;X;-100;1;2020-01-01;-;-"));        // negative principal
        CHECK(!sheet.setLine("L;u3;X;100;1;2020-01-01;-;1.5e"));      // broken decimal
        CHECK(!sheet.setLine("L;;X;100;1;2020-01-01;-;-"));           // empty id
        CHECK(!sheet.setLine("L;u3;X;100;1;2020-01-01;-;nan"));       // not finite
        CHECK(sheet.getLiabilities().size() == 1);
        CHECK(sheet.getLiabilities()[0].id == "uuid-1");

        // serialize/parse round trip (the v5 section text).
        BalanceSheet other;
        const std::string text = sheet.serialize(asof);
        CHECK(other.parse(text) == 0);
        CHECK(other.getLiabilities().size() == 1);
        CHECK(other.getLiabilities()[0].label == "Renovated");
        CHECK(other.serialize(asof) == text);
    }

    SECTION("balance math: hand-computed amortization fixtures");
    {
        auto tmOf = [](int year, int month, int day) {
            std::tm t{};
            t.tm_year = year - 1900;
            t.tm_mon = month - 1;
            t.tm_mday = day;
            return t;
        };
        // A: standard annuity - P=100000, 4.8%/year (i=0.004), M=600,
        // 36 whole months: 100000*1.004^36 - 600*(1.004^36-1)/0.004.
        Liability a;
        a.principalEur = 100000.0;
        a.annualRatePct = 4.8;
        a.startYear = 2020; a.startMonth = 1; a.startDay = 1;
        a.monthlyPaymentEur = 600.0;
        CHECK_NEAR(a.balanceAsOf(tmOf(2023, 1, 1)), 92272.378308, 1e-3);
        // B: zero rate - P=12000, M=500, 8 months: 12000 - 8*500.
        Liability b;
        b.principalEur = 12000.0;
        b.startYear = 2026; b.startMonth = 1; b.startDay = 1;
        b.monthlyPaymentEur = 500.0;
        CHECK_NEAR(b.balanceAsOf(tmOf(2026, 9, 15)), 8000.0, 1e-9);
        // C: the payoff cap - an overpay settles at 0, never negative.
        Liability c;
        c.principalEur = 1000.0;
        c.startYear = 2026; c.startMonth = 1; c.startDay = 1;
        c.monthlyPaymentEur = 10000.0;
        CHECK_NEAR(c.balanceAsOf(tmOf(2026, 2, 1)), 0.0, 1e-9);
        // D: the end date - 1000, 12%/year (i=0.01), M=80, ending after
        // 11 months: full annuity value AT the end month, 0 past it.
        Liability d;
        d.principalEur = 1000.0;
        d.annualRatePct = 12.0;
        d.startYear = 2020; d.startMonth = 1; d.startDay = 1;
        d.hasEndDate = true;
        d.endYear = 2020; d.endMonth = 12; d.endDay = 1;
        d.monthlyPaymentEur = 80.0;
        CHECK_NEAR(d.balanceAsOf(tmOf(2020, 12, 1)), 190.321573, 1e-3);
        CHECK_NEAR(d.balanceAsOf(tmOf(2021, 1, 1)), 0.0, 1e-9);
        // E: no payment, rate > 0 - pure compounding P(1+i)^n:
        // 100 * 1.01^10.
        Liability e;
        e.principalEur = 100.0;
        e.annualRatePct = 12.0;
        e.startYear = 2020; e.startMonth = 1; e.startDay = 1;
        CHECK_NEAR(e.balanceAsOf(tmOf(2020, 11, 1)), 110.462213, 1e-3);
        // E2: no payment, zero rate - the principal stands.
        Liability e2;
        e2.principalEur = 555.0;
        e2.startYear = 2020; e2.startMonth = 1; e2.startDay = 1;
        CHECK_NEAR(e2.balanceAsOf(tmOf(2020, 6, 1)), 555.0, 1e-9);
        // F: a future start - 0 elapsed months, the full principal.
        Liability f;
        f.principalEur = 321.0;
        f.annualRatePct = 5.0;
        f.startYear = 2030; f.startMonth = 1; f.startDay = 1;
        f.monthlyPaymentEur = 10.0;
        CHECK_NEAR(f.balanceAsOf(tmOf(2026, 1, 1)), 321.0, 1e-9);
    }

    SECTION("assets: serde round trip, sum, category validation");
    {
        BalanceSheet sheet;
        // A ';' in the label + a ';' in the note - the single escape rule.
        const std::string artLine =
                "A;a-1;Art ;;carrying case;ART;12000;2026-11-01T09:30:00;The ;;frame;; is original";
        const std::string houseLine = "A;a-2;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-";
        CHECK(sheet.setLine(artLine));
        CHECK(sheet.setLine(houseLine));
        CHECK(sheet.getAssets().size() == 2);
        CHECK(sheet.getAssets()[0].label == "Art ;carrying case");
        CHECK(sheet.getAssets()[0].note == "The ;frame; is original");
        CHECK(sheet.assetsTotal() == 362000.0);

        // listLines("A") = the stored lines (no trailer - nothing is
        // core-computed for a static value).
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 0;
        asof.tm_mday = 15;
        const std::vector<std::string> lines = sheet.listLines("A", asof);
        CHECK(lines.size() == 2);
        CHECK(lines[0] == artLine);
        CHECK(lines[1] == houseLine);
        // Re-setting a listed line = an idempotent upsert.
        CHECK(sheet.setLine(lines[1]));
        CHECK(sheet.getAssets().size() == 2);

        // Upsert in place: the id keeps its position, the value (and the
        // sum) moves, the user stamp carries through.
        CHECK(sheet.setLine("A;a-2;House (sale pending);REAL_ESTATE;375000;2026-11-17T18:00:00;-"));
        CHECK(sheet.getAssets().size() == 2);
        CHECK(sheet.getAssets()[1].id == "a-2");
        CHECK(sheet.getAssets()[1].valueEur == 375000.0);
        CHECK(sheet.getAssets()[1].updated == "2026-11-17T18:00:00");
        CHECK(sheet.assetsTotal() == 387000.0);

        // Every one of the six tokens parses to its enum and emits back
        // the same token (the core is the vocabulary owner).
        CHECK(sheet.setLine("A;a-3;Bike;VEHICLE;5000;2020-01-01T12:00:00;-"));
        CHECK(sheet.setLine("A;a-4;Stamps;COLLECTIBLE;100;2020-01-01T12:00:00;-"));
        CHECK(sheet.setLine("A;a-5;Gold bars;COMMODITY;10;2020-01-01T12:00:00;-"));
        CHECK(sheet.setLine("A;a-6;Misc;OTHER;0;2020-01-01T12:00:00;-"));
        CHECK(sheet.getAssets().size() == 6);
        const char *tokens[] = {"ART", "REAL_ESTATE", "VEHICLE", "COLLECTIBLE", "COMMODITY", "OTHER"};
        for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); ++i) {
            CHECK(std::string(categoryToken(sheet.getAssets()[i].category)) == tokens[i]);
        }
        CHECK(sheet.assetsTotal() == 392110.0);

        // Validation: bad categories and shapes are rejected, the sheet
        // stays untouched (the serde IS the validator).
        CHECK(!sheet.setLine("A;a-9;X;GOLD;100;2026-01-01T00:00:00;-"));         // unknown category
        CHECK(!sheet.setLine("A;a-9;X;real_estate;100;2026-01-01T00:00:00;-"));   // case-sensitive
        CHECK(!sheet.setLine("A;a-9;X;;100;2026-01-01T00:00:00;-"));              // empty category
        CHECK(!sheet.setLine("A;a-9;X;ART;100;2026-01-01T00:00:00;-;"));          // 8 fields
        CHECK(!sheet.setLine("A;a-9;X;ART;-50;2026-01-01T00:00:00;-"));           // negative value
        CHECK(!sheet.setLine("A;a-9;X;ART;100;2026-02-30T00:00:00;-"));           // no such day
        CHECK(!sheet.setLine("A;a-9;X;ART;100;2026-01-01T25:00:00;-"));           // hour 25
        CHECK(!sheet.setLine("A;a-9;X;ART;100;2026-01-01T00:00;-"));              // short timestamp
        CHECK(sheet.getAssets().size() == 6);

        // Mixed-collection section round trip: L and A lines in one text,
        // dispatched by kind, byte-stable (the section is generic).
        BalanceSheet mixed;
        CHECK(mixed.setLine("L;l-1;Loan;1000;2;2020-01-01;2030-01-01;25"));
        CHECK(mixed.setLine(artLine));
        const std::string section = mixed.serialize(asof);
        BalanceSheet back;
        CHECK(back.parse(section) == 0);
        CHECK(back.getLiabilities().size() == 1);
        CHECK(back.getAssets().size() == 1);
        CHECK(back.assetsTotal() == 12000.0);
        CHECK(back.serialize(asof) == section);

        // Delete is kind-scoped (the app passes "A" + the id).
        CHECK(!sheet.deleteEntry("La-1"));   // the L collection: no such entry
        CHECK(sheet.deleteEntry("Aa-1"));
        CHECK(sheet.getAssets().size() == 5);
        CHECK(!sheet.deleteEntry("Aa-1"));   // already gone
        CHECK(sheet.assetsTotal() == 380110.0);
    }

    SECTION("v5 storage: sheet round trip, v3/v4 upgrade, clearAll preservation");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests_sheet").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // v5 round trip with content: the section text rides the state file
    // byte-exact, clearAll (the import-state reset) does not touch it.
    {
        BalanceSheet sheet;
        CHECK(sheet.setLine("L;a1;Mort;;gage;150000;3.575;2019-02-01;2049-02-01;899.99"));
        CHECK(sheet.setLine("L;a2;Car;20000;4.9;2024-05-01;-;-"));
        // The section is generic over the collections: an asset line
        // rides the same text byte-exact through the save file.
        CHECK(sheet.setLine("A;as-1;House;REAL_ESTATE;350000;2026-11-15T10:00:00;-"));
        CHECK(sheet.setLine("G;g-1;First house;500000;2032-06-30;ASSETS"));
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 0;
        asof.tm_mday = 15;
        const std::string text = sheet.serialize(asof);

        TransactionManager tm;
        tm.setBalanceSheetText(text);
        CHECK(tm.saveData(dir));
        for (const char *name: {"wallets", "state", "cardWallets"}) {
            std::ifstream f(dir + name, std::ios::binary);
            char hb[5] = {};
            f.read(hb, 5);
            CHECK(std::memcmp(hb, "CWCP", 4) == 0);
            CHECK(hb[4] == BinaryUtil::kVersionCurrent);
        }
        // The section is stored as plain text inside the file (the label
        // escaped per the line rule).
        {
            std::ifstream f(dir + "state", std::ios::binary);
            std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            CHECK(raw.find("Mort;;gage") != std::string::npos);
        }

        TransactionManager tm2;
        tm2.loadData(dir);
        CHECK(tm2.getBalanceSheetText() == text);
        // The clearAll preservation IN the transport: the reset wipes the
        // (empty) import state, the sheet section survives it.
        tm2.clearAll();
        CHECK(tm2.getWallets().empty());
        CHECK(tm2.getBalanceSheetText() == text);
        CHECK(tm2.saveData(dir));

        BalanceSheet loaded;
        CHECK(loaded.parse(tm2.getBalanceSheetText()) == 0);
        CHECK(loaded.getLiabilities().size() == 2);
        CHECK(loaded.getLiabilities()[0].label == "Mort;gage");
        CHECK(loaded.getAssets().size() == 1);
        CHECK(loaded.getAssets()[0].valueEur == 350000.0);
        CHECK(loaded.getGoals().size() == 1);
        CHECK(loaded.getGoals()[0].label == "First house");
        CHECK(loaded.getGoals()[0].targetEur == 500000.0);
        CHECK(loaded.serialize(asof) == text);
    }

    // Little-endian byte assembler for the LEGACY v3/v4 stores (their
    // state layout is the current one MINUS the v5 sheet section at the
    // tail; the wallet stores are empty).
    auto assembleLegacyState = [&](uint8_t version) {
        const std::string sub = dir + "legacy" + std::to_string(version) + "/";
        std::filesystem::remove_all(sub);
        std::filesystem::create_directories(sub);
        auto writeHeader = [&version](std::ofstream &f) {
            f.write(BinaryUtil::kMagic, 4);
            f.write(reinterpret_cast<const char *>(&version), 1);
        };
        const int32_t zero = 0;
        {
            std::ofstream f(sub + "wallets", std::ios::binary | std::ios::trunc);
            writeHeader(f);
            f.write(reinterpret_cast<const char *>(&zero), 4);   // 0 wallets
        }
        {
            std::ofstream f(sub + "cardWallets", std::ios::binary | std::ios::trunc);
            writeHeader(f);
            f.write(reinterpret_cast<const char *>(&zero), 4);   // 0 wallets
        }
        {
            std::ofstream f(sub + "state", std::ios::binary | std::ios::trunc);
            writeHeader(f);
            auto push_u8 = [&f](uint8_t v) { f.write(reinterpret_cast<const char *>(&v), 1); };
            auto push_i32 = [&f](int32_t v) { f.write(reinterpret_cast<const char *>(&v), 4); };
            auto push_str = [&f, &push_i32](const std::string &s) {
                const int32_t n = static_cast<int32_t>(s.size());
                f.write(reinterpret_cast<const char *>(&n), 4);
                f.write(s.data(), static_cast<std::streamsize>(n));
            };
            // hasTxData, counters, one currency, no card types, NO section
            push_u8(1);
            push_i32(9);
            push_i32(9);
            push_i32(1);
            push_str("BTC");
            push_i32(0);
        }
        return sub;
    };

    // v3 -> v5 and v4 -> v5: the legacy state reads with the EMPTY sheet
    // (the in-memory upgrade) and re-saves as v5 with the section intact.
    for (const uint8_t legacy: {(uint8_t) BinaryUtil::kVersionV3, (uint8_t) BinaryUtil::kVersionV4}) {
        const std::string legacyDir = assembleLegacyState(legacy);
        TransactionManager tm;
        tm.loadData(legacyDir);
        CHECK(tm.getWallets().empty());       // the empty store read clean
        CHECK(tm.getBalanceSheetText().empty());   // pre-v5: no section
        CHECK(tm.getSaveDir() == legacyDir);   // the loaded dir is the auto-save target
        tm.setBalanceSheetText("L;z1;Legacy sheet;100;0;2020-01-01;-;-");
        CHECK(tm.saveData(legacyDir));
        std::ifstream f(legacyDir + "state", std::ios::binary);
        char hb[5] = {};
        f.read(hb, 5);
        CHECK(hb[4] == BinaryUtil::kVersionCurrent);
        TransactionManager tm2;
        tm2.loadData(legacyDir);
        CHECK(tm2.getBalanceSheetText() == "L;z1;Legacy sheet;100;0;2020-01-01;-;-");
    }

    SECTION("user sheet: the init/restore sequence preserves it (C surface)");
    {
        const std::string saveDir =
                (std::filesystem::temp_directory_path() / "nf_tx_core_tests_sheet_app")
                        .string() + "/";
        std::filesystem::remove_all(saveDir);
        std::filesystem::create_directories(saveDir);

        DataHolder &dh = DataHolder::getInstance();

        // A restore-style cold start: a fresh manager, init finds no store.
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        CHECK(!init("tests.log", std::string()));
        CHECK(!dh.isInitialized());

        // The user adds a liability. The core auto-save is skipped: no
        // store location is known yet (nothing loaded or saved on this
        // core incarnation) - the entry is in memory, the app's regular
        // save (after the next import) persists it.
        const std::string entry = "L;loan-1;Mortgage;150000;3.575;2019-02-01;2049-02-01;899.99";
        CHECK(sheetSet(entry));
        CHECK(sheetList("L").size() == 1);
        CHECK(sheetList("L")[0].find(";Mortgage;") != std::string::npos);
        CHECK(sheetList("L")[0].find(";bal;") != std::string::npos);

        // The Firebase-restore shape: a NEW manager (the init of the next
        // incarnation) + clearAll + the set*Data sequence. The sheet lives
        // in the holder, so every step of it leaves the entry in place.
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        clearAll();
        CHECK(getActiveModes() == 0);
        setWalletData({walletDataXml(1, "BTC", 2.5)});
        setTransactionData({txDataXml(10, "BTC", 2.5)});
        CHECK(getActiveModes() == 1);
        CHECK(sheetList("L").size() == 1);   // survived the whole sequence

        // The goal collection rides the SAME C surface (no new names):
        // set, list, the GP line in the snapshot, delete. The set+delete
        // pair nets to nothing in the auto-saved store behind us.
        CHECK(sheetSet("G;cg-1;Demo;1000;-;ASSETS"));
        CHECK(sheetList("G").size() == 1);
        {
            const std::vector<std::string> gSnap = sheetSnapshot();
            CHECK(gSnap.size() == 2);
            // Cold core: no tracked value at all, zero progress, no
            // crossing (0 < 1).
            CHECK(gSnap[1] == "GP;cg-1;0;1000;0;-");
        }
        CHECK(sheetDelete("Gcg-1"));
        CHECK(sheetList("G").empty());

        // The app's post-import save lands the v5 store: the import state
        // AND the sheet section (the holder injects it right before the
        // write, so the restore sequence above could not lose it).
        CHECK(save(saveDir));
        {
            std::ifstream f(saveDir + "state", std::ios::binary);
            char hb[5] = {};
            f.read(hb, 5);
            CHECK(hb[4] == BinaryUtil::kVersionCurrent);
            std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            CHECK(raw.find("Mortgage") != std::string::npos);
        }

        // Next cold start: a fresh manager loads the store (leg 1) - the
        // import state resets to the saved rows, the sheet comes back
        // from the v5 section.
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        dh.loadData(saveDir);
        CHECK(getActiveModes() == 1);   // the restored import state
        auto lines = sheetList("L");
        CHECK(lines.size() == 1);
        CHECK(lines[0].find(";Mortgage;") != std::string::npos);
        CHECK(dh.getSheet().getLiabilities()[0].principalEur == 150000.0);

        // Edit the entry (upsert) - the core auto-saves to the loaded dir.
        CHECK(sheetSet("L;loan-1;Mortgage (renovated);160000;3.575;2019-02-01;2049-02-01;950.00"));
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        dh.loadData(saveDir);
        CHECK(sheetList("L")[0].find(";Mortgage (renovated);") != std::string::npos);

        // Delete the entry - the section comes back empty on reload.
        CHECK(sheetDelete("Lloan-1"));
        CHECK(sheetList("L").empty());
        CHECK(!sheetDelete("Lloan-1"));   // already gone
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        dh.loadData(saveDir);
        CHECK(sheetList("L").empty());
        CHECK(dh.getSheet().getLiabilities().empty());

        // The delete-all wipe: clearAll keeps the sheet, sheetClear empties
        // it (the manual rows it mirrored go too) and a later save keeps
        // nothing of it.
        CHECK(sheetSet("L;loan-2;Car;9000;4;2024-01-01;2029-01-01;150"));
        CHECK(sheetSet("T;m9;2023-06-01T12:00:00;BUY;BTC;0.5;40;dca"));
        CHECK(!getTransactionsAsStrings().empty());
        clearAll();
        CHECK(sheetList("L").size() == 1);
        sheetClear();
        CHECK(sheetList("L").empty());
        CHECK(sheetList("T").empty());
        CHECK(getTransactionsAsStrings().empty());
        CHECK(save(saveDir));
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        dh.loadData(saveDir);
        CHECK(sheetList("L").empty());

        // A never-ready manager again.
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        CHECK(!dh.isInitialized());

        // The snapshot on that cold core: empty sheet, no priced wallets
        // - exactly the zero line (the UI hides it; never an error).
        CHECK(sheetSnapshot().front() == "NW;0;0;0;0");
    }

    SECTION("snapshot: the net-worth contract (the NW line)");
    {
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 0;
        asof.tm_mday = 15;

        // 1. Empty sheet, no tracked value: the zero snapshot (EXACTLY
        // the line the screen shows before any entry exists).
        BalanceSheet empty;
        const std::vector<std::string> zero = empty.snapshot(0.0, asof);
        CHECK(zero.size() == 1);
        CHECK(zero[0] == "NW;0;0;0;0");

        // 2. Hand-computable: one annuity at n=12 (P=100000, 4.8% p.a.
        // -> i=0.004, M=800: 100000*1.004^12 - 800*(1.004^12-1)/0.004
        // = 95092.97925) + a zero-rate one at n=6 (12000 - 6*500 = 9000),
        // two assets (355000), the tracked value injected by the caller.
        BalanceSheet sheet;
        CHECK(sheet.setLine("L;n-1;Mortgage;100000;4.8;2025-01-01;-;800"));
        CHECK(sheet.setLine("L;n-2;Car;12000;0;2025-07-01;-;500"));
        CHECK(sheet.setLine("A;n-3;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-"));
        CHECK(sheet.setLine("A;n-4;Bike;VEHICLE;5000;2020-01-01T12:00:00;-"));
        const std::vector<std::string> snap = sheet.snapshot(1234.56, asof);
        CHECK(snap.size() == 1);
        CHECK(snap[0] == "NW;1234.56;355000;104092.9792;252141.5808");

        // 3. Net worth SIGNED: debts above assets stay negative (never
        // clamped like the non-negative line fields). A future start
        // keeps the balance the full principal for this asOf, so the
        // figure is determinate on the wall clock.
        BalanceSheet underwater;
        CHECK(underwater.setLine("L;z-1;Future;2500;0;2035-01-01;-;-"));
        CHECK(underwater.setLine("A;z-2;Books;ART;500;2020-01-01T12:00:00;-"));
        const std::vector<std::string> neg = underwater.snapshot(0.0, asof);
        CHECK(neg.size() == 1);
        CHECK(neg[0] == "NW;0;500;2500;-2000");

        // 4. A NEGATIVE tracked value (the internal EUR buffer can run
        // below zero - fiat spent above the tracked deposits - and so
        // can a wallet): the field stays signed end-to-end, and the net
        // sees the true value, not the clamped one.
        BalanceSheet negTracked;
        CHECK(negTracked.setLine("L;t-1;Future;2500;0;2035-01-01;-;-"));
        const std::vector<std::string> negT = negTracked.snapshot(-44.05, asof);
        CHECK(negT.size() == 1);
        CHECK(negT[0] == "NW;-44.05;0;2500;-2544.05");
    }

    SECTION("goals: serde (the G line) + metric vocabulary");
    {
        BalanceSheet sheet;
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 0;
        asof.tm_mday = 15;
        // The full valid shape: with/without date, an escaped label, and
        // the degenerate target 0 (legal, the marker comes from the GP).
        CHECK(sheet.setLine("G;g1;Bike;1000;-;ASSETS"));
        CHECK(sheet.setLine("G;g2;First house;350000;2030-12-31;ASSETS"));
        CHECK(sheet.setLine("G;g3;Mort;;gage free;1234560;2035-01-01;NET_WORTH"));
        CHECK(sheet.setLine("G;g4;Open goal;0;-;NET_WORTH"));
        auto lines = sheet.listLines("G", asof);
        CHECK(lines.size() == 4);
        CHECK(lines[0] == "G;g1;Bike;1000;-;ASSETS");
        CHECK(lines[1] == "G;g2;First house;350000;2030-12-31;ASSETS");
        CHECK(lines[2] == "G;g3;Mort;;gage free;1234560;2035-01-01;NET_WORTH");
        CHECK(lines[3] == "G;g4;Open goal;0;-;NET_WORTH");
        CHECK(sheet.getGoals()[2].label == "Mort;gage free");
        CHECK(sheet.getGoals()[1].hasTargetDate);
        CHECK(sheet.getGoals()[1].targetDate == "2030-12-31");
        CHECK(!sheet.getGoals()[0].hasTargetDate);

        // Upsert keeps the position; delete is kind-scoped; a second
        // delete on the same id is false.
        CHECK(sheet.setLine("G;g1;New bike;2000;2031-06-30;ASSETS"));
        CHECK(sheet.listLines("G", asof).size() == 4);
        CHECK(sheet.listLines("G", asof)[0] == "G;g1;New bike;2000;2031-06-30;ASSETS");
        CHECK(sheet.deleteEntry("Gg3"));
        CHECK(sheet.listLines("G", asof).size() == 3);
        CHECK(!sheet.deleteEntry("Gg3"));

        // The serde IS the validator: a rejected line leaves the sheet
        // untouched (bad metric, negative target, impossible date, bad
        // number, wrong field count).
        const size_t before = sheet.getGoals().size();
        CHECK(!sheet.setLine("G;g9;Bad metric;1000;-;CRYPTO"));
        CHECK(!sheet.setLine("G;g9;Negative target;-5;-;ASSETS"));
        CHECK(!sheet.setLine("G;g9;Bad date;1000;2026-1-01;ASSETS"));
        CHECK(!sheet.setLine("G;g9;Impossible day;1000;2026-02-30;ASSETS"));
        CHECK(!sheet.setLine("G;g9;Not a number;many;2035-01-01;ASSETS"));
        CHECK(!sheet.setLine("G;g9;Too few;1000;ASSETS"));
        CHECK(sheet.getGoals().size() == before);

        // parse dispatch: a bad G line is rejected + counted, the good
        // lines (all three kinds) still load.
        BalanceSheet mixed;
        const size_t rejected = mixed.parse(
                "G;m1;Good;1000;-;ASSETS\n"
                "G;m2;Bad metric;1000;-;NOPE\n"
                "A;m3;Car;VEHICLE;100;2026-01-01T00:00:00;-\n"
                "L;m4;Loan;100;0;2020-01-01;-;10");
        CHECK(rejected == 1);
        CHECK(mixed.getGoals().size() == 1);
        CHECK(mixed.getAssets().size() == 1);
        CHECK(mixed.getLiabilities().size() == 1);
    }

    SECTION("goals: the GP progress lines (hand fixtures)");
    {
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 0;
        asof.tm_mday = 15;

        // The same sheet shape as the NW fixture: one hand-computed
        // annuity (n = 12: 100000*1.004^12 - 800*(1.004^12-1)/0.004 =
        // 95092.97925), the injected tracked value 1234.56, so net =
        // 1234.56 - 95092.97925 = -93858.41925 (SIGNED).
        BalanceSheet sheet;
        CHECK(sheet.setLine("L;gl-1;Mortgage;100000;4.8;2025-01-01;-;800"));
        CHECK(sheet.setLine("G;p1;Bike;1000;-;ASSETS"));
        CHECK(sheet.setLine("G;p2;Car fund;2500;-;ASSETS"));
        CHECK(sheet.setLine("G;p3;Solvency;100000;-;NET_WORTH"));
        CHECK(sheet.setLine("G;p4;Open goal;0;-;ASSETS"));

        const std::vector<std::string> snap = sheet.snapshot(1234.56, asof);
        CHECK(snap.size() == 5);   // the NW line + one GP line per goal
        CHECK(snap[0] == "NW;1234.56;0;95092.97925;-93858.41925");
        // 1. REACHED: 1234.56 / 1000 = 1.23456 >= 1.
        CHECK(snap[1] == "GP;p1;1234.56;1000;1.23456;reached");
        // 2. UNREACHED: 1234.56 / 2500 = 0.493824 (0 <= p < 1).
        CHECK(snap[2] == "GP;p2;1234.56;2500;0.493824;-");
        // 3. THE METRIC SELECTION on the same sheet: NET_WORTH reads the
        //    net field (SIGNED), ASSETS read the tracked field above -
        //    -93858.41925 / 100000 = -0.9385841925, no crossing.
        CHECK(snap[3] == "GP;p3;-93858.41925;100000;-0.9385841925;-");
        // 4. THE DEGENERATE target (0): the insufficient marker, the core
        //    never divides, no crossing either.
        CHECK(snap[4] == "GP;p4;1234.56;0;-;-");

        // The GP lines come AFTER the NW line, in stored goal order -
        // dispatch is on the kind prefix, never the index.
        CHECK(snap[1].rfind("GP;", 0) == 0);
        CHECK(snap[4].rfind("GP;p4;", 0) == 0);
    }
    std::filesystem::remove_all(dir);
}

// The net-worth snapshot on the PRICED core state: the buffer-inclusion
// semantic (the internal EUR cash buffer counts toward the tracked
// value, unlike every card/donut aggregate) is asserted BY CONSTRUCTION
// - the same priced state the card totals show, plus the buffer.
void testDeemedLines() {
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 0;
    asof.tm_mday = 15;

    SECTION("deemed distributions: serde (the DD line) + validation");
    {
        BalanceSheet sheet;
        CHECK(sheet.setLine("DD;d1;2023;IE00B4L5Y983;12.5"));
        CHECK(sheet.setLine("DD;d2;2024;LU1681043599;0"));
        CHECK(!sheet.setLine("DD;b1;23;IE00B4L5Y983;1"));
        CHECK(!sheet.setLine("DD;b2;2023;IE00B4L5Y98X;1"));
        CHECK(!sheet.setLine("DD;b3;2023;IE00B4L5Y983;-1"));
        CHECK(!sheet.setLine("DD;b4;2023x;IE00B4L5Y983;1"));
        CHECK(!sheet.setLine("DD;b5;2023;IE00B4L5Y983"));
        CHECK(sheet.setLine("DD;d1;2023;IE00B4L5Y983;14"));   // upsert
        const std::vector<std::string> want{"DD;d1;2023;IE00B4L5Y983;14", "DD;d2;2024;LU1681043599;0"};
        CHECK(sheet.listLines("DD", asof) == want);
        BalanceSheet loaded;
        CHECK(loaded.parse(sheet.serialize(asof)) == 0);
        CHECK(loaded.getDeemed().size() == 2 && loaded.getDeemed()[0].eur == 14.0);
        CHECK(sheet.deleteEntry("DDd2"));
        CHECK(!sheet.deleteEntry("DDd2"));
        CHECK(sheet.getDeemed().size() == 1);
    }
}

void testTaxPriceLines() {
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 0;
    asof.tm_mday = 15;

    SECTION("tax prices: serde (the TP line) + validation");
    {
        BalanceSheet sheet;
        CHECK(sheet.setLine("TP;PX-BTC-2021-05-01;PX;BTC;2021-05-01;48000.5"));
        CHECK(sheet.setLine("TP;FX-USD-2022-01-03;FX;USD;2022-01-03;0.88"));
        CHECK(!sheet.setLine("TP;b1;PX;BTC;2021-05-01;0"));            // 0 = the missing price itself
        CHECK(!sheet.setLine("TP;b2;PX;BTC;2021-05-01;-1"));
        CHECK(!sheet.setLine("TP;b3;XX;BTC;2021-05-01;1"));            // PX or FX only
        CHECK(!sheet.setLine("TP;b4;PX;BTC;2021-13-01;1"));
        CHECK(!sheet.setLine("TP;b5;PX;;2021-05-01;1"));
        CHECK(!sheet.setLine("TP;b6;PX;BTC;2021-05-01"));
        CHECK(!sheet.setLine("TP;b.7;PX;BTC;2021-05-01;1"));           // id: letters, digits, '-'
        CHECK(sheet.setLine("TP;PX-BTC-2021-05-01;PX;BTC;2021-05-01;47000"));   // upsert
        const std::vector<std::string> want{"TP;PX-BTC-2021-05-01;PX;BTC;2021-05-01;47000",
                                            "TP;FX-USD-2022-01-03;FX;USD;2022-01-03;0.88"};
        CHECK(sheet.listLines("TP", asof) == want);
        BalanceSheet loaded;
        CHECK(loaded.parse(sheet.serialize(asof)) == 0);
        CHECK(loaded.getTaxPrices().size() == 2 && loaded.getTaxPrices()[0].eur == 47000.0);
        CHECK(loaded.getTaxPrices()[1].kind == "FX" && loaded.getTaxPrices()[1].day == "2022-01-03");
        CHECK(sheet.deleteEntry("TPFX-USD-2022-01-03"));
        CHECK(!sheet.deleteEntry("TPFX-USD-2022-01-03"));
        CHECK(sheet.getTaxPrices().size() == 1);
        // A manual line ("T") is not taken for a tax price, nor the reverse.
        CHECK(!sheet.deleteEntry("TPX-BTC-2021-05-01"));
    }

    SECTION("received transfers: serde (the GI line) + validation");
    {
        BalanceSheet sheet;
        CHECK(sheet.setLine("GI;r1;ETH;2024-02-02 10:00;0.25;INCOME;-;-"));
        CHECK(sheet.setLine("GI;r2;BTC;2024-03-01 09:30;0.01;GIFT;150.5;2020-06-01"));
        CHECK(sheet.setLine("GI;r3;BTC;2024-03-02 09:30;0.02;GIFT;-;-"));
        CHECK(!sheet.setLine("GI;b1;ETH;2024-02-02 10:00;0.25;INCOME;10;2020-01-01"));  // a cost only on a gift
        CHECK(!sheet.setLine("GI;b2;ETH;2024-02-02 10:00;0.25;GIFT;10;-"));             // both or neither
        CHECK(!sheet.setLine("GI;b3;ETH;2024-02-02 10:00;0;GIFT;-;-"));
        CHECK(!sheet.setLine("GI;b4;ETH;2024-02-02;0.25;GIFT;-;-"));                    // the minute is required
        CHECK(!sheet.setLine("GI;b5;ETH;2024-02-02 24:00;0.25;GIFT;-;-"));
        CHECK(!sheet.setLine("GI;b6;ETH;2024-02-02 10:00;0.25;LOAN;-;-"));
        CHECK(!sheet.setLine("GI;b7;ETH;2024-02-02 10:00;0.25;GIFT;-1;2020-01-01"));
        CHECK(sheet.setLine("GI;r1;ETH;2024-02-02 10:00;0.25;GIFT;-;-"));                // upsert
        CHECK(sheet.listLines("GI", asof).size() == 3);
        CHECK(sheet.listLines("GI", asof)[0] == "GI;r1;ETH;2024-02-02 10:00;0.25;GIFT;-;-");
        BalanceSheet loaded;
        CHECK(loaded.parse(sheet.serialize(asof)) == 0);
        CHECK(loaded.getReceivedMarks().size() == 3);
        CHECK(loaded.getReceivedMarks()[1].basisEur == 150.5 && loaded.getReceivedMarks()[1].acqDay == "2020-06-01");
        // "GI" is matched before the goal kind "G".
        CHECK(sheet.setLine("G;Ir2;Goal;1000;-;ASSETS"));
        CHECK(sheet.deleteEntry("GIr2"));
        CHECK(sheet.getReceivedMarks().size() == 2);
        CHECK(sheet.listLines("G", asof).size() == 1);
    }
}

void testRetiredStockLines() {
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 0;
    asof.tm_mday = 15;

    SECTION("stocks: the retired S line is refused and dropped from an old save");
    {
        BalanceSheet sheet;
        CHECK(!sheet.setLine("S;s1;AAPL;Apple;1.5;250;2024-03-01"));
        CHECK(!sheet.deleteEntry("Ss1"));
        CHECK(sheet.listLines("S", asof).empty());

        // An old save: the stock lines go, the rest loads, nothing counts as rejected.
        BalanceSheet loaded;
        CHECK(loaded.parse("S;s1;AAPL;Apple;1.5;250;2024-03-01;val;300\n"
                           "A;a1;Car;VEHICLE;5000;2025-01-01T12:00:00;-") == 0);
        CHECK(loaded.serialize(asof) == "A;a1;Car;VEHICLE;5000;2025-01-01T12:00:00;-");
        CHECK(loaded.snapshot(100.0, asof)[0] == "NW;100;5000;0;5100");
    }
}

void testNetWorthSnapshot() {
    SECTION("snapshot on the priced core state: buffer included (by construction)");
    {
        // 1000 EUR in, 600 EUR spent on 0.006 BTC: the inner EUR cash
        // buffer sits at 400 next to the crypto position.
        std::vector<std::string> data{
                blockPitHeader(),
                bpLine("01.01.2026 21:30:23", "Bitpanda", "Non-Taxable In", "", "", "EUR", "1000"),
                bpLine("02.01.2026 21:30:23", "Bitpanda", "Trade", "EUR", "600", "BTC", "0.006")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 400.0, 1e-9);
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), 0.006, 1e-12);

        const auto &curs = tm->getCurrencies();
        std::vector<double> prices(curs.size(), 0.0);
        for (size_t i = 0; i < curs.size(); i++) {
            if (curs[i] == "BTC") prices[i] = 5000.0;   // 0.006 BTC = 30 EUR
            // EUR MUST be injected explicitly: a cached 0.0 is a "no
            // price" answer that beats the static fiat 1.0 fallback,
            // and would zero the buffer out of the value.
            if (curs[i] == "EUR") prices[i] = 1.0;
        }
        tm->setPrices(prices);
        tm->calculateWalletBalances();

        // The card total (EUR excluded, the D4 scope) and the tracked
        // value the snapshot injects (the buffer IN).
        CHECK_NEAR(tm->getTotalValueOfAssets(), 30.0, 1e-9);
        CHECK_NEAR(tm->getTotalValueOfAssetsIncludingBuffer(), 430.0, 1e-9);

        // The anchoring identity: the last "value" point of the daily
        // series IS the card total (telescoping by construction) - the
        // snapshot's tracked value is that figure plus the buffer.
        double lastValue = 0.0;
        for (const auto &row: tm->getDailySeries()) {
            if (row.rfind("value;", 0) == 0) {
                lastValue = std::stod(row.substr(row.rfind(';') + 1));
            }
        }
        CHECK_NEAR(lastValue, tm->getTotalValueOfAssets(), 1e-6);

        BalanceSheet sheet;
        CHECK(sheet.setLine("A;h-1;House;REAL_ESTATE;200000;2026-01-01T12:00:00;-"));
        const std::vector<std::string> snap = sheet.snapshot(
                tm->getTotalValueOfAssetsIncludingBuffer(), SheetSerde::todayWallClock());
        CHECK(snap.size() == 1);
        CHECK(snap[0] == "NW;430;200000;0;200430");

        // The same state WITHOUT the buffer in the injection: the old
        // card-scope figure (what a D4-scoped display would show).
        const std::vector<std::string> cardScope = sheet.snapshot(
                tm->getTotalValueOfAssets(), SheetSerde::todayWallClock());
        CHECK(cardScope[0] == "NW;30;200000;0;200030");
    }

    SECTION("snapshot: a negative buffer (EUR spent, never deposited) counts as 0");
    {
        // 600 EUR spent with no EUR in: the buffer sits at -600, which is
        // money from outside the export, not a debt.
        std::vector<std::string> data{
                blockPitHeader(),
                bpLine("02.01.2026 21:30:23", "Bitpanda", "Trade", "EUR", "600", "BTC", "0.006")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), -600.0, 1e-9);

        const auto &curs = tm->getCurrencies();
        std::vector<double> prices(curs.size(), 0.0);
        for (size_t i = 0; i < curs.size(); i++) {
            if (curs[i] == "BTC") prices[i] = 5000.0;
            if (curs[i] == "EUR") prices[i] = 1.0;
        }
        tm->setPrices(prices);
        tm->calculateWalletBalances();

        CHECK_NEAR(tm->getTotalValueOfAssets(), 30.0, 1e-9);
        CHECK_NEAR(tm->getTotalValueOfAssetsIncludingBuffer(), 30.0, 1e-9);
    }

    SECTION("snapshot: USD below zero counts as 0 too, above zero at its rate");
    for (const bool deposited: {false, true}) {
        std::vector<std::string> data{blockPitHeader()};
        if (deposited)
            data.push_back(bpLine("01.01.2026 10:00:00", "Kraken", "Deposit", "", "", "USD", "11000"));
        data.push_back(bpLine("02.01.2026 21:30:23", "Kraken", "Trade", "USD", "10000", "BTC", "0.2"));
        auto tm = buildTmFromBlockPitLines(data);
        // A cash wallet is among the priced currencies only after a first pass.
        tm->calculateWalletBalances();
        const auto &curs = tm->getCurrencies();
        std::vector<double> prices(curs.size(), 0.0);
        for (size_t i = 0; i < curs.size(); i++) prices[i] = curs[i] == "BTC" ? 60000.0 : curs[i] == "USD" ? 0.9 : 1.0;
        tm->setPrices(prices);
        tm->calculateWalletBalances();
        CHECK_NEAR(static_cast<double>(tm->getWallets().at("USD").getBalance()), deposited ? 1000.0 : -10000.0, 1e-9);
        CHECK_NEAR(tm->getTotalValueOfAssetsIncludingBuffer(), deposited ? 12900.0 : 12000.0, 1e-6);
        const auto values = tm->getWalletValues();
        CHECK(values.count("USD") == (deposited ? 1u : 0u));
    }
}

// ---------------------------------------------------------- alert tests ---
//
// The edge-triggered alert state machine (the latched crossing
// automaton, core-owned): fixtures pin each semantic - the crossing up
// and down, the latch (no re-fire), the re-arm by price swing, the
// first-true-fires-once rule, the user-edit re-arm, the skipped symbol
// no longer held, the goal swing (auto re-arm), the degenerate target,
// the serde round trip, and the C surface with the auto-save latch
// surviving an incarnation.
void testAlerts() {
    DataHolder::getInstance().resetForTests();
    SECTION("alerts: serde (the AL line) + the GA latch line");
    {
        BalanceSheet sheet;
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 2;
        asof.tm_mday = 1;

        // The full valid shape: unfired + fired (the stamp is part of
        // the line), upsert keeps the position, delete is kind-scoped.
        CHECK(sheet.setLine("AL;a1;BTC;ABOVE;60000;0;-"));
        CHECK(sheet.setLine("AL;a2;ETH;BELOW;3000;1;2026-03-01T10:00:00"));
        auto lines = sheet.listLines("AL", asof);
        CHECK(lines.size() == 2);
        CHECK(lines[0] == "AL;a1;BTC;ABOVE;60000;0;-");
        CHECK(lines[1] == "AL;a2;ETH;BELOW;3000;1;2026-03-01T10:00:00");
        CHECK(sheet.setLine("AL;a1;BTC;ABOVE;55000;0;-"));   // upsert = the user edit (re-arm)
        CHECK(sheet.listLines("AL", asof)[0] == "AL;a1;BTC;ABOVE;55000;0;-");
        CHECK(sheet.deleteEntry("ALa2"));
        CHECK(sheet.listLines("AL", asof).size() == 1);
        CHECK(!sheet.deleteEntry("ALa2"));

        // The serde IS the validator (a rejected line leaves the sheet
        // untouched): bad direction, bad symbol, negative / non-numeric
        // threshold, field underflow, bad fired token, and the latch
        // invariant BOTH ways (fired needs its stamp, unfired needs "-").
        const size_t before = sheet.getPriceAlerts().size();
        CHECK(!sheet.setLine("AL;a9;BTC;SIDEWAYS;1;0;-"));
        CHECK(!sheet.setLine("AL;a9;B TC;ABOVE;1;0;-"));
        CHECK(!sheet.setLine("AL;a9;;ABOVE;1;0;-"));
        CHECK(!sheet.setLine("AL;a9;BTC;ABOVE;-1;0;-"));
        CHECK(!sheet.setLine("AL;a9;BTC;ABOVE;many;0;-"));
        CHECK(!sheet.setLine("AL;a9;BTC;ABOVE;1;0"));
        CHECK(!sheet.setLine("AL;a9;BTC;ABOVE;1;2;-"));
        CHECK(!sheet.setLine("AL;a9;BTC;ABOVE;1;1;-"));
        CHECK(!sheet.setLine("AL;a9;BTC;ABOVE;1;0;not-a-stamp"));
        CHECK(sheet.getPriceAlerts().size() == before);

        // The GA line is core-owned state: setLine rejects it (the user
        // cannot edit latches directly), serialize/parse round-trip it.
        CHECK(!sheet.setLine("GA;g1;1;2026-03-01T10:00:00"));
        CHECK(sheet.setLine("G;g1;Fund;100;-;ASSETS"));
        CHECK(sheet.setLine("AL;a3;BTC;ABOVE;1;0;-"));
        {
            std::map<std::string, double> held{{"BTC", 150.0}};
            auto current = [&](const std::string &s, double &p) {
                auto it = held.find(s);
                if (it == held.end()) return false;
                p = it->second;
                return true;
            };
            bool changed = false;
            const auto fired = sheet.alertCheck(150.0, current, asof, changed);
            CHECK(fired.size() == 2);   // the alert (150 > 1) + the goal (150 >= 100)
            CHECK(fired[0] == "FIRED;PRICE;a3;BTC;ABOVE;1;150");
            CHECK(fired[1] == "FIRED;GOAL;g1;Fund;ASSETS;150;100");
            CHECK(changed);
        }
        CHECK(sheet.listLines("AL", asof)[1] ==
              "AL;a3;BTC;ABOVE;1;1;2026-03-01T00:00:00");
        {
            // The fired state persists as lines: the AL latch in place,
            // the goal latch as the GA line (the asOf of the firing pass).
            const std::string text = sheet.serialize(asof);
            CHECK(text.find("GA;g1;1;2026-03-01T00:00:00") != std::string::npos);
            BalanceSheet back;
            CHECK(back.parse(text) == 0);
            CHECK(back.getPriceAlerts().size() == 2);
            CHECK(back.getPriceAlerts()[1].fired);
            CHECK(back.getPriceAlerts()[1].firedIso == "2026-03-01T00:00:00");
            CHECK(back.getGoalLatches().size() == 1);
            CHECK(back.getGoalLatches().at("g1").firedIso == "2026-03-01T00:00:00");
        }
        // The disarm drops the GA line (only the FIRED state is
        // represented; absence = disarmed).
        {
            auto noPrice = [](const std::string &, double &) { return false; };
            bool changed = false;
            const auto fired = sheet.alertCheck(50.0, noPrice, asof, changed);
            CHECK(fired.empty());
            CHECK(changed);   // the goal disarm (50 < 100)
            CHECK(sheet.getGoalLatches().empty());
            CHECK(sheet.serialize(asof).find("GA;") == std::string::npos);
        }
        // An orphan GA line (a hand-edited store) is pruned by the next
        // check and counts as a state change.
        {
            BalanceSheet orphan;
            CHECK(orphan.parse("GA;ghost;1;2026-03-01T00:00:00") == 0);
            CHECK(orphan.getGoalLatches().count("ghost") == 1);
            auto noPrice = [](const std::string &, double &) { return false; };
            bool changed = false;
            const auto fired = orphan.alertCheck(0.0, noPrice, asof, changed);
            CHECK(fired.empty());
            CHECK(changed);
            CHECK(orphan.getGoalLatches().empty());
        }
    }

    SECTION("alerts: the latched crossing automaton (hand fixtures)");
    {
        std::tm asof{};
        asof.tm_year = 2026 - 1900;
        asof.tm_mon = 2;
        asof.tm_mday = 2;
        asof.tm_hour = 10;
        asof.tm_min = 30;
        asof.tm_sec = 0;
        const std::string iso = "2026-03-02T10:30:00";

        // 1. THE CROSSING UP + the latch: no fire below the threshold,
        //    one fire on the crossing, silence afterwards (the latch).
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("AL;p1;BTC;ABOVE;100;0;-"));
            std::map<std::string, double> prices{{"BTC", 90.0}};
            auto current = [&](const std::string &s, double &p) {
                auto it = prices.find(s);
                if (it == prices.end()) return false;
                p = it->second;
                return true;
            };
            bool changed = true;
            CHECK(sheet.alertCheck(0.0, current, asof, changed).empty());
            CHECK(!changed);
            CHECK(sheet.listLines("AL", asof)[0] == "AL;p1;BTC;ABOVE;100;0;-");
            prices["BTC"] = 120.0;
            changed = false;
            auto fired = sheet.alertCheck(0.0, current, asof, changed);
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;PRICE;p1;BTC;ABOVE;100;120");
            CHECK(changed);
            CHECK(sheet.listLines("AL", asof)[0] == "AL;p1;BTC;ABOVE;100;1;" + iso);
            fired = sheet.alertCheck(0.0, current, asof, changed);
            CHECK(fired.empty());   // latched: the level stays true, no re-fire
            CHECK(!changed);
        }

        // 2. THE CROSSING DOWN + the boundary: sitting exactly ON the
        //    threshold is neither above nor below - here it disarms.
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("AL;p2;ETH;BELOW;200;0;-"));
            std::map<std::string, double> prices{{"ETH", 220.0}};
            auto current = [&](const std::string &s, double &p) {
                auto it = prices.find(s);
                if (it == prices.end()) return false;
                p = it->second;
                return true;
            };
            bool changed = true;
            CHECK(sheet.alertCheck(0.0, current, asof, changed).empty());
            prices["ETH"] = 180.0;
            auto fired = sheet.alertCheck(0.0, current, asof, changed);
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;PRICE;p2;ETH;BELOW;200;180");
            prices["ETH"] = 200.0;
            changed = false;
            fired = sheet.alertCheck(0.0, current, asof, changed);
            CHECK(fired.empty());
            CHECK(changed);   // 200 is not < 200: the 180 latch disarms
            CHECK(sheet.listLines("AL", asof)[0] == "AL;p2;ETH;BELOW;200;0;-");
        }

        // 3. RE-ARM by price swing: the fired alert disarms on the way
        //    out and fires AGAIN (a fresh stamp) on the way back in.
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("AL;p1;BTC;ABOVE;100;1;2026-03-01T00:00:00"));
            std::map<std::string, double> prices{{"BTC", 90.0}};
            auto current = [&](const std::string &s, double &p) {
                auto it = prices.find(s);
                if (it == prices.end()) return false;
                p = it->second;
                return true;
            };
            bool changed = false;
            CHECK(sheet.alertCheck(0.0, current, asof, changed).empty());
            CHECK(changed);   // the disarm
            CHECK(sheet.listLines("AL", asof)[0] == "AL;p1;BTC;ABOVE;100;0;-");
            std::tm asof2{};
            asof2.tm_year = 2026 - 1900;
            asof2.tm_mon = 2;
            asof2.tm_mday = 2;
            asof2.tm_hour = 11;
            prices["BTC"] = 130.0;
            changed = false;
            auto fired = sheet.alertCheck(0.0, current, asof2, changed);
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;PRICE;p1;BTC;ABOVE;100;130");
            CHECK(changed);
            CHECK(sheet.listLines("AL", asof)[0] == "AL;p1;BTC;ABOVE;100;1;2026-03-02T11:00:00");
        }

        // 4. FIRST-TRUE FIRES ONCE: an alert whose condition is already
        //    true at creation fires on the very first pass (the
        //    latched first-true rule - the rejected crossings-only
        //    alternative would never fire it).
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("AL;p3;BTC;ABOVE;50;0;-"));   // created at 120 > 50
            std::map<std::string, double> prices{{"BTC", 120.0}};
            auto current = [&](const std::string &s, double &p) {
                auto it = prices.find(s);
                if (it == prices.end()) return false;
                p = it->second;
                return true;
            };
            bool changed = false;
            auto fired = sheet.alertCheck(0.0, current, asof, changed);
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;PRICE;p3;BTC;ABOVE;50;120");
            CHECK(changed);
            CHECK(sheet.alertCheck(0.0, current, asof, changed).empty());
        }

        // 5. THE USER-EDIT RESET: a fired alert re-built by the UI with
        //    fired = 0 re-arms deliberately and fires again on the next
        //    pass (the condition still true).
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("AL;p4;ETH;BELOW;200;1;2026-03-01T09:00:00"));
            std::map<std::string, double> prices{{"ETH", 180.0}};
            auto current = [&](const std::string &s, double &p) {
                auto it = prices.find(s);
                if (it == prices.end()) return false;
                p = it->second;
                return true;
            };
            bool changed = false;
            CHECK(sheet.alertCheck(0.0, current, asof, changed).empty());   // latched
            CHECK(!changed);
            CHECK(sheet.setLine("AL;p4;ETH;BELOW;200;0;-"));   // the edit re-arms
            auto fired = sheet.alertCheck(0.0, current, asof, changed);
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;PRICE;p4;ETH;BELOW;200;180");
            CHECK(changed);
        }

        // 6. THE SYMBOL NO LONGER HELD: no current price -> skipped
        //    ENTIRELY (neither fire nor disarm, the state is untouched -
        //    no zombie notifications, no invented "last price").
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("AL;p5;XRP;ABOVE;1;1;2026-03-01T00:00:00"));
            auto noPrice = [](const std::string &, double &) { return false; };
            bool changed = true;
            CHECK(sheet.alertCheck(0.0, noPrice, asof, changed).empty());
            CHECK(!changed);
            CHECK(sheet.listLines("AL", asof)[0] == "AL;p5;XRP;ABOVE;1;1;2026-03-01T00:00:00");
        }

        // 7. THE GOAL ACHIEVED: the snapshot's GP condition on the goal
        //    metric - fires once at 100 %+, re-arms automatically when
        //    the progress drops below 1 (a goal can swing), fires again
        //    on the way back up. No user edit is involved.
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("G;g1;Fund;100;-;ASSETS"));
            auto noPrice = [](const std::string &, double &) { return false; };
            bool changed = false;
            auto fired = sheet.alertCheck(150.0, noPrice, asof, changed);   // 150% progress
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;GOAL;g1;Fund;ASSETS;150;100");
            CHECK(changed);
            CHECK(sheet.alertCheck(150.0, noPrice, asof, changed).empty());   // latched
            changed = false;
            CHECK(sheet.alertCheck(90.0, noPrice, asof, changed).empty());    // 90%: the auto re-arm
            CHECK(changed);
            CHECK(sheet.getGoalLatches().empty());
            fired = sheet.alertCheck(120.0, noPrice, asof, changed);         // 120% again
            CHECK(fired.size() == 1);
            CHECK(fired[0] == "FIRED;GOAL;g1;Fund;ASSETS;120;100");
            CHECK(changed);
        }

        // 8. THE DEGENERATE GOAL: a zero target has no crossing and no
        //    latch (the core never divides by it, GP marker aside).
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("G;g2;None;0;-;ASSETS"));
            auto noPrice = [](const std::string &, double &) { return false; };
            bool changed = true;
            CHECK(sheet.alertCheck(150.0, noPrice, asof, changed).empty());
            CHECK(!changed);
            CHECK(sheet.getGoalLatches().empty());
        }

        // 9. DELETING A GOAL REMOVES ITS LATCH (no orphan state).
        {
            BalanceSheet sheet;
            CHECK(sheet.setLine("G;g1;Fund;100;-;ASSETS"));
            auto noPrice = [](const std::string &, double &) { return false; };
            bool changed = false;
            CHECK(sheet.alertCheck(150.0, noPrice, asof, changed).size() == 1);
            CHECK(sheet.deleteEntry("Gg1"));
            CHECK(sheet.getGoalLatches().empty());
        }
    }
    SECTION("alerts: the C surface + the latch persists across incarnations");
    {
        const std::string saveDir =
                (std::filesystem::temp_directory_path() / "nf_tx_core_tests_alerts")
                        .string() +
                "/";
        std::filesystem::remove_all(saveDir);
        std::filesystem::create_directories(saveDir);

        DataHolder &dh = DataHolder::getInstance();
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2026-03-01 09:00:00", "BTC", "1", "100", "crypto_purchase", "buy"),
        };
        CHECK(initWithData(data, Mode::CDC, "tests.log", 0));
        CHECK(dh.isInitialized());
        CHECK(save(saveDir));   // establishes the store location for the auto-save

        CHECK(sheetSet("AL;c1;BTC;ABOVE;500;0;-"));
        // The same price push as the app's path: the current cache
        // values in getCurrencies() order (EUR pinned to 1.0, like the
        // in-app price pass does).
        auto pushBtc = [](double price) {
            const auto curs = getCurrencies();
            std::vector<double> prices(curs.size(), 0.0);
            for (size_t i = 0; i < curs.size(); i++) {
                if (curs[i] == "BTC") prices[i] = price;
                if (curs[i] == "EUR") prices[i] = 1.0;
            }
            setPrice(prices);
        };
        pushBtc(600.0);
        auto fired = alertCheck();
        CHECK(fired.size() == 1);
        CHECK(fired[0].rfind("FIRED;PRICE;c1;BTC;ABOVE;500;600", 0) == 0);

        // The latch flipped: the core's own auto-save persisted it. A
        // fresh incarnation (the next app process's restore) sees the
        // fired state and does NOT re-fire at the same price.
        dh.setTransactionManager(std::make_unique<TransactionManager>());
        dh.loadData(saveDir);
        CHECK(sheetList("AL").size() == 1);
        CHECK(sheetList("AL")[0].rfind("AL;c1;BTC;ABOVE;500;1;", 0) == 0);
        pushBtc(600.0);
        CHECK(alertCheck().empty());

        // Edge, not level: the price drops below the threshold (the
        // disarm persists too), then rises again - the second fire.
        pushBtc(400.0);
        CHECK(alertCheck().empty());
        CHECK(sheetList("AL")[0] == "AL;c1;BTC;ABOVE;500;0;-");
        pushBtc(650.0);
        auto again = alertCheck();
        CHECK(again.size() == 1);
        CHECK(again[0].rfind("FIRED;PRICE;c1;BTC;ABOVE;500;650", 0) == 0);
        CHECK(sheetList("AL")[0].rfind("AL;c1;BTC;ABOVE;500;1;", 0) == 0);

        // The goal-achieved rides the SAME pass: the GP condition on
        // the live tracked value (1 BTC at 650 + 100 EUR buffer).
        CHECK(sheetSet("G;c2;Milestone;1;-;NET_WORTH"));
        auto goalFired = alertCheck();
        CHECK(goalFired.size() == 1);
        CHECK(goalFired[0].rfind("FIRED;GOAL;c2;Milestone;NET_WORTH;", 0) == 0);
        CHECK(alertCheck().empty());   // the goal latch

        // No zombie notifications: an alert on a symbol the core no
        // longer holds (this state holds BTC + the EUR buffer only) is
        // skipped, not fired and not disarmed.
        CHECK(sheetSet("AL;c3;DOGE;ABOVE;1;0;-"));
        CHECK(alertCheck().empty());
        CHECK(sheetList("AL").back().rfind("AL;c3;DOGE;ABOVE;1;0;", 0) == 0);

        std::filesystem::remove_all(saveDir);
    }
}

static void testExactlyOnTheLine() {
    SECTION("alerts and goals: exactly on the line, and which figure a goal reads");
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 2;
    asof.tm_mday = 1;
    asof.tm_hour = 12;
    const auto at100 = [](const std::string &, double &p) { p = 100.0; return true; };
    const auto noPrice = [](const std::string &, double &) { return false; };
    bool changed = false;
    BalanceSheet alerts;
    CHECK(alerts.setLine("AL;p1;BTC;ABOVE;100;0;-"));
    CHECK(alerts.setLine("AL;p2;BTC;BELOW;100;0;-"));
    CHECK(alerts.listLines("AL", asof).size() == 2);
    CHECK(alerts.alertCheck(0.0, at100, asof, changed).empty() && !changed);

    // 60 tracked and a house of 40: the net worth has the 100, the assets have not.
    BalanceSheet sheet;
    CHECK(sheet.setLine("A;h;House;REAL_ESTATE;40;2025-06-15T14:05:09;-"));
    CHECK(sheet.setLine("G;n;Net;100;-;NET_WORTH"));
    CHECK(sheet.setLine("G;a;Assets;100;-;ASSETS"));
    const auto lines = sheet.snapshot(60.0, asof);
    CHECK(lines.size() >= 3 && lines[1] == "GP;n;100;100;1;reached" && lines[2] == "GP;a;60;100;0.6;-");
    const auto fired = sheet.alertCheck(60.0, noPrice, asof, changed);
    CHECK(fired == std::vector<std::string>{"FIRED;GOAL;n;Net;NET_WORTH;100;100"});
    CHECK(changed);
    CHECK(sheet.getGoalLatches().size() == 1 && sheet.getGoalLatches().at("n").fired);
}

//! A delete takes exactly the entry it names: the one before it stays, an unknown id is refused.
static void testDeleteTakesOneEntry() {
    SECTION("sheet delete: exactly the named entry, of every kind");
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 2;
    asof.tm_mday = 1;
    const std::vector<std::array<std::string, 3>> kinds = {
            {"FS", ";LU1681043599;COUNTRY;US=70|DE=30", ";IE00B4L5Y983;COUNTRY;US=60"},
            {"GI", ";ETH;2024-02-02 10:00;0.25;GIFT;-;-", ";BTC;2024-03-02 09:30;0.02;GIFT;-;-"},
            {"BK", ";Giro;2024-12-31;10000", ";depot:tr;2026-01-05;1000"},
            {"DP", ";Bitcoin Cold;Safe", ";kraken;My exchange"},
            {"TP", ";PX;BTC;2021-05-01;47000", ";FX;USD;2022-01-03;0.88"},
            {"DD", ";2024;LU1681043599;5", ";2023;IE00B4L5Y983;14"},
            {"MA", ";CAFETERIA;Streaming", ";Supermarket;Groceries"},
            {"CM", ";Supermarket;DINING", ";Books;SHOPPING"},
            {"BG", ";DINING;100", ";SHOPPING;200"},
            {"AL", ";BTC;ABOVE;100;0;-", ";XRP;ABOVE;1;0;-"},
            {"W", ";SUI;2026-02-02", ";EUNL.DE;2026-02-01"},
    };
    for (const auto &[kind, first, second]: kinds) {
        BalanceSheet sheet;
        CHECK(sheet.setLine(kind + ";k1" + first));
        CHECK(sheet.setLine(kind + ";k2" + second));
        const auto before = sheet.listLines(kind, asof);
        CHECK(before.size() == 2);
        CHECK(!sheet.deleteEntry(kind + "k3"));
        CHECK(sheet.listLines(kind, asof) == before);
        CHECK(sheet.deleteEntry(kind + "k2"));
        CHECK(sheet.listLines(kind, asof) == std::vector<std::string>{before.front()});
        CHECK(!sheet.deleteEntry(kind + "k2"));
    }
    CHECK(!BalanceSheet().deleteEntry(""));
}

static void testOneBalancePerAccountAndLatches() {
    SECTION("sheet: one balance per account, a merge edited in place, old budget notices dropped");
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 2;
    asof.tm_mday = 1;
    BalanceSheet sheet;
    CHECK(sheet.setLine("BK;a;Giro;2024-12-31;10000"));
    CHECK(sheet.setLine("BK;b;Savings;2024-12-31;50"));
    CHECK(sheet.setLine("BK;c;Giro;2025-01-31;9000"));
    CHECK(sheet.listLines("BK", asof) == (std::vector<std::string>{"BK;b;Savings;2024-12-31;50", "BK;c;Giro;2025-01-31;9000"}));

    CHECK(sheet.setLine("MA;m1;Cafe;Food"));
    CHECK(sheet.setLine("MA;m2;Books;Shops"));
    CHECK(sheet.setLine("MA;m1;Bakery;Food"));
    CHECK(sheet.listLines("MA", asof) == (std::vector<std::string>{"MA;m1;Bakery;Food", "MA;m2;Books;Shops"}));

    CHECK(sheet.setLine("BG;g1;DINING;100"));
    sheet.setBudgetLatch("g1", "2026-02", 80);
    sheet.setBudgetLatch("g1", "2026-03", 100);
    sheet.setBudgetLatch("gone", "2026-03", 80);
    CHECK(sheet.pruneBudgetLatches("2026-03"));
    CHECK(sheet.budgetLatch("g1", "2026-03") == 100);
    CHECK(sheet.budgetLatch("g1", "2026-02") == 0);
    CHECK(sheet.budgetLatch("gone", "2026-03") == 0);
    CHECK(!sheet.pruneBudgetLatches("2026-03"));
}

//! Every kind the user enters survives a save and a load, beside each other and in order.
static void testEveryKindIsSaved() {
    SECTION("sheet save + load: two entries of every kind come back as they were");
    std::tm asof{};
    asof.tm_year = 2026 - 1900;
    asof.tm_mon = 2;
    asof.tm_mday = 1;
    const std::vector<std::pair<std::string, std::vector<std::string>>> kinds = {
            {"L", {"L;l1;Loan;20000;0;2026-01-01;-;-", "L;l2;Car;9000;0;2026-01-01;-;100"}},
            {"A", {"A;a1;House;REAL_ESTATE;350000;2025-06-15T14:05:09;-", "A;a2;Flat;REAL_ESTATE;5;2025-06-15T14:05:09;-"}},
            {"G", {"G;g1;Fund;100;-;ASSETS", "G;g2;Net;200;-;NET_WORTH"}},
            {"AL", {"AL;p1;BTC;ABOVE;100;0;-", "AL;p2;ETH;BELOW;200;0;-"}},
            {"CM", {"CM;c1;Supermarket;DINING", "CM;c2;Books;SHOPPING"}},
            {"MA", {"MA;m1;Cafe;Food", "MA;m2;Print;Shops"}},
            {"BG", {"BG;b1;DINING;100", "BG;b2;SHOPPING;200"}},
            {"FS", {"FS;f1;LU1681043599;COUNTRY;US=70|DE=30", "FS;f2;IE00B4L5Y983;COUNTRY;US=60"}},
            {"GI", {"GI;r1;ETH;2024-02-02 10:00;0.25;GIFT;-;-", "GI;r2;BTC;2024-03-02 09:30;0.02;GIFT;-;-"}},
            {"BK", {"BK;k1;Giro;2024-12-31;10000", "BK;k2;depot:tr;2026-01-05;1000"}},
            {"DP", {"DP;d1;Bitcoin Cold;Safe", "DP;d2;kraken;My exchange"}},
            {"OA", {"OA;o1;DE000000000000000099;-", "OA;o2;AT000000000000000088;Broker;INVEST"}},
            {"TP", {"TP;t1;PX;BTC;2021-05-01;47000", "TP;t2;FX;USD;2022-01-03;0.88"}},
            {"DD", {"DD;e1;2024;LU1681043599;5", "DD;e2;2023;IE00B4L5Y983;14"}},
            {"QW", {"QW;q1;2025;3.5", "QW;q2;2024;2"}},
            {"AK", {"AK;LU1778762911;LU1778762911;SHARE"}},
            {"W", {"W;w1;SUI;2026-02-02;COIN;Sui;; the coin", "W;w2;EUNL.DE;2026-02-01"}},
    };
    BalanceSheet sheet;
    for (const auto &[kind, lines]: kinds)
        for (const auto &line: lines) CHECK(sheet.setLine(line));
    const std::string text = sheet.serialize(asof);
    BalanceSheet copy;
    CHECK(copy.parse(text) == 0);
    for (const auto &[kind, lines]: kinds) {
        CHECK(sheet.listLines(kind, asof).size() == lines.size());
        CHECK(copy.listLines(kind, asof) == sheet.listLines(kind, asof));
    }
    CHECK(copy.serialize(asof) == text);
    // One kind alone: no empty line in front, none lost at the end.
    for (const auto &[kind, lines]: kinds) {
        BalanceSheet one;
        for (const auto &line: lines) CHECK(one.setLine(line));
        const std::string saved = one.serialize(asof, false);
        CHECK(!saved.empty() && saved.front() != '\n' && saved.find("\n\n") == std::string::npos);
        BalanceSheet back;
        CHECK(back.parse(saved) == 0);
        CHECK(back.listLines(kind, asof) == one.listLines(kind, asof));
    }
    // A damaged line is counted, never taken over.
    CHECK(BalanceSheet().parse("AL;p1;BTC;SIDEWAYS;100;0;-\nMA;m1;Cafe\nBK;k1;Giro;2024-02-31;1\nOA;o1;XX;-") == 4);
}

void testSheetValues() {
    testExactlyOnTheLine();
    testEveryKindIsSaved();
    testDeleteTakesOneEntry();
    testOneBalancePerAccountAndLatches();
    SECTION("sheet value per day: upsert, same-day edit, prune, save/load, not exported");
    auto dayOf = [](int year, int month, int day) {
        std::tm t{};
        t.tm_year = year - 1900;
        t.tm_mon = month - 1;
        t.tm_mday = day;
        t.tm_hour = 10;
        return t;
    };
    BalanceSheet sheet;
    // An empty sheet records 0: a house entered later still has a "before".
    CHECK(sheet.recordSheetValue(dayOf(2026, 12, 1)));
    CHECK(!sheet.recordSheetValue(dayOf(2026, 12, 1)));
    CHECK(sheet.getSheetValues().at("2026-12-01") == 0.0);

    // A same-day edit re-records the day; the earlier day keeps its value.
    CHECK(sheet.setLine("A;h1;House;REAL_ESTATE;300000;2026-12-02T09:00:00;-"));
    CHECK(sheet.setLine("L;l1;Car loan;20000;0;2026-01-01;-;-"));
    CHECK(sheet.recordSheetValue(dayOf(2026, 12, 2)));
    CHECK(sheet.setLine("A;h1;House;REAL_ESTATE;310000;2026-12-02T09:00:00;-"));
    CHECK(sheet.recordSheetValue(dayOf(2026, 12, 2)));
    CHECK_NEAR(sheet.getSheetValues().at("2026-12-02"), 290000.0, 1e-9);
    CHECK(sheet.getSheetValues().at("2026-12-01") == 0.0);

    // Debts above the assets stay negative.
    BalanceSheet debt;
    CHECK(debt.setLine("L;l2;Loan;5000;0;2026-01-01;-;-"));
    CHECK(debt.recordSheetValue(dayOf(2026, 12, 2)));
    CHECK_NEAR(debt.getSheetValues().at("2026-12-02"), -5000.0, 1e-9);

    // The snapshot appends the records after the NW / GP lines.
    const auto snap = sheet.snapshot(100.0, dayOf(2026, 12, 2));
    CHECK(snap.front().rfind("NW;", 0) == 0);
    CHECK(snap.size() == 3 && snap[1] == "SV;2026-12-01;0" && snap[2] == "SV;2026-12-02;290000");

    // Save/load keeps them; the export form and the emptiness check do not.
    BalanceSheet copy;
    CHECK(copy.parse(sheet.serialize(dayOf(2026, 12, 2))) == 0);
    CHECK(copy.getSheetValues() == sheet.getSheetValues());
    CHECK(sheet.serialize(dayOf(2026, 12, 2), false).find("SV;") == std::string::npos);
    BalanceSheet onlyValues;
    CHECK(onlyValues.recordSheetValue(dayOf(2026, 12, 2)));
    CHECK(onlyValues.serialize(dayOf(2026, 12, 2), false).empty());
    CHECK(copy.parse("SV;2026-02-30;1\nSV;2026-12-01;x") == 2);

    // Only the newest 35 days stay: 2026-12-01 + 34 days = 2027-01-04.
    CHECK(sheet.recordSheetValue(dayOf(2027, 1, 4)));
    CHECK(sheet.getSheetValues().count("2026-12-01") == 1);
    CHECK(sheet.recordSheetValue(dayOf(2027, 1, 5)));
    CHECK(sheet.getSheetValues().count("2026-12-01") == 0);

    // Older months keep their last record: a period of a year starts from it.
    BalanceSheet year;
    CHECK(year.setLine("L;l1;Loan;20000;0;2026-01-01;-;-"));
    for (int month = 1; month <= 12; ++month)
        for (const int day: {5, 28}) CHECK(year.recordSheetValue(dayOf(2026, month, day)));
    CHECK(year.recordSheetValue(dayOf(2027, 3, 1)));
    CHECK(year.getSheetValues().size() == 13);
    CHECK(year.getSheetValues().count("2026-01-28") == 1 && year.getSheetValues().count("2026-01-05") == 0);
    CHECK(year.getSheetValues().count("2026-12-28") == 1 && year.getSheetValues().count("2027-03-01") == 1);
    CHECK(sheet.getSheetValues().count("2026-12-02") == 1);
    CHECK(sheet.getSheetValues().size() == 3);
}
