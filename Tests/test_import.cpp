// Core unit tests: the fixture imports, import state, the dlsym surface, the multi-file append.

#include "../BalanceSheet.h"
#include "../BinaryUtil.h"
#include "../ExportCsv.h"
#include "test_util.h"
#include "../Util/Cents.h"

#include <sstream>
#include <filesystem>
#include "../E1kv.h"
#include "../MappedCsv.h"

void testCdcCryptoFixture() {
    SECTION("fixture: CDC crypto export");
    auto lines = loadFixture("cdc_crypto.csv");
    if (lines.empty()) return;
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::CDC);
    CHECK(parser.getTransactions().size() == 16);
    CHECK(parser.getFailedLines() == 1);
    auto tm = std::make_unique<TransactionManager>();
    tm->setTransactions(parser.getTransactions(), Mode::CDC);
    tm->processTransactions();
    const auto &w = tm->getWallets();
    CHECK(w.size() == 7);
    CHECK_NEAR(w.at("CRO").getBalance(), 768.41, 1e-9);
    // The CRO withdrawal's native (14.19) books on the outside wallet only.
    CHECK_NEAR(w.at("CRO").getMoneySpent(), 344.81, 1e-9); // 359.00 - 14.19
    CHECK_NEAR(w.at("CRO").getBonusBalance(), 105.01, 1e-9);
    CHECK_NEAR(w.at("BTC").getBalance(), 0.0004, 1e-12);
    CHECK_NEAR(w.at("BTC").getMoneySpent(), 12.87, 1e-9);
    CHECK_NEAR(w.at("ETH").getBalance(), 0.0005, 1e-12);
    CHECK_NEAR(w.at("ETH").getMoneySpent(), 0.25, 1e-9);
    CHECK_NEAR(w.at("LUNA").getBalance(), -0.01323, 1e-12);
    CHECK_NEAR(w.at("LUNA").getBonusBalance(), 0.0, 1e-12);   // nothing held: no reward moves
    CHECK_NEAR(w.at("LUNC").getBalance(), 0.01323, 1e-12);
    CHECK_NEAR(w.at("LUNA2").getMoneySpent(), 0.027, 1e-9);
    CHECK_NEAR(w.at("EUR").getBalance(), -99.41, 1e-9);
    CHECK_NEAR(w.at("EUR").getMoneySpent(), 99.41, 1e-9);
    // card scope: inner wallets, the "EUR" wallet skipped
    double spent = 0.0, bonus = 0.0, bal = 0.0;
    for (const auto &wc: w)
        if (wc.first != "EUR") {
            spent += wc.second.getMoneySpent();
            bonus += wc.second.getBonusBalance();
            bal += wc.second.getBalance();
        }
    CHECK_NEAR(spent, 357.957, 1e-9); // 372.147 - 14.19 (withdrawal native); a migration spends nothing
    CHECK_NEAR(bonus, 105.0147, 1e-9);
    CHECK_NEAR(bal, 768.415, 1e-9);
    const auto &out = tm->getOutWallets();
    CHECK(out.size() == 1);                    // only the withdrawn asset leaves
    CHECK(out.count("CRO") == 1);
    CHECK_NEAR(out.at("CRO").getBalance(), 38.90, 1e-9);
    CHECK_NEAR(out.at("CRO").getMoneySpent(), -14.19, 1e-9);
    const auto &c = tm->getCurrencies();
    CHECK(c.size() == 7);
    CHECK(c[0] == "ETH" && c[1] == "BTC" && c[2] == "CRO" && c[3] == "EUR"
          && c[4] == "LUNA" && c[5] == "LUNC" && c[6] == "LUNA2");
    std::vector<double> prices(c.size(), 1.0);
    prices[1] = 50.0;                          // BTC
    tm->setPrices(prices);
    tm->calculateWalletBalances();
    double value = 0.0;
    for (const auto &wc: w)
        if (wc.first != "EUR") value += tm->getValueOfAssets(wc.second.getWalletId());
    CHECK_NEAR(value, 768.4346, 1e-9);
}

// CDC kinds that used to be parsed but booked into no wallet: an in-app
// coin -> coin conversion is a swap, a transfer between app users moves the
// coin like a deposit / withdrawal, airdrops / bounties / gifts are bonuses.
void testCdcUnbookedKinds() {
    SECTION("CDC: crypto_exchange, crypto_transfer and bonus kinds are booked");
    auto line = [](const char *ts, const char *cur, const char *amount, const char *toCur,
                   const char *toAmount, const char *native, const char *kind) {
        return std::string(ts) + ",x," + cur + "," + amount + "," + toCur + "," + toAmount + ",EUR," +
               native + "," + native + "," + kind + ",";
    };
    auto tm = buildTmFromCdcLines({
            CDC_HEADER,
            line("2024-01-01 10:00:00", "ETH", "2", "", "", "4000", "crypto_purchase"),
            line("2024-01-02 10:00:00", "ETH", "-0.5", "BTC", "0.02", "1000", "crypto_exchange"),
            line("2024-01-03 10:00:00", "ETH", "-0.25", "", "", "500", "crypto_transfer"),
            line("2024-01-04 10:00:00", "BTC", "0.01", "", "", "0", "crypto_transfer"),
            line("2024-01-05 10:00:00", "CRO", "10", "", "", "1", "airdrop"),
            line("2024-01-06 10:00:00", "CRO", "5", "", "", "0.5", "bounty"),
            line("2024-01-07 10:00:00", "CRO", "2", "", "", "0.2", "gift received"),
    });
    const auto &w = tm->getWallets();
    CHECK(w.count("ETH") == 1 && w.count("BTC") == 1 && w.count("CRO") == 1);
    if (w.count("ETH") == 0 || w.count("BTC") == 0 || w.count("CRO") == 0) return;
    CHECK_NEAR(static_cast<double>(w.at("ETH").getBalance()), 2 - 0.5 - 0.25, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("BTC").getBalance()), 0.02 + 0.01, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("CRO").getBalance()), 17.0, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("CRO").getBonusBalance()), 17.0, 1e-12);
    // The exchange row: the incoming coin leads, the given coin is the to-side.
    BaseTransaction swap;
    swap.parseCDC(line("2024-01-02 10:00:00", "ETH", "-0.5", "BTC", "0.02", "1000", "crypto_exchange"));
    CHECK(swap.getCurrencyType() == "BTC" && swap.getToCurrencyType() == "ETH");
    CHECK_NEAR(static_cast<double>(swap.getAmount()), 0.02, 1e-12);
    CHECK_NEAR(static_cast<double>(swap.getToAmount()), 0.5, 1e-12);
    checkLedgersSurviveLoad(*tm, "cdc_unbooked_kinds");
}

void testCardFixture() {
    SECTION("fixture: CDC card export");
    auto lines = loadFixture("cdc_card.csv");
    if (lines.empty()) return;
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::Card);
    CHECK(parser.getTransactions().size() == 4);
    CHECK(parser.getFailedLines() == 0);
    const auto &txs = parser.getTransactions();
    CHECK(txs[0].getTransactionTypeString() == "Supermarket");   // card type is the description
    CHECK_NEAR(txs[0].getAmount(), 10.0, 1e-12);
    CHECK_NEAR(txs[0].getNativeAmount(), -10.0, 1e-12);
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::Card);
    tm.processTransactions();
    auto state = tm.getTransactionManagerState();
    CHECK(state.hasCardTxData);
    CHECK(!state.hasTxData);
    const auto &cw = tm.getCardWallets();
    CHECK(cw.size() == 4);                      // one wallet per merchant
    CHECK(cw.count("Supermarket") == 1);
    checkLedgersSurviveLoad(tm, "cdc-card");
    CHECK(cw.count("Cafeteria") == 1);
    CHECK(cw.count("Streaming") == 1);
    CHECK(cw.count("Groceries") == 1);
    double spent = 0.0, bal = 0.0;
    for (const auto &wc: cw) {
        spent += wc.second.getMoneySpent();
        bal += wc.second.getBalance();
    }
    CHECK_NEAR(spent, -72.0, 1e-9);
    CHECK_NEAR(bal, 72.0, 1e-9);

    SECTION("card wallets: merchant matching never gives two wallets one name (the save key)");
    {
        // "Zeta Cafe" is renamed "Cafe", then "Caf"; "Bistro Cafe" (sorted
        // first) would be renamed "Caf" as well by the next "Caf" payment.
        const std::vector<std::string> card = {
                "Timestamp (UTC),Transaction Description,Currency,Amount,To Currency,To Amount,Native Currency,"
                "Native Amount,Native Amount (in USD),Transaction Kind,Transaction Hash",
                "2024-01-01 10:00:00,Zeta Cafe,EUR,5,,,EUR,-5,-5.5,0,",
                "2024-01-02 10:00:00,Cafe Y,EUR,7,,,EUR,-7,-7.5,0,",
                "2024-01-03 10:00:00,Caf Z,EUR,3,,,EUR,-3,-3.5,0,",
                "2024-01-04 10:00:00,Bistro Cafe,EUR,2,,,EUR,-2,-2.5,0,",
                "2024-01-05 10:00:00,Caf Q,EUR,4,,,EUR,-4,-4.5,0,",
        };
        TransactionParser cardParser(card);
        cardParser.parseFromCsv(Mode::Card);
        TransactionManager live;
        live.setTransactions(cardParser.getTransactions(), Mode::Card);
        live.processTransactions();
        std::set<std::string> names;
        for (const auto &[key, w]: live.getCardWallets()) names.insert(w.getCurrencyType());
        CHECK(names.size() == live.getCardWallets().size());
        const std::string dir = (std::filesystem::temp_directory_path() / "nf_card_names/").string();
        std::filesystem::remove_all(dir);
        CHECK(live.saveData(dir));
        TransactionManager back;
        back.loadData(dir);
        double before = 0.0, after = 0.0;
        for (const auto &[key, w]: live.getCardWallets()) before += static_cast<double>(w.getBalance());
        for (const auto &[key, w]: back.getCardWallets()) after += static_cast<double>(w.getBalance());
        CHECK(back.getCardWallets().size() == live.getCardWallets().size());
        CHECK_NEAR(before, 21.0, 1e-9);
        CHECK_NEAR(after, 21.0, 1e-9);

        // A store an older build wrote with two wallets of one name keeps both.
        std::vector<WalletStruct> twins(2);
        for (int i = 0; i < 2; ++i) {
            twins[i].walletId = 900 + i;
            twins[i].currencyType = "Caf";
            twins[i].balance = 10.0 * (i + 1);
            twins[i].moneySpent = -10.0 * (i + 1);
        }
        TransactionManagerState state;
        CHECK(BinaryUtil::readStateFile(dir + "state", state) > 0);
        CHECK(BinaryUtil::writeWalletStore(dir + "cardWallets", twins, false, state.saveNumber));
        TransactionManager twinsBack;
        twinsBack.loadData(dir);
        CHECK(twinsBack.getCardWallets().size() == 2);
        double twinBalance = 0.0;
        for (const auto &[key, w]: twinsBack.getCardWallets()) twinBalance += static_cast<double>(w.getBalance());
        CHECK_NEAR(twinBalance, 30.0, 1e-9);
        std::filesystem::remove_all(dir);
    }
}

// The Curve card path: 11-column fixture with per-field mapping, the
// REFUNDED/Declined exclusion (rows kept, totals + ledger flow skipped),
// and the full persistence round trip of the exclusion flag.
void testCurveCard() {
    SECTION("fixture: Curve card export (REFUNDED/Declined exclusion)");
    auto lines = loadFixture("curve_card.csv");
    if (lines.empty()) return;
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::CurveCard);
    const auto &txs = parser.getTransactions();
    CHECK(parser.getFailedLines() == 1);   // 10-field line without trailing comma
    CHECK(txs.size() == 7);   // 8 data lines, one broken skipped

    // Line 0 - plain EUR purchase, full date+time form
    {
        const auto &d = txs[0].getTransactionData();
        CHECK(d.transactionDate.tm_year == 2026 - 1900);
        CHECK(d.transactionDate.tm_mon == 2);
        CHECK(d.transactionDate.tm_mday == 1);
        CHECK(d.transactionDate.tm_hour == 9);
        CHECK(d.transactionDate.tm_min == 30);
        CHECK(d.description == "Supermarket");
        CHECK(txs[0].getTransactionTypeString() == "Supermarket");   // merchant routes the wallet
        CHECK(d.currencyType == "EUR");
        CHECK_NEAR(txs[0].getAmount(), 42.50, 1e-12);
        CHECK_NEAR(txs[0].getNativeAmount(), 42.50, 1e-12);
        CHECK(txs[0].getToCurrencyType() == "EUR");
        CHECK(d.transactionHash == "Curve Blue1111");
        CHECK(d.notes == "Groceries: Basket");
        CHECK(txs[0].getTransactionType() == STRING);
        CHECK(!txs[0].isExcludedFromTotals());
    }
    // Line 1 - foreign spend: the native amount comes from the foreign column
    CHECK_NEAR(txs[1].getAmount(), 125.00, 1e-12);
    CHECK_NEAR(txs[1].getNativeAmount(), 118.00, 1e-12);
    CHECK(txs[1].getToCurrencyType() == "USD");

    // Line 2 - date-only (midnight) + empty foreign amount falls back to the
    // funding amount; the trailing-comma Notes split is padded back
    {
        const auto &d = txs[2].getTransactionData();
        CHECK(d.transactionDate.tm_hour == 0);
        CHECK(d.transactionDate.tm_min == 0);
        CHECK(d.transactionDate.tm_sec == 0);
        CHECK_NEAR(txs[2].getNativeAmount(), 15.25, 1e-12);
        CHECK(d.notes == "Groceries: ");   // unconditional "Category: " concat
    }

    // Lines 3/4 - the exclusion set; lines 5/6 stay included
    CHECK(txs[3].isExcludedFromTotals());
    CHECK(txs[4].isExcludedFromTotals());
    CHECK(!txs[5].isExcludedFromTotals());
    CHECK(!txs[6].isExcludedFromTotals());
    // Line 5 - thousands-separator amounts; line 6 - quoted merchant with a comma
    CHECK_NEAR(txs[5].getAmount(), 1234.56, 1e-12);
    CHECK(txs[6].getTransactionData().description == "Burger King, Downtown");

    // Mode dispatch: the card bucket only
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::CurveCard);
    tm.processTransactions();
    auto state = tm.getTransactionManagerState();
    CHECK(state.hasCardTxData);
    CHECK(!state.hasTxData);
    CHECK(tm.getActiveModes() == 2);

    // One merchant wallet per Type; the empty "EUR -> EUR" special wallet is
    // pruned by the empty-wallet cleanup (no row of this fixture routes to it)
    const auto &cw = tm.getCardWallets();
    CHECK(cw.size() == 6);
    double spent = 0.0, bal = 0.0;
    for (const auto &wc: cw) {
        spent += wc.second.getMoneySpent();
        bal += wc.second.getBalance();
    }
    // The REFUNDED (42.50) and Declined (10.00) rows are excluded:
    // spent = 42.50 + 118.00 + 15.25 + 1234.56 + 25.00
    // bal   = that + the 125.00 funding amount of the foreign-spend row
    CHECK_NEAR(spent, 1435.31, 1e-9);
    CHECK_NEAR(bal, 1442.31, 1e-9);

    // Excluded rows: present in the card list AND in the merchant wallet's
    // list, but they apply no totals and no daily-series ledger flow
    {
        CHECK(tm.getCardTransactions().size() == 7);
        const auto &sw = cw.at("Supermarket");
        CHECK(sw.getTransactions().size() == 2);
        CHECK_NEAR(sw.getBalance(), 42.50, 1e-9);
        CHECK_NEAR(sw.getMoneySpent(), 42.50, 1e-9);
        const auto &ledger = sw.getLedger();
        CHECK(ledger.size() == 2);
        CHECK_NEAR(ledger[1].balance, 0.0, 1e-12);
        CHECK_NEAR(ledger[1].spent, 0.0, 1e-12);
        CHECK_NEAR(ledger[1].bonus, 0.0, 1e-12);
        const auto &cl = cw.at("Club Entry");
        CHECK(cl.getTransactions().size() == 1);
        CHECK_NEAR(cl.getBalance(), 0.0, 1e-9);
        CHECK_NEAR(cl.getMoneySpent(), 0.0, 1e-9);
    }

    // The XML export carries the flag and reads it back
    {
        const std::string refundedXml = txs[3].getTransactionData().serializeToXml();
        CHECK(refundedXml.find("<excludedFromTotals>true</excludedFromTotals>") !=
              std::string::npos);
        const std::string normalXml = txs[0].getTransactionData().serializeToXml();
        CHECK(normalXml.find("<excludedFromTotals>false</excludedFromTotals>") !=
              std::string::npos);
        TransactionData fromRefunded;
        fromRefunded.deserializeFromXml(refundedXml);
        CHECK(fromRefunded.excludedFromTotals);
        TransactionData fromNormal;
        fromNormal.deserializeFromXml(normalXml);
        CHECK(!fromNormal.excludedFromTotals);
    }

    // v3 save/load round trip: rows, flag and totals survive
    {
        const std::string dir = (std::filesystem::temp_directory_path() /
                                 "nf_tx_core_curve_tests").string() + "/";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        CHECK(tm.saveData(dir));
        CHECK(tm.checkSavedData(dir));

        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(loaded.getCardTransactions().size() == 7);
        int excluded = 0;
        for (const auto &tx: loaded.getCardTransactions())
            if (tx.isExcludedFromTotals()) excluded++;
        CHECK(excluded == 2);
        double spentLoaded = 0.0, balLoaded = 0.0;
        for (const auto &wc: loaded.getCardWallets()) {
            spentLoaded += wc.second.getMoneySpent();
            balLoaded += wc.second.getBalance();
        }
        CHECK_NEAR(spentLoaded, 1435.31, 1e-9);
        CHECK_NEAR(balLoaded, 1442.31, 1e-9);
        CHECK(loaded.getCardWallets().at("Supermarket").getTransactions().size() == 2);
        std::filesystem::remove_all(dir);
    }
}

void testKrakenFixture() {
    SECTION("fixture: Kraken trade CSV");
    auto lines = loadFixture("kraken_trades.csv");
    if (lines.empty()) return;
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::Kraken);
    CHECK(parser.getTransactions().size() == 2);
    CHECK(parser.getFailedLines() == 1);
    const auto &txs = parser.getTransactions();
    CHECK(txs[0].getCurrencyType() == "BTC");           // buy keeps the base coin
    CHECK(txs[0].getTransactionTypeString() == "buy");
    CHECK_NEAR(txs[0].getAmount(), 0.0007, 1e-15);
    CHECK_NEAR(txs[0].getNativeAmount(), 49.65, 1e-12);    // cost + fee
    CHECK_NEAR(txs[0].getFeeAmount(), 0.15, 1e-12);
    CHECK(txs[1].getCurrencyType() == "BTC");           // a sale moves the base coin too
    CHECK(txs[1].getTransactionTypeString() == "sell");
    CHECK(txs[1].getTransactionType() == crypto_viban_exchange);
    CHECK_NEAR(txs[1].getAmount(), -0.0003, 1e-15);
    CHECK_NEAR(txs[1].getNativeAmount(), 20.95, 1e-12);    // proceeds - fee
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::Kraken);
    tm.processTransactions();
    const auto &w = tm.getWallets();
    CHECK(w.count("ZEUR") == 0);
    // 0.0007 bought, 0.0003 sold; the proceeds less the fee arrive in cash.
    CHECK_NEAR(w.at("BTC").getBalance(), 0.0004, 1e-15);
    CHECK_NEAR(w.at("EUR").getBalance(), 20.95, 1e-12);

    SECTION("kraken: pairs split into app symbols");
    CHECK(splitKrakenPair("XXBTZEUR") == std::make_pair(std::string("BTC"), std::string("EUR")));
    CHECK(splitKrakenPair("SOLEUR") == std::make_pair(std::string("SOL"), std::string("EUR")));
    CHECK(splitKrakenPair("ETHUSDT") == std::make_pair(std::string("ETH"), std::string("USDT")));
    CHECK(splitKrakenPair("XETHXXBT") == std::make_pair(std::string("ETH"), std::string("BTC")));
    CHECK(splitKrakenPair("DOTUSD") == std::make_pair(std::string("DOT"), std::string("USD")));
    // A base ending in Z / X is not cut into a prefixed quote.
    CHECK(splitKrakenPair("XTZEUR") == std::make_pair(std::string("XTZ"), std::string("EUR")));
    CHECK(splitKrakenPair("XTZUSD") == std::make_pair(std::string("XTZ"), std::string("USD")));
    CHECK(splitKrakenPair("IMXXBT") == std::make_pair(std::string("IMX"), std::string("BTC")));
    CHECK(splitKrakenPair("USDTZEUR") == std::make_pair(std::string("USDT"), std::string("EUR")));
    CHECK(getKrakenCurrencyType("DOT.S") == "DOT");
    CHECK(getKrakenCurrencyType("ETH2.S") == "ETH");
    CHECK(getKrakenCurrencyType("XXDG") == "DOGE");

    SECTION("kraken: a crypto quote is a swap, a non-EUR fiat cost converts to EUR");
    {
        TransactionParser::setFxRates({"USD;2024-03-04;0.9"});
        const std::vector<std::string> trades{
                lines[0],
                R"("T1","O1","XXBTZEUR","2024-03-01 10:00:00","buy","limit",50000.0,1000.0,0.0,0.02,0.0,"x","L1")",
                R"("T2","O2","XETHXXBT","2024-03-02 10:00:00","buy","limit",0.05,0.01,0.0001,0.2,0.0,"x","L2")",
                R"("T3","O3","XETHXXBT","2024-03-03 10:00:00","sell","limit",0.05,0.005,0.0001,0.1,0.0,"x","L3")",
                // Empty misc and ledgers: the split ends at margin.
                R"("T4","O4","SOLUSD","2024-03-04 10:00:00","buy","market",100.0,200.0,0.5,2.0,0.0,"","")",
                // No USD rate near this day: the sale stays in USD.
                R"("T5","O5","XXBTZUSD","2024-03-20 10:00:00","sell","limit",60000.0,600.0,1.0,0.01,0.0,"","")",
        };
        TransactionParser swapParser(trades);
        swapParser.parseFromCsv(Mode::Kraken);
        TransactionParser::setFxRates({});
        CHECK(swapParser.getFailedLines() == 0);
        const auto &rows = swapParser.getTransactions();
        CHECK(rows.size() == 5);
        if (rows.size() == 5) {
            // Buy: ETH in, the cost plus the fee in BTC out.
            CHECK(rows[1].getTransactionType() == STRING && rows[1].getTransactionTypeString() == "Swap");
            CHECK(rows[1].getCurrencyType() == "ETH" && rows[1].getToCurrencyType() == "BTC");
            CHECK_NEAR(rows[1].getAmount(), 0.2, 1e-15);
            CHECK_NEAR(rows[1].getToAmount(), 0.0101, 1e-15);
            CHECK(rows[1].getNativeAmount() == 0.0L);
            // Sell: the proceeds less the fee in BTC in, ETH out.
            CHECK(rows[2].getCurrencyType() == "BTC" && rows[2].getToCurrencyType() == "ETH");
            CHECK_NEAR(rows[2].getAmount(), 0.0049, 1e-15);
            CHECK_NEAR(rows[2].getToAmount(), 0.1, 1e-15);
            CHECK(rows[3].getCurrencyType() == "SOL");
            CHECK_NEAR(rows[3].getNativeAmount(), 180.45, 1e-9);   // (200 + 0.5 fee) * 0.9
            CHECK(rows[3].getNotes() == "EUR (USD 200.5)");
        }
        TransactionManager swapTm;
        swapTm.setTransactions(swapParser.getTransactions(), Mode::Kraken);
        swapTm.processTransactions();
        const auto &sw = swapTm.getWallets();
        CHECK_NEAR(sw.at("BTC").getBalance(), 0.02 - 0.0101 + 0.0049 - 0.01, 1e-15);
        // The unconverted sale's proceeds land in USD cash, never as EUR.
        CHECK_NEAR(sw.at("USD").getBalance(), 599.0, 1e-9);
        CHECK_NEAR(sw.at("ETH").getBalance(), 0.1, 1e-15);
        CHECK_NEAR(sw.at("SOL").getBalance(), 2.0, 1e-15);
        // Only the EUR buys count as money spent (the USD sale lowers it
        // by its unconverted native until the rate arrives); no EUR moved.
        // The swaps move cost: 0.0101 of 0.02 BTC = 505 to ETH, half the
        // ETH back = 252.5 to BTC; the total stays 1000 - 599.
        CHECK_NEAR(static_cast<double>(sw.at("BTC").getMoneySpent()), 1000.0 - 505.0 + 252.5 - 599.0, 1e-9);
        CHECK_NEAR(static_cast<double>(sw.at("ETH").getMoneySpent()), 505.0 - 252.5, 1e-9);
        CHECK_NEAR(static_cast<double>(sw.at("SOL").getMoneySpent()), 180.45, 1e-9);
        CHECK(sw.count("EUR") == 0);
    }
}

void testOnchainProfile() {
    SECTION("on-chain built-in: detected by header, in/out as uncosted transfers; an exchange withdrawal + own receive keep money spent");
    auto lines = loadFixture("onchain_btc.csv");
    if (lines.empty()) return;
    const MappedCsv::Profile *p = MappedCsv::matchBuiltin(lines);
    CHECK(p != nullptr && p->id == "onchain");
    TransactionManager tm;
    // The Kraken trades buy 0.0007 BTC for 49.50 and sell 0.0003; the ledger withdraws 0.00021 to an own address.
    auto trades = loadFixture("kraken_trades.csv");
    TransactionParser tp(trades);
    tp.parseFromCsv(Mode::Kraken);
    auto ledgerLines = loadFixture("kraken_ledger.csv");
    TransactionParser lp(ledgerLines);
    lp.parseFromCsv(Mode::Kraken);
    auto all = tp.getTransactions();
    for (const auto &t: lp.getTransactions()) all.push_back(t);
    tm.setTransactions(all, Mode::Kraken);
    tm.processTransactions();
    const double spentBefore = tm.getWallets().at("BTC").getMoneySpent();
    {
        // A deposit fee is kept back: less arrives than was sent.
        const std::vector<std::string> fee{ledgerLines[0],
                                           R"("L90","D9","2024-04-01 09:00:00","deposit","","currency","XXBT","spot / main",1,0.1,0.9)"};
        TransactionParser fp(fee);
        fp.parseFromCsv(Mode::Kraken);
        CHECK(fp.getTransactions().size() == 1);
        if (!fp.getTransactions().empty()) CHECK_NEAR(static_cast<double>(fp.getTransactions()[0].getAmount()), 0.9, 1e-12);
    }
    // The own wallet: 0.0002 arrive (the withdrawal), 0.00005 leave later.
    CHECK(tm.importMapped(lines, *p) == 2);
    const auto &w = tm.getWallets();
    CHECK_NEAR(w.at("BTC").getBalance(), 0.0007 - 0.0003 - 0.00021 + 0.0002 - 0.00005, 1e-15);
    CHECK_NEAR(w.at("BTC").getMoneySpent(), spentBefore, 1e-12);

    // An asset cell holding the core's field separator (a fuzz find): the
    // code drops it, so no ';' reaches the query lines (E1KV threw stoi).
    const std::vector<std::string> odd{lines[0], "2024-03-07 09:00:00,in,;BTC;,0.0002,aa11,bc1q... receive",
                                       "2024-03-08 12:30:00,in,;,0.0001,cc33,bc1q... receive"};
    const auto parsed = MappedCsv::parse(odd, *p);
    CHECK(parsed.rows.size() == 1);
    if (!parsed.rows.empty()) CHECK(parsed.rows[0].asset == "BTC");
    bool threw = false;
    try {
        E1kv::compute({"TW;NOPRICE;;;2024-03-07", "TW;INCOMPLETE;;202;1", "TY;x;0;0;0;0;0;0;1"});
    } catch (const std::exception &) {
        threw = true;
    }
    CHECK(!threw);   // a shifted line is left out
}

void testOnchainRowsOfTwoAddresses() {
    SECTION("on-chain: two own addresses paid the same amount in one block are two rows; a row read again is one, also after a load");
    const std::string head = "chain_time,direction,asset,quantity,txid,note";
    const std::vector<std::string> first{head, "2024-03-07 09:00:00,in,ETH,0.5,0xaa,ethereum"};
    const std::vector<std::string> second{head, "2024-03-07 09:00:00,in,ETH,0.5,0xbb,ethereum",
                                          "2024-03-07 09:00:00,in,ETH,0.5,0xbb:internal:0,ethereum"};
    const MappedCsv::Profile *p = MappedCsv::matchBuiltin(first);
    CHECK(p != nullptr);
    if (p == nullptr) return;
    TransactionManager tm;
    CHECK(tm.importMapped(first, *p) == 1);
    CHECK(tm.importMapped(second, *p) == 2);
    CHECK_NEAR(tm.getWallets().at("ETH").getBalance(), 1.5, 1e-12);
    CHECK(tm.importMapped(first, *p) == 0);
    CHECK(tm.importMapped(second, *p) == 0);
    CHECK_NEAR(tm.getWallets().at("ETH").getBalance(), 1.5, 1e-12);

    // Rows as an older save holds them: the id is in their hash already.
    TransactionManager loaded;
    auto rows = tm.getTransactions();
    loaded.setTransactions(rows, Mode::CDC);
    loaded.processTransactions();
    CHECK(loaded.importMapped(first, *p) == 0);
    CHECK(loaded.importMapped(second, *p) == 0);
    CHECK_NEAR(loaded.getWallets().at("ETH").getBalance(), 1.5, 1e-12);

    // A row without its hash (an old export restored) is still the same row.
    TransactionManager bare;
    std::vector<BaseTransaction> one{tm.getTransactions().front()};
    one[0].setTransactionHash("");
    bare.setTransactions(one, Mode::CDC);
    bare.processTransactions();
    CHECK(bare.importMapped(first, *p) == 0);
}

void testKrakenLedgerFixture() {
    SECTION("fixture: Kraken ledger CSV - rewards and coin moves booked, trades / internal / fiat not");
    auto lines = loadFixture("kraken_ledger.csv");
    if (lines.empty()) return;
    CHECK(TransactionParser::detectMode(lines) == Mode::Kraken);
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::Kraken);
    const auto &txs = parser.getTransactions();
    CHECK(txs.size() == 3);
    CHECK(parser.getFailedLines() == 0);
    if (txs.size() != 3) return;
    CHECK(txs[0].getCurrencyType() == "DOT" && txs[0].getTransactionType() == crypto_earn_interest_paid);
    CHECK_NEAR(txs[0].getAmount(), 0.25, 1e-12);
    CHECK(txs[1].getCurrencyType() == "BTC" && txs[1].getTransactionType() == crypto_withdrawal);
    CHECK_NEAR(txs[1].getAmount(), -0.00021, 1e-15);   // the fee on top
    CHECK(txs[2].getCurrencyType() == "ETH" && txs[2].getTransactionType() == crypto_deposit);
    CHECK(txs[2].getTransactionHash() == "krl:L6");

    // Trades + ledger together: the trade's ledger rows are not booked twice.
    auto trades = loadFixture("kraken_trades.csv");
    TransactionParser tradeParser(trades);
    tradeParser.parseFromCsv(Mode::Kraken);
    auto all = tradeParser.getTransactions();
    for (const auto &t: txs) all.push_back(t);
    TransactionManager tm;
    tm.setTransactions(all, Mode::Kraken);
    tm.processTransactions();
    const auto &w = tm.getWallets();
    CHECK_NEAR(w.at("BTC").getBalance(), 0.0007 - 0.0003 - 0.00021, 1e-15);
    CHECK_NEAR(w.at("BTC").getMoneySpent(), 49.65 - 20.95, 1e-12);   // the sale lowers it (as on CDC), the withdrawal does not
    CHECK_NEAR(w.at("DOT").getBalance(), 0.25, 1e-12);
    CHECK_NEAR(w.at("ETH").getBalance(), 0.5, 1e-12);
    CHECK_NEAR(w.at("EUR").getBalance(), 20.95, 1e-12);      // the deposit stays out
}

void testKrakenColumnsByName() {
    SECTION("kraken: the trades file is read by column name, a new or moved column changes nothing");
    const std::vector<std::string> fixed{
            R"raw("txid","ordertxid","pair","time","type","ordertype","price","cost","fee","vol","margin","misc","ledgers")raw",
            R"raw("T1","O1","XXBTZEUR","2024-03-01 10:00:00","buy","limit",70000.0,49.5,0.15,0.0007,0.0,"initiated","L1,L2")raw",
            R"raw("T2","O2","ZUSDZEUR","2024-03-01 11:00:00","buy","limit",0.9,9,0,10,0.0,"","L3,L4")raw",
            R"raw("T3","O3","XXBTZEUR","2024-03-02 10:00:00","sell","limit",70000.0,21,0.05,0.0003,0.0,"initiated","L5")raw"};
    // "aclass" new in the middle, "vol" before "price", "time" first.
    const std::vector<std::string> moved{
            R"raw("time","txid","ordertxid","pair","aclass","type","ordertype","vol","price","cost","fee","margin","misc","ledgers")raw",
            R"raw("2024-03-01 10:00:00","T1","O1","XXBTZEUR","forex","buy","limit",0.0007,70000.0,49.5,0.15,0.0,"initiated","L1,L2")raw",
            R"raw("2024-03-01 11:00:00","T2","O2","ZUSDZEUR","forex","buy","limit",10,0.9,9,0,0.0,"","L3,L4")raw",
            R"raw("2024-03-02 10:00:00","T3","O3","XXBTZEUR","forex","sell","limit",0.0003,70000.0,21,0.05,0.0,"initiated","L5")raw"};
    CHECK(TransactionParser::detectMode(moved) == Mode::Kraken);
    auto parsed = [](std::vector<std::string> lines) {
        TransactionParser parser(lines);
        parser.parseFromCsv(Mode::Kraken);
        CHECK(parser.getFailedLines() == 0);
        return parser.getTransactions();
    };
    const auto a = parsed(fixed), b = parsed(moved);
    CHECK(a.size() == 2 && b.size() == 2);
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        CHECK(a[i].getCurrencyType() == b[i].getCurrencyType());
        CHECK(a[i].getTransactionTypeString() == b[i].getTransactionTypeString());
        CHECK_NEAR(a[i].getAmount(), b[i].getAmount(), 1e-15);
        CHECK_NEAR(a[i].getNativeAmount(), b[i].getNativeAmount(), 1e-12);
        CHECK_NEAR(a[i].getFeeAmount(), b[i].getFeeAmount(), 1e-12);
    }
    // Without the margin column a trade cannot be told from a loaned position.
    CHECK(TransactionParser::detectMode({R"raw("txid","pair","time","type","cost","fee","vol")raw"}) != Mode::Kraken);
}

static void testMappedSigns();

void testKrakenCashReinvested() {
    testMappedSigns();
    SECTION("kraken: a buy pays from the cash its sales left, the rest is new money");
    auto lines = loadFixture("kraken_trades.csv");
    if (lines.empty()) return;
    const std::vector<std::string> trades{
            lines[0],
            R"("T1","O1","XXBTZEUR","2024-03-01 10:00:00","buy","limit",50000.0,100.0,0.0,0.002,0.0,"x","L1")",
            R"("T2","O2","XXBTZEUR","2024-03-02 10:00:00","sell","limit",60000.0,60.0,0.0,0.001,0.0,"x","L2")",
            R"("T3","O3","XETHZEUR","2024-03-03 10:00:00","buy","limit",3000.0,80.0,0.0,0.02,0.0,"x","L3")",
    };
    TransactionParser parser(trades);
    parser.parseFromCsv(Mode::Kraken);
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::Kraken);
    tm.processTransactions();
    tm.calculateWalletBalances();
    const auto &w = tm.getWallets();
    // The 60 back from the sale paid for the ETH first.
    CHECK_NEAR(static_cast<double>(w.at("EUR").getBalance()), 0.0, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("ETH").getMoneySpent()), 80.0, 1e-9);   // the coin's full cost
    // 100 + the 20 the cash did not cover.
    CHECK_NEAR(tm.getTotalMoneySpent(), 120.0, 1e-9);
    checkLedgersSurviveLoad(tm, "kraken-cash");
}

// The EUR cash wallet is shared: CDC's sale proceeds never pay a Kraken
// buy, only what Kraken's own sales left - also after a save + load and an
// append of the next Kraken file.
void testKrakenCashIsKrakensOwn() {
    SECTION("kraken: a buy draws only the cash Kraken's own sales left");
    auto lines = loadFixture("kraken_trades.csv");
    if (lines.empty()) return;
    auto tm = buildTmFromCdcLines({
            CDC_HEADER,
            "2024-02-01 10:00:00,x,BTC,1,,,EUR,40000,40000,crypto_purchase,",
            "2024-02-02 10:00:00,x,BTC,-0.5,EUR,500,EUR,500,500,crypto_viban_exchange,",
    });
    auto kraken = [&lines](std::vector<std::string> rows) {
        rows.insert(rows.begin(), lines[0]);
        TransactionParser parser(rows);
        parser.parseFromCsv(Mode::Kraken);
        return parser.getTransactions();
    };
    auto first = kraken({
            R"("T1","O1","XETHZEUR","2024-03-01 10:00:00","buy","limit",3000.0,80.0,0.0,0.02,0.0,"x","L1")",
            R"("T2","O2","XETHZEUR","2024-03-02 10:00:00","sell","limit",3000.0,30.0,0.0,0.01,0.0,"x","L2")",
    });
    tm->appendTransactions(first, Mode::Kraken);
    tm->calculateWalletBalances();
    // The 80 is new money (CDC's 500 stays); the 30 from the Kraken sale arrive.
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("EUR").getBalance()), 530.0, 1e-9);

    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_kraken_own_cash").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm->saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    auto second = kraken({
            R"("T3","O3","XETHZEUR","2024-03-03 10:00:00","buy","limit",3000.0,50.0,0.0,0.0166,0.0,"x","L3")",
    });
    loaded.appendTransactions(second, Mode::Kraken);
    loaded.calculateWalletBalances();
    // Only the 30 Kraken left pay; 20 of the 50 are new money.
    CHECK_NEAR(static_cast<double>(loaded.getWallets().at("EUR").getBalance()), 500.0, 1e-9);
    checkLedgersSurviveLoad(loaded, "kraken-own-cash");

    SECTION("kraken: a sale's cash pays once, the next buy finds only the rest");
    auto once = buildTmFromCdcLines({
            CDC_HEADER,
            "2024-02-01 10:00:00,x,BTC,1,,,EUR,40000,40000,crypto_purchase,",
            "2024-02-02 10:00:00,x,BTC,-0.5,EUR,500,EUR,500,500,crypto_viban_exchange,",
    });
    auto spree = kraken({
            R"("T1","O1","XETHZEUR","2024-03-01 10:00:00","buy","limit",3000.0,300.0,0.0,0.1,0.0,"x","L1")",
            R"("T2","O2","XETHZEUR","2024-03-02 10:00:00","sell","limit",3000.0,100.0,0.0,0.033,0.0,"x","L2")",
            R"("T3","O3","XETHZEUR","2024-03-03 10:00:00","buy","limit",3000.0,80.0,0.0,0.026,0.0,"x","L3")",
            R"("T4","O4","XETHZEUR","2024-03-04 10:00:00","buy","limit",3000.0,80.0,0.0,0.026,0.0,"x","L4")",
    });
    once->appendTransactions(spree, Mode::Kraken);
    once->calculateWalletBalances();
    // 80 and the last 20 of Kraken's 100; the 500 of the other exchange stay.
    CHECK_NEAR(static_cast<double>(once->getWallets().at("EUR").getBalance()), 500.0, 1e-9);
    checkLedgersSurviveLoad(*once, "kraken-cash-once");
}

static void testMappedSigns() {
    SECTION("mapped csv: a file that writes what left as positive, and trades signed either way");
    const auto rowsOf = [](const char *sign, const std::vector<std::string> &lines) {
        MappedCsv::Profile p;
        CHECK(MappedCsv::fromLine(std::string("MP;u-s;S;d=%3B|dc=.|c.date=Date|c.kind=Kind|c.asset=Asset|c.quantity=Qty|c.amount=Amount|"
                                              "k.Buy=BUY|k.Sell=SELL|k.Move=DEPOSIT|kd=IGNORE|sg=") + sign + "|cu=EUR|t=crypto|cl=1", p));
        const auto parsed = MappedCsv::parse(lines, p);
        CHECK(parsed.errors.empty());
        return parsed.rows;
    };
    const std::string head = "Date;Kind;Asset;Qty;Amount";
    const auto negated = rowsOf("negate", {head, "2024-02-01 10:00:00;Move;;;300", "2024-02-02 10:00:00;Move;;;-50",
                                           "2024-02-03 10:00:00;Buy;BTC;0.01;300", "2024-02-04 10:00:00;Sell;BTC;0.02;-500"});
    CHECK(negated.size() == 4);
    if (negated.size() == 4) {
        CHECK(negated[0].kind == MappedCsv::Kind::Withdrawal && negated[0].cash == -300.0);
        CHECK(negated[1].kind == MappedCsv::Kind::Deposit && negated[1].cash == 50.0);
        CHECK(negated[2].cash == -300.0 && negated[2].quantity == 0.01);
        CHECK(negated[3].cash == 500.0 && negated[3].quantity == -0.02);
    }
    const auto asIs = rowsOf("asis", {head, "2024-02-01 10:00:00;Move;;;300", "2024-02-03 10:00:00;Buy;BTC;0.01;-300"});
    CHECK(asIs.size() == 2 && asIs[0].kind == MappedCsv::Kind::Deposit && asIs[0].cash == 300.0);
    CHECK(asIs.size() == 2 && asIs[1].cash == -300.0 && asIs[1].quantity == 0.01);
}

// The outside wallet mirrors what left the inner wallets: a transfer out
// (negative amount) credits it. Outside wallets stay out of every total.
void testOutsideWalletDirection() {
    SECTION("outside wallet: a transfer out credits the outside wallet");
    auto tm = buildTmFromCdcLines({
            CDC_HEADER,
            "2024-02-01 10:00:00,x,ETH,1,,,EUR,3000,3000,crypto_purchase,",
            "2024-02-02 10:00:00,x,ETH,-0.25,,,EUR,750,750,crypto_transfer,",
    });
    CHECK_NEAR(static_cast<double>(tm->getWallets().at("ETH").getBalance()), 0.75, 1e-12);
    CHECK_NEAR(static_cast<double>(tm->getOutWallets().at("ETH").getBalance()), 0.25, 1e-12);
}

// Kraken's file order must not decide which buy the sale cash pays.
void testKrakenCashFileOrder() {
    SECTION("kraken: a buy listed before the sale that funded it still draws its cash");
    auto lines = loadFixture("kraken_trades.csv");
    if (lines.empty()) return;
    // (The coin sold came from elsewhere; only the cash matters here.)
    double spent[2] = {0, 0};
    for (const bool newestFirst: {false, true}) {
        std::vector<std::string> rows{
                R"("T2","O2","XETHZEUR","2024-03-02 10:00:00","sell","limit",3000.0,30.0,0.0,0.01,0.0,"x","L2")",
                R"("T3","O3","XETHZEUR","2024-03-03 10:00:00","buy","limit",3000.0,30.0,0.0,0.01,0.0,"x","L3")",
        };
        // Kraken writes its export newest first.
        if (newestFirst) std::reverse(rows.begin(), rows.end());
        rows.insert(rows.begin(), lines[0]);
        TransactionParser parser(rows);
        parser.parseFromCsv(Mode::Kraken);
        TransactionManager tm;
        tm.setTransactions(parser.getTransactions(), Mode::Kraken);
        tm.processTransactions();
        tm.calculateWalletBalances();
        // The sale's 30 pay the later buy: no EUR left over, in either order.
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 0.0, 1e-9);
        spent[newestFirst] = tm.getTotalMoneySpent();
    }
    CHECK_NEAR(spent[0], spent[1], 1e-9);
}

void testBlockPitNextToExchange() {
    SECTION("blockpit next to an exchange export: the rows BlockPit holds count once, in either order");
    const std::string header = "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;"
                               "Incoming Amount;Fee Asset (optional);Fee Amount (optional);Comment (optional);"
                               "Trx. ID (optional);Source Type;Source Name";
    const std::vector<std::string> blockPitLines{
            header,
            // The CDC buy, 30 s apart in BlockPit's clock.
            "01.03.2024 10:00:30;CDC;Trade;EUR;100;BTC;0.002;;;;b1;API;Crypto.com",
            // Only in BlockPit (another exchange).
            "05.03.2024 10:00:00;Kraken;Trade;EUR;50;ETH;0.02;;;;b2;API;Kraken",
    };
    const std::vector<std::string> cdcLines{
            CDC_HEADER,
            cdcLine("2024-03-01 10:00:00", "BTC", "0.002", "100", "crypto_purchase", "buy1"),
            // Same coin and day, another amount: no match.
            cdcLine("2024-03-01 10:00:10", "BTC", "0.001", "50", "crypto_purchase", "buy2"),
    };
    TransactionParser bp(blockPitLines);
    bp.parseFromCsv(Mode::BlockPit);
    TransactionParser cdc(std::vector<std::string>(cdcLines.begin() + 1, cdcLines.end()));
    cdc.parseFromCsv(Mode::CDC);
    for (const bool blockPitFirst: {false, true}) {
        TransactionManager tm;
        auto first = blockPitFirst ? bp.getTransactions() : cdc.getTransactions();
        auto second = blockPitFirst ? cdc.getTransactions() : bp.getTransactions();
        tm.setTransactions(first, blockPitFirst ? Mode::BlockPit : Mode::CDC);
        tm.processTransactions();
        tm.appendTransactions(second, blockPitFirst ? Mode::CDC : Mode::BlockPit);
        const auto &w = tm.getWallets();
        CHECK(tm.getTransactions().size() == 3);
        CHECK_NEAR(static_cast<double>(w.at("BTC").getBalance()), 0.003, 1e-12);
        CHECK_NEAR(static_cast<double>(w.at("ETH").getBalance()), 0.02, 1e-12);
        CHECK(tm.getDuplicateSkips() == 1);
    }

    SECTION("blockpit next to an exchange export: a coin under its later ticker is the same coin");
    // Terra Classic was LUNA until 2022-05-28; BlockPit names it LUNC throughout.
    TransactionParser bpLunc({header,
                              "07.04.2022 11:21:08;CDC;Interest;;;LUNC;0.5;;;;r1;CSV;Crypto.com",
                              "10.06.2022 11:21:08;CDC;Interest;;;LUNC;0.7;;;;r2;CSV;Crypto.com",
                              "01.06.2022 11:08:22;CDC;Airdrop;;;LUNA;0.3;;;;r3;CSV;Crypto.com"});
    bpLunc.parseFromCsv(Mode::BlockPit);
    TransactionParser cdcLuna({cdcLine("2022-04-07 11:21:08", "LUNA", "0.5", "40", "supercharger_reward_to_app_credited"),
                               // After the rename LUNA is another coin.
                               cdcLine("2022-06-10 11:21:08", "LUNA", "0.7", "1", "supercharger_reward_to_app_credited"),
                               // The new coin: LUNA2 at Crypto.com, LUNA in BlockPit.
                               cdcLine("2022-06-01 11:08:22", "LUNA2", "0.3", "1", "admin_wallet_credited")});
    cdcLuna.parseFromCsv(Mode::CDC);
    for (const bool blockPitFirst: {false, true}) {
        TransactionManager tm;
        auto first = blockPitFirst ? bpLunc.getTransactions() : cdcLuna.getTransactions();
        auto second = blockPitFirst ? cdcLuna.getTransactions() : bpLunc.getTransactions();
        tm.setTransactions(first, blockPitFirst ? Mode::BlockPit : Mode::CDC);
        tm.processTransactions();
        tm.appendTransactions(second, blockPitFirst ? Mode::CDC : Mode::BlockPit);
        CHECK(tm.getTransactions().size() == 4);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("LUNC").getBalance()), 1.2, 1e-9);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("LUNA").getBalance()), 1.0, 1e-9);
        CHECK(tm.getWallets().count("LUNA2") == 0);
    }
}

//! What survives when [other] is imported next to the BlockPit rows, in both orders.
static std::vector<std::vector<std::string>> survivorsNextToBlockPit(const std::vector<std::string> &blockPit,
                                                                     const std::vector<std::string> &other, Mode mode) {
    std::vector<std::vector<std::string>> out;
    for (const bool blockPitFirst: {true, false}) {
        CHECK(initWithData(blockPitFirst ? blockPit : other, blockPitFirst ? Mode::BlockPit : mode, "tests.log", 0));
        CHECK(appendWithData(blockPitFirst ? other : blockPit, blockPitFirst ? mode : Mode::BlockPit, "tests.log", 0));
        std::vector<std::string> kept;
        for (const auto &tx: DataHolder::getInstance().getTransactionManager()->getTransactions())
            if (tx.getSource() != RowSourceTag::kBlockPit) kept.push_back(tx.getTransactionTypeString() + " " + tx.getCurrencyType());
        std::sort(kept.begin(), kept.end());
        out.push_back(kept);
        clearAll();
    }
    return out;
}

void testBlockPitByDepot() {
    const std::string header = "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;"
                               "Incoming Amount;Fee Asset (optional);Fee Amount (optional);Comment (optional);"
                               "Trx. ID (optional);Source Type;Source Name";
    using Kept = std::vector<std::vector<std::string>>;
    SECTION("blockpit by depot: an equal trade at another exchange is another trade");
    const std::vector<std::string> cdc = {CDC_HEADER, cdcLine("2024-03-01 10:00:00", "BTC", "0.002", "100", "crypto_purchase", "buy1")};
    const auto at = [&](const char *integration) {
        return std::vector<std::string>{header, std::string("01.03.2024 10:00:30;") + integration + ";Trade;EUR;100;BTC;0.002;;;;b1;API;x"};
    };
    const auto kept = survivorsNextToBlockPit(at("Binance Depot"), cdc, Mode::CDC);
    CHECK(kept.size() == 2 && kept[0].size() == 1 && kept[1].size() == 1);
    CHECK(survivorsNextToBlockPit(at("Crypto.com App Depot"), cdc, Mode::CDC) == (Kept{{}, {}}));
    // A place under a name of the user's own may be this exchange.
    CHECK(survivorsNextToBlockPit(at("My coins"), cdc, Mode::CDC) == (Kept{{}, {}}));

    SECTION("blockpit by depot: the row of the same exchange is taken before one nobody can place");
    const std::vector<std::string> both = {header,
            "01.03.2024 10:00:10;My coins;Trade;EUR;100;BTC;0.002;;;;b1;API;x",
            "01.03.2024 10:00:30;Crypto.com App Depot;Trade;EUR;100;BTC;0.002;;;;b2;API;x"};
    CHECK(survivorsNextToBlockPit(both, cdc, Mode::CDC) == (Kept{{}, {}}));

    SECTION("blockpit by depot: an amount that differs by exactly the fee is the same row");
    const auto fee = [&](const char *integration, const char *in, const char *feeAmount) {
        return std::vector<std::string>{header, std::string("01.03.2024 10:00:30;") + integration + ";Trade;EUR;100;BTC;" + in +
                                                ";BTC;" + feeAmount + ";;b1;API;x"};
    };
    CHECK(survivorsNextToBlockPit(fee("Crypto.com App Depot", "0.002", "0.0001"), cdc, Mode::CDC) == (Kept{{}, {}}));
    // Not by some other amount, and not at a place nobody can name.
    CHECK(survivorsNextToBlockPit(fee("Crypto.com App Depot", "0.0021", "0.0002"), cdc, Mode::CDC)[0].size() == 1);
    CHECK(survivorsNextToBlockPit(fee("My coins", "0.002", "0.0001"), cdc, Mode::CDC)[0].size() == 1);

    SECTION("blockpit by depot: ... also on a restored or loaded model, which keeps no fee field");
    // aa11 stands in the address file too; BlockPit counts bb22's network fee apart.
    const auto address = loadFixture("onchain_btc.csv");
    const std::vector<std::string> sent = {header, "08.03.2024 12:30:00;My coins;Withdrawal;BTC;0.000048;;;BTC;0.000004;;bb22;API;x",
                                           "07.03.2024 09:00:00;My coins;Deposit;;;BTC;0.0002;;;;aa11;API;x"};
    const struct { std::vector<std::string> blockPit, other; Mode mode; } pairs[] = {
            {fee("Crypto.com App Depot", "0.002", "0.0001"), cdc, Mode::CDC}, {sent, address, Mode::Custom}};
    const auto model = [] {
        auto &tm = *DataHolder::getInstance().getTransactionManager();
        const Wallet &btc = tm.getWallets().at("BTC");
        char line[96];
        std::snprintf(line, sizeof(line), "%.8f;%.4f;%zu", static_cast<double>(btc.getBalance()), static_cast<double>(btc.getMoneySpent()),
                      tm.getTransactions().size());
        return std::string(line);
    };
    for (const auto &pair: pairs) {
        for (const bool save: {false, true}) {
            CHECK(initWithData(pair.blockPit, Mode::BlockPit, "tests.log", 0));
            CHECK(appendWithData(pair.other, pair.mode, "tests.log", 0));
            const auto live = model();
            const std::string dir = (std::filesystem::temp_directory_path() / "nf_fee_apart").string();
            const auto file = TextUtil::splitRaw(exportCsv(), '\n');
            std::filesystem::remove_all(dir);
            std::filesystem::create_directories(dir);
            CHECK(DataHolder::getInstance().getTransactionManager()->saveData(dir));
            clearAll();
            if (save) {
                auto loaded = std::make_unique<TransactionManager>();
                loaded->loadData(dir);
                DataHolder::getInstance().setTransactionManager(std::move(loaded));
            } else {
                CHECK(initWithData(file, Mode::OwnExport, "tests.log", 0));
            }
            CHECK(appendWithData(pair.other, pair.mode, "tests.log", 0));
            DataHolder::getInstance().getTransactionManager()->calculateWalletBalances();
            CHECK(model() == live);
            if (model() != live) printf("  live %s, again %s\n", live.c_str(), model().c_str());
            clearAll();
            std::filesystem::remove_all(dir);
        }
    }

    SECTION("own export: a swap's fee in a third coin stays a fee");
    CHECK(initWithData({header, "01.03.2024 10:00:00;Binance Depot;Trade;EUR;300;BNB;1;;;;s1;API;x",
                        "02.03.2024 10:00:00;Binance Depot;Trade;EUR;900;ETH;0.5;;;;s2;API;x",
                        "03.03.2024 10:00:00;Binance Depot;Trade;ETH;0.2;SOL;4;BNB;0.01;;s3;API;x"}, Mode::BlockPit, "tests.log", 0));
    CHECK(initWithData(TextUtil::splitRaw(exportCsv(), '\n'), Mode::OwnExport, "tests.log", 0));
    size_t fees = 0;
    for (const auto &tx: DataHolder::getInstance().getTransactionManager()->getWallets().at("BNB").transactionsView()) {
        if (tx.getCopyRole() != CopyRole::Fee) continue;
        ++fees;
        // No wallet of its own: a real id (0 = the first wallet of a process) can be the fee coin's.
        CHECK(tx.getFromWalletId() < 0);
    }
    CHECK(fees == 1);
    clearAll();

    SECTION("blockpit by depot: one exchange out of two files is one tax pool");
    // 1 ETH in the exchange's own file (its USD cost has no rate here: 0), 1 at 300 in BlockPit's, sold for 250:
    // one pool costs 150 each, a pool of its own 300.
    for (const auto &[integration, result]: {std::pair<const char *, const char *>{"Crypto.com App Depot", "100;0;0;100;"}, {"Binance Depot", "0;50;0;-50;"}}) {
        CHECK(initWithData({CDC_HEADER, cdcLine("2024-03-01 10:00:00", "ETH", "1", "100", "crypto_purchase", "p1")}, Mode::CDC, "tests.log", 0));
        CHECK(appendWithData({header, std::string("02.03.2024 10:00:00;") + integration + ";Trade;EUR;300;ETH;1;;;;t1;API;x",
                              std::string("03.03.2024 10:00:00;") + integration + ";Trade;ETH;1;EUR;250;;;;t2;API;x"},
                             Mode::BlockPit, "tests.log", 0));
        const auto tax = coreQuery("TAX;");
        CHECK(std::any_of(tax.begin(), tax.end(), [&, r = std::string(result)](const std::string &l) {
            return l.rfind("TY;2024;" + r, 0) == 0;
        }));
        clearAll();
    }

    SECTION("blockpit by depot: a synced address's row by its chain transaction, hours apart, one end of the transfer");
    // The fixture: aa11 in 0.0002 at 09:00, bb22 out 0.00005 at 12:30 the day after.
    const auto chain = loadFixture("onchain_btc.csv");
    const auto alone = [&] {
        CHECK(initWithData(chain, Mode::Custom, "tests.log", 0));
        const size_t n = DataHolder::getInstance().getTransactionManager()->getTransactions().size();
        clearAll();
        return n;
    }();
    const auto next = survivorsNextToBlockPit({header, "07.03.2024 05:00:00;Kraken _;Withdrawal;BTC;0.0002;;;;;;aa11;API;x",
                                               "07.03.2024 05:10:00;My coins;Deposit;;;BTC;0.0002;;;;aa11;API;x"}, chain, Mode::Custom);
    CHECK(next[0].size() == alone - 1 && next[1].size() == alone - 1);
    // Only the other end is known: the coins still arrived here.
    const auto other = survivorsNextToBlockPit({header, "07.03.2024 05:00:00;Kraken _;Withdrawal;BTC;0.0002;;;;;;aa11;API;x"},
                                               chain, Mode::Custom);
    CHECK(other[0].size() == alone && other[1].size() == alone);
}

void testBlockPitSwapCarriesCost() {
    SECTION("blockpit: a coin-to-coin swap moves the swapped coins' cost to the new coin");
    const std::vector<std::string> lines{
            "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;Incoming Amount;"
            "Fee Asset (optional);Fee Amount (optional);Comment (optional);Trx. ID (optional);Source Type;Source Name",
            // Newest first, as BlockPit exports.
            "20.03.2024 10:00:00;Kraken;Trade;ETH;0.5;SOL;10;;;;s2;API;Kraken",
            "10.03.2024 10:00:00;Kraken;Trade;BTC;0.1;ETH;1.5;;;;s1;API;Kraken",
            "01.03.2024 10:00:00;Kraken;Trade;EUR;6000;BTC;0.2;;;;b1;API;Kraken",
    };
    auto tm = buildTmFromBlockPitLines(lines);
    tm->calculateWalletBalances();
    const auto spent = [](TransactionManager &m, const char *coin) {
        return static_cast<double>(m.getWallets().at(coin).getMoneySpent());
    };
    // Half the BTC went: half its cost; a third of the ETH went on: a third of that.
    CHECK_NEAR(spent(*tm, "BTC"), 3000.0, 1e-6);
    CHECK_NEAR(spent(*tm, "ETH"), 2000.0, 1e-6);
    CHECK_NEAR(spent(*tm, "SOL"), 1000.0, 1e-6);
    CHECK_NEAR(static_cast<double>(tm->getTotalMoneySpent()), 6000.0, 1e-6);

    // What the swaps brought in, whatever left the wallet later.
    const auto swappedIn = [](TransactionManager &m, const char *coin) {
        const std::string head = "SI;" + std::to_string(m.getWallets().at(coin).getWalletId()) + ";";
        for (const auto &line: m.getSwappedIn())
            if (line.rfind(head, 0) == 0) return std::stod(line.substr(head.size()));
        return 0.0;
    };
    CHECK_NEAR(swappedIn(*tm, "BTC"), 0.0, 1e-6);
    CHECK_NEAR(swappedIn(*tm, "ETH"), 3000.0, 1e-6);
    CHECK_NEAR(swappedIn(*tm, "SOL"), 1000.0, 1e-6);

    // The same through the query the app asks.
    CHECK(initWithData(lines, Mode::BlockPit, "tests.log", 0));
    TransactionManager &live = *DataHolder::getInstance().getTransactionManager();
    CHECK(coreQuery("SWAPIN").size() == 2 && coreQuery("SWAPIN") == live.getSwappedIn());
    CHECK_NEAR(swappedIn(live, "ETH"), 3000.0, 1e-6);
    clearAll();

    // A save keeps the carried cost and the ledgers agree with it.
    const auto dir = (std::filesystem::temp_directory_path() / "nf_swap_cost").string();
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm->saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK_NEAR(swappedIn(loaded, "ETH"), 3000.0, 1e-6);
    for (const char *coin: {"BTC", "ETH", "SOL"}) {
        CHECK_NEAR(spent(loaded, coin), spent(*tm, coin), 1e-6);
        const Wallet &w = loaded.getWallets().at(coin);
        CHECK(w.getLedger().size() == w.getTransactions().size());
    }
    std::filesystem::remove_all(dir);

    SECTION("blockpit: a token migration (Merger Crypto) moves the old coin's cost to the new one");
    const std::vector<std::string> merger{
            lines.front(),
            "20.03.2024 10:00:00;Bitpanda;Deposit;;;VSN;490;;;Merger Crypto;m2;API;Bitpanda",
            "20.03.2024 10:00:00;Bitpanda;Withdrawal;BEST;100;;;;;Merger Crypto;m1;API;Bitpanda",
            "01.03.2024 10:00:00;Bitpanda;Trade;EUR;50;BEST;100;;;;b2;API;Bitpanda",
    };
    auto mtm = buildTmFromBlockPitLines(merger);
    mtm->calculateWalletBalances();
    CHECK_NEAR(spent(*mtm, "VSN"), 50.0, 1e-9);
    CHECK_NEAR(swappedIn(*mtm, "VSN"), 50.0, 1e-6);
    CHECK_NEAR(spent(*mtm, "BEST"), 0.0, 1e-9);
    CHECK_NEAR(static_cast<double>(mtm->getWallets().at("VSN").getBalance()), 490.0, 1e-9);

    SECTION("cdc: a coin migration moves the old coin's cost; both legs name a positive native");
    // The export's shape: newest first, the credit above the debit.
    const std::vector<std::string> cdc{
            CDC_HEADER,
            cdcLine("2022-05-29 10:39:40", "LUNC", "30", "7", "crypto_wallet_swap_credited"),
            cdcLine("2022-05-29 10:39:40", "LUNA", "-30", "8", "crypto_wallet_swap_debited"),
            cdcLine("2022-01-01 10:00:00", "LUNA", "40", "100", "crypto_purchase"),
    };
    auto ctm = buildTmFromCdcLines(cdc);
    CHECK_NEAR(spent(*ctm, "LUNA"), 25.0, 1e-9);
    CHECK_NEAR(spent(*ctm, "LUNC"), 75.0, 1e-9);
    CHECK_NEAR(static_cast<double>(ctm->getWallets().at("LUNA").getBalance()), 10.0, 1e-9);
    CHECK_NEAR(static_cast<double>(ctm->getWallets().at("LUNC").getBalance()), 30.0, 1e-9);
    // The rows keep the export's values.
    for (const auto &tx: ctm->getTransactions()) {
        if (tx.getTransactionType() == crypto_wallet_swap_debited)
            CHECK_NEAR(static_cast<double>(tx.getNativeAmount()), 8.0, 1e-9);
        if (tx.getTransactionType() == crypto_wallet_swap_credited)
            CHECK_NEAR(static_cast<double>(tx.getNativeAmount()), 7.0, 1e-9);
    }
    checkLedgersSurviveLoad(*ctm, "cdc_migration");

    SECTION("cdc: a migration credit without its debit keeps the export's value");
    auto lone = buildTmFromCdcLines(
            {CDC_HEADER, cdcLine("2022-05-29 10:39:40", "LUNC", "30", "7", "crypto_wallet_swap_credited")});
    CHECK_NEAR(spent(*lone, "LUNC"), 7.0, 1e-9);
    CHECK_NEAR(static_cast<double>(lone->getWallets().at("LUNC").getBonusBalance()), 0.0, 1e-12);

    SECTION("a coin migration moves the old coin's rewards, not the whole balance");
    const auto rewards = [](TransactionManager &m, const char *coin) {
        return static_cast<double>(m.getWallets().at(coin).getBonusBalance());
    };
    // Bought coins only: neither side is a reward.
    CHECK_NEAR(rewards(*ctm, "LUNA"), 0.0, 1e-12);
    CHECK_NEAR(rewards(*ctm, "LUNC"), 0.0, 1e-12);
    // 30 bought + 10 earned, half of it migrates 1:100: half the rewards go along, in new units.
    auto part = buildTmFromCdcLines({
            CDC_HEADER,
            cdcLine("2022-05-29 10:39:40", "NEW", "2000", "7", "crypto_wallet_swap_credited"),
            cdcLine("2022-05-29 10:39:40", "OLD", "-20", "8", "crypto_wallet_swap_debited"),
            cdcLine("2022-02-01 10:00:00", "OLD", "10", "9", "crypto_earn_interest_paid"),
            cdcLine("2022-01-01 10:00:00", "OLD", "30", "100", "crypto_purchase"),
    });
    CHECK_NEAR(rewards(*part, "OLD"), 5.0, 1e-9);
    CHECK_NEAR(rewards(*part, "NEW"), 500.0, 1e-9);
    checkLedgersSurviveLoad(*part, "cdc_migration_rewards");
    // Rewards sold before stay with the old coin: no more than what moved can be one.
    auto sold = buildTmFromCdcLines({
            CDC_HEADER,
            cdcLine("2022-05-29 10:39:40", "NEW", "4", "7", "crypto_wallet_swap_credited"),
            cdcLine("2022-05-29 10:39:40", "OLD", "-4", "8", "crypto_wallet_swap_debited"),
            cdcLine("2022-03-01 10:00:00", "OLD", "-6", "6", "crypto_withdrawal"),
            cdcLine("2022-02-01 10:00:00", "OLD", "10", "9", "crypto_earn_interest_paid"),
    });
    CHECK_NEAR(rewards(*sold, "OLD"), 6.0, 1e-9);
    CHECK_NEAR(rewards(*sold, "NEW"), 4.0, 1e-9);
    // The same through BlockPit.
    auto bpm = buildTmFromBlockPitLines({
            lines.front(),
            "20.03.2024 10:00:00;Bitpanda;Deposit;;;VSN;490;;;Merger Crypto;m2;API;Bitpanda",
            "20.03.2024 10:00:00;Bitpanda;Withdrawal;BEST;100;;;;;Merger Crypto;m1;API;Bitpanda",
            "02.03.2024 10:00:00;Bitpanda;Airdrop;;;BEST;50;;;;b3;API;Bitpanda",
            "01.03.2024 10:00:00;Bitpanda;Trade;EUR;50;BEST;50;;;;b2;API;Bitpanda",
    });
    CHECK_NEAR(rewards(*bpm, "BEST"), 0.0, 1e-9);
    CHECK_NEAR(rewards(*bpm, "VSN"), 245.0, 1e-9);
}

void testSwapCostInDateOrder() {
    using Lines = std::vector<std::string>;
    const auto add = [](TransactionManager &m, const Lines &rows) {
        Lines data{blockPitHeader()};
        data.insert(data.end(), rows.begin(), rows.end());
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::BlockPit);
        m.appendTransactions(parser.getTransactions(), Mode::BlockPit);
    };
    const auto build = [&](const Lines &first, const Lines &second) {
        Lines data{blockPitHeader()};
        data.insert(data.end(), first.begin(), first.end());
        auto tm = buildTmFromBlockPitLines(data);
        if (!second.empty()) add(*tm, second);
        return tm;
    };
    const auto spent = [](TransactionManager &m, const char *coin) {
        return static_cast<double>(m.getWallets().at(coin).getMoneySpent());
    };
    const auto rewards = [](TransactionManager &m, const char *coin) {
        return static_cast<double>(m.getWallets().at(coin).getBonusBalance());
    };

    SECTION("swap cost: an older file with a swap moves the cost of its own day, whatever came first");
    const Lines older{bpLine("02.01.2022 10:00:00", "Kraken", "Trade", "BTC", "1", "ETH", "10"),
                      bpLine("01.01.2022 10:00:00", "Kraken", "Trade", "EUR", "20000", "BTC", "1")};
    const Lines newer{bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "EUR", "60000", "BTC", "1")};
    for (const auto &tm: {build(older, newer), build(newer, older)}) {
        CHECK_NEAR(spent(*tm, "BTC"), 60000.0, 1e-6);
        CHECK_NEAR(spent(*tm, "ETH"), 20000.0, 1e-6);
        tm->calculateWalletBalances();
        CHECK_NEAR(static_cast<double>(tm->getTotalMoneySpent()), 80000.0, 1e-6);
        CHECK_NEAR(static_cast<double>(tm->getWallets().at("BTC").getBalance()), 1.0, 1e-12);
        checkLedgersSurviveLoad(*tm, "swap_date_order");
    }

    SECTION("swap cost: the file with the purchase may come after the one with the swap");
    const Lines swaps{bpLine("03.01.2022 10:00:00", "Kraken", "Trade", "ETH", "5", "SOL", "50"), older[0]};
    auto late = build(swaps, {older[1]});
    CHECK_NEAR(spent(*late, "BTC"), 0.0, 1e-6);
    CHECK_NEAR(spent(*late, "ETH"), 10000.0, 1e-6);
    CHECK_NEAR(spent(*late, "SOL"), 10000.0, 1e-6);

    SECTION("swap cost: a purchase in the second of the swap comes before it");
    auto tie = build({bpLine("20.03.2024 10:00:00", "Kraken", "Trade", "USDT", "110", "SOL", "1"),
                      bpLine("20.03.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "USDT", "110")}, {});
    CHECK_NEAR(spent(*tie, "SOL"), 100.0, 1e-9);
    CHECK_NEAR(spent(*tie, "USDT"), 0.0, 1e-9);

    SECTION("swap cost: a migration in an older file takes the cost and rewards of its own day");
    const Lines merger{bpLine("20.03.2022 10:00:00", "Bitpanda", "Deposit", "", "", "VSN", "100", "", "", "Merger Crypto"),
                       bpLine("20.03.2022 10:00:00", "Bitpanda", "Withdrawal", "BEST", "10", "", "", "", "", "Merger Crypto"),
                       bpLine("02.03.2022 10:00:00", "Bitpanda", "Airdrop", "", "", "BEST", "5"),
                       bpLine("01.03.2022 10:00:00", "Bitpanda", "Trade", "EUR", "50", "BEST", "5")};
    const Lines again{bpLine("01.03.2024 10:00:00", "Bitpanda", "Trade", "EUR", "900", "BEST", "10")};
    for (const auto &tm: {build(merger, again), build(again, merger)}) {
        CHECK_NEAR(spent(*tm, "BEST"), 900.0, 1e-6);
        CHECK_NEAR(spent(*tm, "VSN"), 50.0, 1e-6);
        CHECK_NEAR(rewards(*tm, "BEST"), 0.0, 1e-9);
        CHECK_NEAR(rewards(*tm, "VSN"), 50.0, 1e-9);
        checkLedgersSurviveLoad(*tm, "migration_date_order");
    }

    SECTION("swap cost: data booked in the wrong order is put right on load, a second load moves nothing");
    auto stale = build(older, newer);
    // What the older build booked: both coins at 40000.
    for (const char *coin: {"BTC", "ETH"}) {
        auto &wallet = const_cast<Wallet &>(stale->getWallets().at(coin));
        for (size_t i = 0; i < wallet.transactionsView().size(); ++i)
            if (wallet.transactionsView()[i].getTransactionType() == STRING)
                wallet.setRowCost(i, std::string(coin) == "BTC" ? -40000.0L : 40000.0L, 0.0L);
        CHECK_NEAR(spent(*stale, coin), 40000.0, 1e-6);
    }
    const auto dir = (std::filesystem::temp_directory_path() / "nf_swap_repair").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(stale->saveData(dir));
    TransactionManager restored;
    restored.loadData(dir);
    std::filesystem::remove_all(dir);
    CHECK_NEAR(spent(restored, "BTC"), 60000.0, 1e-6);
    CHECK_NEAR(spent(restored, "ETH"), 20000.0, 1e-6);
    checkLedgersSurviveLoad(restored, "swap_repaired");

    SECTION("swap cost: a removed purchase takes its share of the moved cost along");
    auto cut = build({bpLine("03.01.2022 10:00:00", "Kraken", "Trade", "BTC", "1", "ETH", "10"),
                      bpLine("02.01.2022 10:00:00", "Kraken", "Trade", "EUR", "30000", "BTC", "1", "", "", "", "gone1"),
                      bpLine("01.01.2022 10:00:00", "Kraken", "Trade", "EUR", "20000", "BTC", "1")}, {});
    CHECK_NEAR(spent(*cut, "ETH"), 25000.0, 1e-6);
    CHECK(cut->removeTransactionsByHashPrefix("gone1") == 1);
    CHECK_NEAR(spent(*cut, "ETH"), 20000.0, 1e-6);
    CHECK_NEAR(spent(*cut, "BTC"), 0.0, 1e-6);

    SECTION("swap cost: a purchase from a mapped file funds the swap booked before it");
    MappedCsv::Profile broker;
    broker.id = "u9";
    broker.name = "Broker";
    broker.delimiter = ';';
    broker.dateFormat = "auto";
    broker.columns = {{"date", "Date"}, {"amount", "Amount"}, {"asset", "Asset"}, {"quantity", "Quantity"}};
    broker.defaultKind = MappedCsv::Kind::Buy;
    auto mapped = build({older[0]}, {});
    CHECK_NEAR(spent(*mapped, "ETH"), 0.0, 1e-9);
    CHECK(mapped->importMapped({"Date;Amount;Asset;Quantity", "2022-01-01;-20000.00;BTC;1.0"}, broker) == 1);
    CHECK_NEAR(spent(*mapped, "ETH"), 20000.0, 1e-6);
    CHECK_NEAR(spent(*mapped, "BTC"), 0.0, 1e-6);

    SECTION("swap cost: of two swaps in one second the one that pays the other comes first");
    auto chain = build({bpLine("20.03.2024 10:00:00", "Kraken", "Trade", "USDT", "110", "SOL", "1"),
                        bpLine("20.03.2024 10:00:00", "Kraken", "Trade", "BTC", "1", "USDT", "110"),
                        bpLine("01.03.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "BTC", "1")}, {});
    CHECK_NEAR(spent(*chain, "SOL"), 100.0, 1e-9);
    CHECK_NEAR(spent(*chain, "USDT"), 0.0, 1e-9);

    SECTION("swap cost: a migration's fee in a third coin is no second migrated coin");
    for (const bool onCredit: {false, true}) {
        const char *feeCoin = "BEST", *fee = "5";
        auto feeTm = build({bpLine("20.03.2024 10:00:00", "Bitpanda", "Deposit", "", "", "NEW", "20",
                                   onCredit ? feeCoin : "", onCredit ? fee : "", "Merger Crypto"),
                            bpLine("20.03.2024 10:00:00", "Bitpanda", "Withdrawal", "OLD", "10", "", "",
                                   onCredit ? "" : feeCoin, onCredit ? "" : fee, "Merger Crypto"),
                            bpLine("03.03.2024 10:00:00", "Bitpanda", "Airdrop", "", "", "OLD", "5"),
                            bpLine("02.03.2024 10:00:00", "Bitpanda", "Trade", "EUR", "50", "BEST", "50"),
                            bpLine("01.03.2024 10:00:00", "Bitpanda", "Trade", "EUR", "100", "OLD", "5")}, {});
        CHECK_NEAR(spent(*feeTm, "NEW"), 100.0, 1e-9);
        CHECK_NEAR(spent(*feeTm, "OLD"), 0.0, 1e-9);
        CHECK_NEAR(spent(*feeTm, "BEST"), 50.0, 1e-9);
        CHECK_NEAR(rewards(*feeTm, "NEW"), 10.0, 1e-9);
        CHECK_NEAR(static_cast<double>(feeTm->getWallets().at("BEST").getBalance()), 45.0, 1e-9);
        checkLedgersSurviveLoad(*feeTm, "migration_third_fee");
    }

    SECTION("swap cost: a coin swapped into itself keeps its amount and cost in the walk");
    TransactionParser staked({loadFixture("kraken_trades.csv").front(),
                              R"("T1","O1","XETHZEUR","2024-03-01 10:00:00","buy","limit",1000.0,2000.0,0.0,2.0,0.0,"x","L1")",
                              R"("T2","O2","ETH2.SETH","2024-03-02 10:00:00","sell","limit",1.0,2.0,0.0,2.0,0.0,"x","L2")",
                              R"("T3","O3","SOLETH","2024-03-03 10:00:00","buy","limit",0.1,1.0,0.0,10.0,0.0,"x","L3")"});
    staked.parseFromCsv(Mode::Kraken);
    CHECK(staked.getFailedLines() == 0);
    TransactionManager self;
    self.setTransactions(staked.getTransactions(), Mode::Kraken);
    self.processTransactions();
    CHECK_NEAR(static_cast<double>(self.getWallets().at("ETH").getBalance()), 1.0, 1e-12);
    CHECK_NEAR(spent(self, "ETH"), 1000.0, 1e-9);
    CHECK_NEAR(spent(self, "SOL"), 1000.0, 1e-9);
    checkLedgersSurviveLoad(self, "self_swap");
    // Both copies of the row leave with it.
    auto both = build({bpLine("03.03.2024 10:00:00", "Kraken", "Trade", "ETH", "1", "SOL", "10"),
                       bpLine("02.03.2024 10:00:00", "Kraken", "Trade", "ETH", "2", "ETH", "2", "", "", "", "self1"),
                       bpLine("01.03.2024 10:00:00", "Kraken", "Trade", "EUR", "2000", "ETH", "2")}, {});
    CHECK_NEAR(spent(*both, "SOL"), 1000.0, 1e-9);
    CHECK(both->removeTransactionsByHashPrefix("self1") == 1);
    CHECK(both->getWallets().at("ETH").getTransactions().size() == 2);
    CHECK_NEAR(static_cast<double>(both->getWallets().at("ETH").getBalance()), 1.0, 1e-12);
    CHECK_NEAR(spent(*both, "SOL"), 1000.0, 1e-9);
}

void testSwapRowsKeepTheirParsedValue() {
    SECTION("swap rows: the row's EUR value survives a save, the moved cost stays in the wallets");
    const std::string header = "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;"
                               "Incoming Amount;Fee Asset (optional);Fee Amount (optional);Comment (optional);"
                               "Trx. ID (optional);Source Type;Source Name";
    const std::vector<std::string> lines{
            header,
            "20.03.2024 10:00:00;Bitpanda;Deposit;;;VSN;490;;;Merger Crypto;m2;API;Bitpanda",
            "20.03.2024 10:00:00;Bitpanda;Withdrawal;BEST;100;;;;;Merger Crypto;m1;API;Bitpanda",
            "10.03.2024 10:00:00;Kraken;Trade;BTC;0.1;ETH;1.5;;;;s1;API;Kraken",
            "02.03.2024 10:00:00;Bitpanda;Trade;EUR;50;BEST;100;;;;b2;API;Bitpanda",
            "01.03.2024 10:00:00;Kraken;Trade;EUR;6000;BTC;0.2;;;;b1;API;Kraken",
    };
    auto tm = buildTmFromBlockPitLines(lines);
    const auto values = [](TransactionManager &m) {
        std::multiset<std::string> out;
        for (const auto &tx: m.getTransactions())
            out.insert(tx.getTransactionHash() + "|" + tx.getCurrencyType() + "|" +
                       std::to_string(static_cast<double>(tx.getNativeAmount())));
        return out;
    };
    const auto parsed = values(*tm);
    CHECK(parsed.size() == 5);

    const auto dir = (std::filesystem::temp_directory_path() / "nf_swap_rows").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(tm->saveData(dir));
    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(values(loaded) == parsed);
    CHECK_NEAR(static_cast<double>(loaded.getWallets().at("ETH").getMoneySpent()), 3000.0, 1e-6);
    CHECK_NEAR(static_cast<double>(loaded.getWallets().at("VSN").getMoneySpent()), 50.0, 1e-6);
    // A second round changes nothing (no row twice).
    CHECK(loaded.saveData(dir));
    TransactionManager again;
    again.loadData(dir);
    CHECK(values(again) == parsed);

    // A save from before the rows were kept: the moved cost is taken off the BlockPit row.
    TransactionManagerState state;
    CHECK(BinaryUtil::readStateFile(dir + "state", state) > 0);
    CHECK(state.unbookedTransactions.size() == 3);
    state.unbookedTransactions.clear();
    CHECK(BinaryUtil::writeStateFile(dir + "state", state, false));
    TransactionManager old;
    old.loadData(dir);
    CHECK(values(old) == parsed);
    CHECK_NEAR(static_cast<double>(old.getWallets().at("ETH").getMoneySpent()), 3000.0, 1e-6);
    std::filesystem::remove_all(dir);

    // The app's own export carries the parsed row too.
    std::tm now{};
    now.tm_year = 124;
    now.tm_mday = 1;
    std::vector<std::string> file;
    std::istringstream text(CsvExport::buildCsvFile(*tm, BalanceSheet(), now));
    for (std::string line; std::getline(text, line);) file.push_back(line);
    TransactionManager restored;
    std::string sheet;
    CHECK(restored.restoreOwnExport(file, sheet) > 0);
    CHECK(values(restored) == parsed);
    CHECK_NEAR(static_cast<double>(restored.getWallets().at("ETH").getMoneySpent()), 3000.0, 1e-6);
    // Every row still names its coin's wallet (the app lists a wallet's rows by it).
    for (TransactionManager *m: {&loaded, &restored}) {
        for (const auto &tx: m->getTransactions())
            CHECK(tx.getWalletId() == m->getWallets().at(tx.getCurrencyType()).getWalletId());
    }
}

void testBlockPitForeignFiat() {
    SECTION("blockpit: a USD trade costs EUR at the day's rate, the USD cash stays USD");
    const std::string header = "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;Incoming Asset;"
                               "Incoming Amount;Fee Asset (optional);Fee Amount (optional);Comment (optional);"
                               "Trx. ID (optional);Source Type;Source Name";
    const std::vector<std::string> lines{
            header,
            "01.03.2024 10:00:00;Kraken;Trade;USD;200;BTC;0.004;;;;t1;API;Kraken",
            "20.03.2024 10:00:00;Kraken;Trade;BTC;0.001;USD;60;;;;t2;API;Kraken",
    };
    TransactionParser::setFxRates({"USD;2024-03-01;0.9"});
    auto tm = buildTmFromBlockPitLines(lines);
    TransactionParser::setFxRates({});
    const auto &txs = tm->getTransactions();
    CHECK(txs.size() == 2);
    if (txs.size() != 2) return;
    CHECK_NEAR(static_cast<double>(txs[0].getNativeAmount()), 180.0, 1e-9);
    CHECK(txs[0].getNotes().rfind("EUR (USD 200) | ", 0) == 0);
    // No rate for the sale yet: the code leads the notes, FXNEEDS sees it.
    CHECK(txs[1].getNotes().rfind("USD | ", 0) == 0);
    const auto &w = tm->getWallets();
    CHECK_NEAR(w.at("USD").getBalance(), -140.0, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("BTC").getMoneySpent()), 180.0 - 60.0, 1e-9);

    // A EUR row's notes start with its source, which is no currency code:
    // nothing to convert, nothing counted as waiting for a rate.
    BaseTransaction eur;
    eur.parseBlockPit("01.03.2024 10:00:00;Kraken;Trade;EUR;100;BTC;0.002;;;;t3;API;Kraken");
    CHECK(eur.getNotes() == "Source: Kraken");
    CHECK(TransactionParser::convertNativeToEur(eur));
    CHECK(eur.getNotes() == "Source: Kraken");
    CHECK_NEAR(static_cast<double>(eur.getNativeAmount()), 100.0, 1e-9);
}

void testBlockPitFixture() {
    SECTION("fixture: BlockPit export (CRLF)");
    auto lines = loadFixture("blockpit_export.csv");
    if (lines.empty()) return;
    CHECK(lines[0].back() == '\r');                 // real exports are CRLF
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::BlockPit);
    CHECK(parser.getTransactions().size() == 14);
    CHECK(parser.getFailedLines() == 1);
    auto tm = buildTmFromBlockPitLines(lines);
    const auto &w = tm->getWallets();
    CHECK(w.size() == 9);
    CHECK_NEAR(w.at("KFEE").getBalance(), 1.49, 1e-9);    // 30 gift - 28.51 fee
    CHECK_NEAR(w.at("SCX").getBalance(), 0.5, 1e-12);
    CHECK_NEAR(w.at("SCX").getBonusBalance(), 0.5, 1e-12);
    CHECK_NEAR(w.at("ETH").getBalance(), 0.0005, 1e-12);  // Staking: balance and bonus
    CHECK_NEAR(w.at("ETH").getBonusBalance(), 0.0005, 1e-12);
    CHECK_NEAR(w.at("BTC").getBalance(), 0.00321752, 1e-12);
    CHECK_NEAR(w.at("BTC").getMoneySpent(), 150.8298, 1e-9);
    CHECK_NEAR(w.at("EUR").getBalance(), -120.8298, 1e-9);
    CHECK_NEAR(w.at("Laptop").getBalance(), -4.95974, 1e-12);   // swap debit
    CHECK_NEAR(w.at("BCH").getBalance(), 0.0729602, 1e-12);
    CHECK_NEAR(w.at("CRO").getBalance(), 1.25, 1e-9);
    CHECK_NEAR(w.at("CRO").getBonusBalance(), 2.5, 1e-9);
    CHECK_NEAR(w.at("USDT").getBalance(), 49.0, 1e-9);        // 50 airdrop - 1 fee
    CHECK_NEAR(w.at("USDT").getBonusBalance(), 49.0, 1e-9);
    double spent = 0.0, bonus = 0.0;
    for (const auto &wc: w) {
        spent += wc.second.getMoneySpent();
        bonus += wc.second.getBonusBalance();
    }
    CHECK_NEAR(spent, 150.8298, 1e-9);
    CHECK_NEAR(bonus, 52.0005, 1e-9);
    const auto &out = tm->getOutWallets();
    CHECK(out.size() == 1);                       // only BCH left the inner wallets
    CHECK_NEAR(out.at("BCH").getBalance(), -0.05, 1e-12);
}

// Import/restore state contract on the C surface — the exact sequence the
// Firebase restore runs (init -> clearAll -> set*Data). Pins, at the API
// level the app binds, that the set*Data functions are pure appenders
// (a second sequence onto a live core accumulates), that clearAll() is
// the only reset (every container empty, both active-mode flags down,
// hence getActiveModes()==0), that a set*Data sequence AFTER clearAll is
// a REPLACE (no residue from the cleared state), and the load-bearing
// order: clearAll() goes through DataHolder::getTransactionManager(),
// which throws without a TM, so it is only safe AFTER init() has created
// the TM (a reversed order would carry the exception across the C
// boundary = terminate). It starts from a cold (never initialized)
// DataHolder.
void testImportStateSemantics() {
    DataHolder::getInstance().resetForTests();
    SECTION("import state: init/clearAll/set*Data contract on the C surface");

    // Cold core: init creates the TM even when there is no saved data to
    // load (returns false then), and clearAll() must be safe immediately
    // after it (no-op on an empty TM, no throw across the C boundary).
    CHECK(!init("tests.log", ""));
    clearAll();
    CHECK(getActiveModes() == 0);
    CHECK(getWalletsAsStrings().empty());
    CHECK(getTransactionsAsStrings().empty());

    // State A: one crypto wallet + one tx, one card wallet + one card tx.
    setWalletData({walletDataXml(1, "BTC", 2.5)});
    setTransactionData({txDataXml(10, "BTC", 2.5)});
    setCardWalletData({walletDataXml(100, "CRO", 72.0)});
    setCardTransactionData({txDataXml(20, "EUR", -72.0)});
    CHECK(getActiveModes() == 3);
    CHECK(getWalletsAsStrings().size() == 1);
    CHECK(getWalletsAsStrings()[0].find("<currencyType>BTC</currencyType>")
          != std::string::npos);
    CHECK(getTransactionsAsStrings().size() == 1);
    CHECK(getCardWalletsAsStrings().size() == 1);
    CHECK(getCardTransactionsAsStrings().size() == 1);

    // APPEND — the as-is contract: a set*Data sequence WITHOUT clearAll
    // accumulates onto the live state (new wallet keys add, transactions
    // always append, the monotonic active-mode flags stay on).
    setWalletData({walletDataXml(2, "ETH", 1.0)});
    setTransactionData({txDataXml(11, "ETH", 1.0)});
    setCardWalletData({walletDataXml(101, "VISA", 10.0)});
    setCardTransactionData({txDataXml(21, "EUR", -10.0)});
    CHECK(getActiveModes() == 3);
    CHECK(getWalletsAsStrings().size() == 2);
    CHECK(getWalletsAsStrings()[0].find("<currencyType>BTC</currencyType>")
          != std::string::npos);
    CHECK(getWalletsAsStrings()[1].find("<currencyType>ETH</currencyType>")
          != std::string::npos);
    CHECK(getTransactionsAsStrings().size() == 2);
    CHECK(getCardWalletsAsStrings().size() == 2);
    CHECK(getCardTransactionsAsStrings().size() == 2);

    // The reset: clearAll() empties every container and drops both
    // active-mode flags (getActiveModes counts exactly those two).
    clearAll();
    CHECK(getActiveModes() == 0);
    CHECK(getWalletsAsStrings().empty());
    CHECK(getTransactionsAsStrings().empty());
    CHECK(getCardWalletsAsStrings().empty());
    CHECK(getCardTransactionsAsStrings().empty());

    // REPLACE: a set*Data sequence after clearAll rebuilds the state from
    // its own entries alone — no BTC/ETH (A) or VISA (B) residue.
    setWalletData({walletDataXml(3, "USDC", 40.0)});
    setTransactionData({txDataXml(30, "USDC", 40.0)});
    setCardWalletData({walletDataXml(102, "MC", 5.0)});
    setCardTransactionData({txDataXml(31, "EUR", -5.0)});
    CHECK(getActiveModes() == 3);
    CHECK(getWalletsAsStrings().size() == 1);
    CHECK(getWalletsAsStrings()[0].find("<currencyType>USDC</currencyType>")
          != std::string::npos);
    CHECK(getWalletsAsStrings()[0].find("BTC") == std::string::npos);
    CHECK(getTransactionsAsStrings().size() == 1);
    CHECK(getTransactionsAsStrings()[0].find("<transactionId>30</transactionId>")
          != std::string::npos);
    CHECK(getCardWalletsAsStrings().size() == 1);
    CHECK(getCardWalletsAsStrings()[0].find("<currencyType>MC</currencyType>")
          != std::string::npos);
    CHECK(getCardTransactionsAsStrings().size() == 1);

    // The net-worth snapshot on the C surface: the core injects its own
    // current EUR wallet value (the internal EUR buffer INCLUDED - there
    // is none in this state, USDC only) into the sheet's snapshot; the
    // caller sees the line only. A future liability start keeps the
    // balance the full principal, determinate on the wall clock.
    {
        calculateBalances();   // builds the currency order
        const auto &curs = getCurrencies();
        std::vector<double> prices(curs.size(), 0.0);
        for (size_t i = 0; i < curs.size(); i++) {
            if (curs[i] == "USDC") prices[i] = 1.0;
        }
        setPrice(prices);   // 40 USDC @ 1.0 = 40
        CHECK(sheetSet("L;cs-1;Future;2500;0;2035-01-01;-;-"));
        CHECK(sheetSet("A;cs-2;Car;VEHICLE;7000;2026-01-01T12:00:00;-"));
        const std::vector<std::string> snap = sheetSnapshot();
        CHECK(snap[0] == "NW;40;7000;2500;4540");
        // calculateBalances recorded today's sheet value (before the two entries).
        CHECK(snap.size() == 2 && snap[1].rfind("SV;", 0) == 0 && snap[1].substr(snap[1].rfind(';')) == ";0");
        CHECK(sheetDelete("Lcs-1"));
        CHECK(sheetDelete("Acs-2"));   // leave the holder state clean
    }
}

// The cloud restore's set*Data state (wallet balances, rows outside the
// wallets) is saved as the next start's state: a load gives it back whole.
void testRestoredStateSurvivesLoad() {
    DataHolder::getInstance().resetForTests();
    SECTION("import state: a set*Data restore survives save + load");
    const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_restore_load").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    CHECK(!init("tests.log", ""));
    clearAll();
    setTransactionData({txDataXml(40, "BTC", 0.5)});
    setWalletData({walletDataXml(4, "BTC", 0.5)});
    setCardWalletData({walletDataXml(104, "Shop", 12.0)});
    setCardTransactionData({txDataXml(41, "EUR", -12.0)});
    calculateBalances();
    const auto wallets = getWalletsAsStrings();
    const auto txs = getTransactionsAsStrings();
    const auto cardTxs = getCardTransactionsAsStrings();
    CHECK(save(dir));

    DataHolder::getInstance().resetForTests();
    CHECK(init("tests.log", dir));
    calculateBalances();
    CHECK(getActiveModes() == 3);
    CHECK(getWalletsAsStrings() == wallets);
    CHECK(getTransactionsAsStrings() == txs);
    CHECK(getCardTransactionsAsStrings() == cardTxs);
    DataHolder::getInstance().resetForTests();
}

// A set*Data restore lists its currencies at once: setPrice pairs its
// prices with getCurrencies(), so prices pushed before the next
// calculateBalances must not be dropped.
void testRestoredCurrenciesTakePrices() {
    DataHolder::getInstance().resetForTests();
    SECTION("import state: prices right after a set*Data restore");
    CHECK(!init("tests.log", ""));
    clearAll();
    setTransactionData({txDataXml(50, "BTC", 0.5), txDataXml(51, "ETH", 2.0)});
    setWalletData({walletDataXml(5, "BTC", 0.5), walletDataXml(6, "ETH", 2.0)});
    const auto curs = getCurrencies();
    CHECK(curs.size() == 2);
    std::vector<double> prices(curs.size(), 0.0);
    for (size_t i = 0; i < curs.size(); i++) prices[i] = curs[i] == "BTC" ? 80000.0 : 3000.0;
    setPrice(prices);
    calculateBalances();
    CHECK(std::fabs(getTotalValueOfAssets() - 46000.0) < 1e-6);   // 0.5 x 80000 + 2 x 3000
    DataHolder::getInstance().resetForTests();
}

// The dlsym surface — the C API the CLI tester loads via dlopen. Pins the
// C linkage of the three series accessors: taking the addresses below only
// LINKS if the definitions in library.cpp (compiled into this target)
// carry C linkage (the extern "C" declarations in library.h). A regression
// to C++ linkage / mangled exports fails this target's link with an
// undefined plain symbol — the same failure the tester's plain-name dlsym
// would hit at runtime.
void testDlsymSurfaceLinkage() {
    DataHolder::getInstance().resetForTests();
    SECTION("dlsym surface: series accessors export plain C names");
    using DailyFn = std::vector<std::string> (*)();
    using SubDailyFn = std::vector<std::string> (*)(int, long long);
    using ReturnsFn = std::string (*)(const std::string &);
    const DailyFn daily = getDailyWalletSeries;
    const SubDailyFn spent = getSubDailySpentSeries;
    const SubDailyFn wallet = getSubDailyWalletSeries;
    const ReturnsFn returns = computeReturns;
    using QueryFn = std::vector<std::string> (*)(const std::string &);
    const QueryFn query = coreQuery;
    CHECK(query != nullptr);
    CHECK(daily != nullptr);
    CHECK(spent != nullptr);
    CHECK(wallet != nullptr);
    // Link-level plain-name check: a C++-linkage (mangled) regression in
    // the computeReturns definition fails this target's link.
    CHECK(returns != nullptr);

    // Runtime confirmation through the plain symbols, consuming them the
    // way the tester does (C init -> calculate -> read the series).
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-05-10 08:00:00", "BTC", "2.5", "100", "crypto_purchase"),
    };
    CHECK(initWithData(data, Mode::CDC, "tests.log", 0));
    calculateBalances();
    CHECK((daily() == std::vector<std::string>({
            "BTC;2023-05-10;2.500000;0.000000"})));
    CHECK((spent(6 * 3600, 0) == std::vector<std::string>({
            "2023-05-10 06:00;100.000000"})));
    CHECK((wallet(6 * 3600, 0) == std::vector<std::string>({
            "BTC;2023-05-10 06:00;2.500000;0.000000"})));
    // Degenerate window: empty, no crash (contract shared with the TM level).
    CHECK(spent(0, 0).empty());
}

// ------------------------------------------------- multi-file append tests ---
//
// The combined-view append contract on the real C surface (DataHolder):
// file 1 through initWithData (REPLACE), the rest through appendWithData
// with exact-tuple dedup at append time. The independent tally is a fresh
// manager built from the union's rows in ONE import (identical per-row
// wallet assignment, different ingestion path) - the two must agree on
// every wallet figure.

//! A fresh manager with exactly the union of [first] + [rest...] rows (the
//! rest header-less, like a single CSV with concatenated body rows).
static std::unique_ptr<TransactionManager> buildReferenceUnion(
        const std::vector<std::string> &first,
        std::initializer_list<const std::vector<std::string> *> rest,
        Mode mode) {
    std::vector<std::string> lines = first;
    for (const auto *f: rest)
        lines.insert(lines.end(), f->begin() + 1, f->end());
    TransactionParser parser(lines);
    parser.parseFromCsv(mode);
    CHECK(parser.getFailedLines() == 0);
    auto tm = std::make_unique<TransactionManager>();
    tm->setTransactions(parser.getTransactions(), mode);
    tm->processTransactions();
    return tm;
}

static void checkWalletMapsEqual(const std::map<std::string, Wallet> &live,
                                 const std::map<std::string, Wallet> &reference) {
    CHECK(live.size() == reference.size());
    for (const auto &[cur, w]: live) {
        auto it = reference.find(cur);
        CHECK(it != reference.end());
        if (it == reference.end()) continue;
        const Wallet &r = it->second;
        CHECK_NEAR((double) w.getBalance(), (double) r.getBalance(), 1e-6);
        CHECK_NEAR((double) w.getMoneySpent(), (double) r.getMoneySpent(), 1e-6);
        CHECK_NEAR((double) w.getBonusBalance(), (double) r.getBonusBalance(), 1e-6);
        CHECK(w.getTransactions().size() == r.getTransactions().size());
    }
}

//! The live (DataHolder) manager's append counters - the JNI-level view
//! of what the Kotlin side accumulates along the sequence.
static size_t duplicateSkipsNow() {
    return DataHolder::getInstance().getTransactionManager()->getDuplicateSkips();
}

static size_t failedLinesNow() {
    return DataHolder::getInstance().getTransactionManager()->getFailedLines();
}

static double referenceCardSpent() {
    auto curve = loadFixture("curve_card.csv");
    TransactionParser parser(curve);
    parser.parseFromCsv(Mode::CurveCard);
    auto tm = std::make_unique<TransactionManager>();
    tm->setTransactions(parser.getTransactions(), Mode::CurveCard);
    tm->processTransactions();
    return tm->getTotalMoneySpentCard();
}

void testMultiFileAppend() {
    DataHolder::getInstance().resetForTests();
    SECTION("multi-file append: union, exact-tuple dedup, mixed modes, budget, 10k overlap");
    const std::string log = "tests.log";
    const int cdc = static_cast<int>(Mode::CDC);
    const int curve = static_cast<int>(Mode::CurveCard);

    // 1. UNION: init(A) + append(B) == one import of A+B (independent tally)
    CHECK(initWithData(APPEND_FILE_A, cdc, log, 0));
    CHECK(getActiveModes() == 1);
    CHECK(getTransactionsAsStrings().size() == 2);
    CHECK(appendWithData(APPEND_FILE_B, cdc, log, 0));
    CHECK(getTransactionsAsStrings().size() == 4);
    CHECK(duplicateSkipsNow() == 0);
    {
        auto ref = buildReferenceUnion(APPEND_FILE_A, {&APPEND_FILE_B}, Mode::CDC);
        CHECK(ref->getTransactions().size() == 4);
        checkWalletMapsEqual(DataHolder::getInstance().getTransactionManager()->getWallets(),
                             ref->getWallets());
        CHECK_NEAR(getTotalMoneySpent(), ref->getTotalMoneySpent(), 1e-9);
        CHECK_NEAR(getTotalBonus(), ref->getTotalBonus(), 1e-9);
    }

    // 2. EXACT duplicates: re-appending A skips both rows, counted; the
    // aggregates stay at the union figures (no double account).
    CHECK(appendWithData(APPEND_FILE_A, cdc, log, 0));
    CHECK(duplicateSkipsNow() == 2);
    CHECK(getTransactionsAsStrings().size() == 4);
    CHECK(appendWithData(APPEND_FILE_B, cdc, log, 0));
    CHECK(duplicateSkipsNow() == 4);
    CHECK(getTransactionsAsStrings().size() == 4);
    {
        auto ref = buildReferenceUnion(APPEND_FILE_A, {&APPEND_FILE_B}, Mode::CDC);
        checkWalletMapsEqual(DataHolder::getInstance().getTransactionManager()->getWallets(),
                             ref->getWallets());
        CHECK_NEAR(getTotalMoneySpent(), ref->getTotalMoneySpent(), 1e-9);
    }

    // 2b. A file's OWN failed-line count rides the append (the Kotlin side
    // accumulates it per file); re-appending the same file skips only its
    // good row and re-counts the failed line.
    CHECK(appendWithData(APPEND_FILE_C, cdc, log, 0));
    CHECK(failedLinesNow() == 1);
    CHECK(getTransactionsAsStrings().size() == 5);
    CHECK(appendWithData(APPEND_FILE_C, cdc, log, 0));
    CHECK(duplicateSkipsNow() == 5);
    CHECK(failedLinesNow() == 1);
    CHECK(getTransactionsAsStrings().size() == 5);

    // 3. MIXED, card first: init(curve) + append(A) -> both buckets live,
    // getActiveModes()==3, each side identical to its own single import.
    auto curveFile = loadFixture("curve_card.csv");
    const double refCardSpent = referenceCardSpent();
    CHECK(initWithData(curveFile, curve, log, 0));
    CHECK(getActiveModes() == 2);
    CHECK(failedLinesNow() == 1);   // the curve fixture's broken line (its own count)
    CHECK(getCardTransactionsAsStrings().size() == 7);
    CHECK(appendWithData(APPEND_FILE_A, cdc, log, 0));
    CHECK(getActiveModes() == 3);
    CHECK(getTransactionsAsStrings().size() == 2);
    CHECK(getCardTransactionsAsStrings().size() == 7);
    CHECK(duplicateSkipsNow() == 0);
    CHECK_NEAR(getTotalMoneySpentCard(), refCardSpent, 1e-9);
    {
        auto refA = buildTmFromCdcLines(APPEND_FILE_A);
        checkWalletMapsEqual(DataHolder::getInstance().getTransactionManager()->getWallets(),
                             refA->getWallets());
        CHECK_NEAR(getTotalMoneySpent(), refA->getTotalMoneySpent(), 1e-9);
    }

    // 4. MIXED, crypto first: init(A) + append(curve) -> same union
    // regardless of the order the buckets are filled in.
    CHECK(initWithData(APPEND_FILE_A, cdc, log, 0));
    CHECK(getActiveModes() == 1);
    CHECK(appendWithData(curveFile, curve, log, 0));
    CHECK(getActiveModes() == 3);
    CHECK(getTransactionsAsStrings().size() == 2);
    CHECK(getCardTransactionsAsStrings().size() == 7);
    CHECK(failedLinesNow() == 1);   // the appended file's own count
    CHECK(duplicateSkipsNow() == 0);
    CHECK_NEAR(getTotalMoneySpentCard(), refCardSpent, 1e-9);
    {
        auto refA = buildTmFromCdcLines(APPEND_FILE_A);
        checkWalletMapsEqual(DataHolder::getInstance().getTransactionManager()->getWallets(),
                             refA->getWallets());
    }

    // 5. 10k OVERLAP: the first 1000 rows init, then the FULL file appends -
    // the 1000 shared rows are counted duplicates and the union is exactly
    // the full file imported alone (same wallet figures, independent tally).
    const auto full10k = loadFixture("blockpit_10k.csv");
    const size_t shared = 1000;
    CHECK(full10k.size() > shared + 1);
    {
        // reference: the full file alone (stack TM, independent of DataHolder)
        TransactionParser refParser(full10k);
        refParser.parseFromCsv(Mode::CDC);
        CHECK(refParser.getFailedLines() == 0);
        if (refParser.getFailedLines() != 0 || refParser.getTransactions().empty()) {
            CHECK(false);   // fixture shape mismatch - fail clean, don't throw
            return;
        }
        auto ref = std::make_unique<TransactionManager>();
        ref->setTransactions(refParser.getTransactions(), Mode::CDC);
        ref->processTransactions();
        CHECK(ref->getTransactions().size() == 10000);

        std::vector<std::string> head(full10k.begin(), full10k.begin() + shared + 1);
        CHECK(initWithData(head, cdc, log, 0));
        CHECK(getTransactionsAsStrings().size() == shared);
        CHECK(appendWithData(full10k, cdc, log, 0));
        CHECK(duplicateSkipsNow() == shared);
        CHECK(getTransactionsAsStrings().size() == 10000);
        checkWalletMapsEqual(DataHolder::getInstance().getTransactionManager()->getWallets(),
                             ref->getWallets());
        CHECK_NEAR(getTotalMoneySpent(), ref->getTotalMoneySpent(), 1e-6);
    }

    // 6. BUDGET: the parse budget applies to appends too, like to a first parse.
    CHECK(initWithData(APPEND_FILE_A, cdc, log, 0));
    // 6a. already-expired budget: the parse aborts before taking any row -
    // a clean false, the live model untouched.
    CHECK(!appendWithData(APPEND_FILE_B, cdc, log, -1));
    CHECK(getTransactionsAsStrings().size() == 2);
    CHECK(duplicateSkipsNow() == 0);
    // 6b. an expiry between parse and wallet build books nothing: the rows
    // stay out of the bucket and its duplicate keys (no throw, no double
    // account), the cut reports them, and the same file appends in full
    // on the next try instead of reading as duplicates.
    {
        ParseBudget::setMs(0);
        TransactionParser parserB(APPEND_FILE_B);
        parserB.parseFromCsv(Mode::CDC);
        CHECK(parserB.getTransactions().size() == 2);
        const long double spentBefore =
                DataHolder::getInstance().getTransactionManager()->getTotalMoneySpent();
        ParseBudget::setMs(-1);   // expires before the build
        CHECK(DataHolder::getInstance().getTransactionManager()
                      ->appendTransactions(parserB.getTransactions(), Mode::CDC) == 0);
        ParseBudget::setMs(0);
        CHECK(ParseBudget::wasCut());
        CHECK(ParseBudget::unprocessedRows() == 2);
        CHECK(getTransactionsAsStrings().size() == 2);   // the bucket is untouched
        CHECK_NEAR(DataHolder::getInstance().getTransactionManager()->getTotalMoneySpent(),
                   spentBefore, 1e-12);
        CHECK(DataHolder::getInstance().getTransactionManager()->isReady());
        CHECK(appendWithData(APPEND_FILE_B, cdc, log, 0));
        CHECK(duplicateSkipsNow() == 0);
        CHECK(getTransactionsAsStrings().size() == 4);
    }

    // Leave the C surface on a settled, fully-processed state.
    CHECK(initWithData(APPEND_FILE_A, cdc, log, 0));
    CHECK(duplicateSkipsNow() == 0);
}

void testInitWithoutRowsAndSaveStaging() {
    DataHolder::getInstance().resetForTests();
    const std::string log = "tests.log";
    const int cdc = static_cast<int>(Mode::CDC);

    SECTION("init: a file without one readable row fails clean, the model and the budget untouched");
    {
        CHECK(initWithData(APPEND_FILE_A, cdc, log, 0));
        const std::vector<std::string> unreadable{CDC_HEADER, "garbage", "2024-01-01 10:00:00,x"};
        CHECK(!initWithData(unreadable, cdc, log, 60000));
        CHECK(getTransactionsAsStrings().size() == 2);
        CHECK(!ParseBudget::exceeded());
        // A failed parse releases the budget too.
        CHECK(!initWithData({}, cdc, log, -1));
        CHECK(!ParseBudget::exceeded());
    }

    SECTION("save: the three files are staged first; a failed stage keeps the previous set");
    {
        const std::string dir =
                (std::filesystem::temp_directory_path() / "nf_tx_core_tests_stage").string() + "/";
        std::filesystem::remove_all(dir);
        CHECK(save(dir));
        for (const char *name: {"wallets", "cardWallets", "state"}) {
            CHECK(std::filesystem::exists(dir + name));
            CHECK(!std::filesystem::exists(dir + name + ".tmp"));
        }
        const auto walletsBefore = std::filesystem::file_size(dir + "wallets");
        const auto stamp = std::filesystem::last_write_time(dir + "wallets");
        CHECK(appendWithData(APPEND_FILE_B, cdc, log, 0));
        // The state stage cannot be written: a directory blocks its tmp name.
        std::filesystem::create_directories(dir + "state.tmp");
        CHECK(!save(dir));
        CHECK(std::filesystem::file_size(dir + "wallets") == walletsBefore);
        CHECK(std::filesystem::last_write_time(dir + "wallets") == stamp);
        CHECK(!std::filesystem::exists(dir + "wallets.tmp"));
        CHECK(!std::filesystem::exists(dir + "cardWallets.tmp"));
        std::filesystem::remove_all(dir + "state.tmp");
        CHECK(save(dir));
        CHECK(std::filesystem::file_size(dir + "wallets") != walletsBefore);
        std::filesystem::remove_all(dir);
    }
    CHECK(initWithData(APPEND_FILE_A, cdc, log, 0));
}

// ------------------------------------------------------------------ main ---

void testKrakenLedgerEarnMoves() {
    SECTION("kraken ledger: earn allocation / deallocation / migration move coins, only earn rewards are income");
    const std::vector<std::string> lines{
            R"("txid","refid","time","type","subtype","aclass","asset","wallet","amount","fee","balance")",
            R"("E1","D1","2024-01-01 10:00:00","deposit","","currency","DOT","spot / main",10,0,10)",
            R"("E2","A1","2024-01-02 10:00:00","earn","allocation","currency","DOT","spot / main",-10,0,0)",
            R"("E3","A1","2024-01-02 10:00:00","earn","allocation","currency","DOT","earn / bonded",10,0,10)",
            R"("E4","R1","2024-01-09 10:00:00","earn","reward","currency","DOT","earn / bonded",0.05,0,10.05)",
            R"("E5","M1","2024-01-10 10:00:00","earn","migration","currency","DOT","earn / bonded",-10.05,0,0)",
            R"("E6","M1","2024-01-10 10:00:00","earn","migration","currency","DOT","earn / bonded",10.05,0,10.05)",
            R"("E7","A2","2024-01-11 10:00:00","earn","autoallocation","currency","DOT","earn / flexible",1,0,1)",
            R"("E8","X1","2024-01-12 10:00:00","earn","deallocation","currency","DOT","earn / bonded",-4,0,7.05)",
            R"("E9","X1","2024-01-12 10:00:00","earn","deallocation","currency","DOT","spot / main",4,0,4)",
    };
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::Kraken);
    const auto &txs = parser.getTransactions();
    CHECK(txs.size() == 2);   // the deposit and the reward
    int rewards = 0;
    for (const auto &tx: txs)
        if (tx.getTransactionType() == crypto_earn_interest_paid) ++rewards;
    CHECK(rewards == 1);
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::Kraken);
    tm.processTransactions();
    CHECK_NEAR(static_cast<double>(tm.getWallets().at("DOT").getBalance()), 10.05, 1e-12);
    CHECK_NEAR(static_cast<double>(tm.getWallets().at("DOT").getBonusBalance()), 0.05, 1e-12);
}

namespace {
std::unique_ptr<TransactionManager> buildTmFromBitpanda(std::vector<std::string> lines) {
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::BitpandaCsv);
    auto tm = std::make_unique<TransactionManager>();
    tm->setTransactions(parser.getTransactions(), Mode::BitpandaCsv);
    tm->processTransactions();
    return tm;
}

double heldOf(TransactionManager &tm, const char *asset) {
    const auto &w = tm.getWallets();
    return w.count(asset) == 0 ? 0.0 : static_cast<double>(w.at(asset).getBalance());
}
}

void testBitpandaExport() {
    SECTION("bitpanda: the header sits below the account lines, any column order or count");
    const auto lines = loadFixture("bitpanda_export.csv");
    CHECK(TransactionParser::detectMode(lines) == Mode::BitpandaCsv);
    CHECK(TransactionParser::detectMode({lines.begin(), lines.begin() + 6}) == -1);
    // Another tool's "Date (UTC)" column does not make its file a BlockPit export.
    CHECK(TransactionParser::detectMode({"ID,Date (UTC),Type,Amount", "1,2024-01-01 10:00:00,buy,5"}) == -1);
    CHECK(TransactionParser::detectMode({blockPitHeader()}) == Mode::BlockPit);
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::BitpandaCsv);
    CHECK(parser.getFailedLines() == 0);
    CHECK(parser.getTransactions().size() == 18);   // 20 rows, the stake move's two legs left out
    for (const auto &tx: parser.getTransactions()) {
        CHECK(tx.getSource() == RowSourceTag::kBitpanda);
        CHECK(guessRowSource(tx.getTransactionHash(), "", "", false) == RowSourceTag::kBitpanda);
        const TransactionData d = tx.getTransactionData();
        CHECK((d.description + d.notes).find("Person") == std::string::npos);
    }
    const TransactionData first = parser.getTransactions().front().getTransactionData();
    CHECK(first.transactionDate.tm_hour == 9);   // 10:00 +01:00
    CHECK(first.transactionHash == "bpa:00000001-0000-4000-8000-000000000001");

    SECTION("bitpanda: balances, cost, rewards and cash");
    auto tm = buildTmFromBitpanda(lines);
    const auto &w = tm->getWallets();
    CHECK_NEAR(heldOf(*tm, "EUR"), 140.0, 1e-9);   // 500 - 200 - 50 - 40 + 30 - 100; the fee is inside
    CHECK_NEAR(heldOf(*tm, "ETH"), 0.1003, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("ETH").getMoneySpent()), 200.0, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("ETH").getBonusBalance()), 0.0003, 1e-12);
    CHECK_NEAR(heldOf(*tm, "XAU"), 0.5, 1e-12);
    CHECK_NEAR(heldOf(*tm, "BTC"), 0.002, 1e-12);
    // 20:1, delivered as 18 + 1 shares on top of the one held: only the gift is a reward.
    CHECK_NEAR(heldOf(*tm, "AMZN"), 0.04, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("AMZN").getBonusBalance()), 0.002, 1e-12);
    // BEST migrated with its reward; a fee in VSN and VSN taken back left it.
    CHECK_NEAR(heldOf(*tm, "BEST"), 0.0, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("BEST").getBonusBalance()), 0.0, 1e-12);
    CHECK_NEAR(heldOf(*tm, "VSN"), 44.0, 1e-9);
    CHECK_NEAR(static_cast<double>(w.at("VSN").getBonusBalance()), 50.0, 1e-9);
    checkLedgersSurviveLoad(*tm, "bitpanda");

    SECTION("bitpanda: a sale and a purchase of coins in one second for the same money is a swap");
    const std::string head = "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,Asset class";
    const std::vector<std::string> swaps{
            head,
            "b1,2024-01-01T10:00:00+01:00,buy,outgoing,100.00,EUR,10,ADA,Cryptocurrency",
            "b2,2024-01-01T10:00:00+01:00,buy,outgoing,60.00,EUR,1,Gold,Metal",
            // Two swaps within one second, worth the same.
            "s1,2024-02-01T10:00:00+01:00,sell,incoming,30.00,EUR,2,ADA,Cryptocurrency",
            "s2,2024-02-01T10:00:00+01:00,buy,outgoing,30.00,EUR,0.01,ETH,Cryptocurrency",
            "s3,2024-02-01T10:00:00+01:00,sell,incoming,30.00,EUR,3,ADA,Cryptocurrency",
            "s4,2024-02-01T10:00:00+01:00,buy,outgoing,30.00,EUR,0.001,BTC,Cryptocurrency",
            // Trades: another amount, another second, no coin.
            "t1,2024-03-01T10:00:00+01:00,sell,incoming,20.00,EUR,1,ADA,Cryptocurrency",
            "t2,2024-03-01T10:00:00+01:00,buy,outgoing,19.00,EUR,0.01,ETH,Cryptocurrency",
            "t3,2024-03-02T10:00:00+01:00,sell,incoming,20.00,EUR,1,ADA,Cryptocurrency",
            "t4,2024-03-02T10:00:09+01:00,buy,outgoing,20.00,EUR,0.01,ETH,Cryptocurrency",
            "t5,2024-03-03T10:00:00+01:00,sell,incoming,70.00,EUR,1,Gold,Metal",
            "t6,2024-03-03T10:00:00+01:00,buy,outgoing,70.00,EUR,0.03,ETH,Cryptocurrency",
    };
    auto stm = buildTmFromBitpanda(swaps);
    CHECK(stm->getTransactions().size() == 10);
    std::map<std::string, TransactionData> swapped;   // by the coin that came in
    for (const auto &tx: stm->getTransactions())
        if (tx.getTransactionTypeString() == "Swap") swapped[tx.getCurrencyType()] = tx.getTransactionData();
    CHECK(swapped.size() == 2);
    // The id is the sale's: the one BlockPit names for its swap.
    CHECK(swapped["ETH"].transactionHash == "bpa:s1" && swapped["ETH"].toCurrencyType == "ADA");
    CHECK_NEAR(static_cast<double>(swapped["ETH"].toAmount), 2.0, 1e-12);
    CHECK(swapped["BTC"].transactionHash == "bpa:s3");
    CHECK_NEAR(static_cast<double>(swapped["BTC"].toAmount), 3.0, 1e-12);
    // 10 ADA cost 100: the swaps carry 20 and 30 over, the two sales pay out 40.
    CHECK_NEAR(static_cast<double>(stm->getWallets().at("BTC").getMoneySpent()), 30.0, 1e-9);
    CHECK_NEAR(static_cast<double>(stm->getWallets().at("ADA").getMoneySpent()), 10.0, 1e-9);
    CHECK_NEAR(heldOf(*stm, "ADA"), 3.0, 1e-12);
    CHECK_NEAR(heldOf(*stm, "EUR"), -159.0, 1e-9);   // -160 + 20 - 19 + 20 - 20 + 70 - 70
    checkLedgersSurviveLoad(*stm, "bitpanda_swaps");

    SECTION("bitpanda next to blockpit: a swap both hold counts once, in either order");
    for (const bool blockPitFirst: {false, true}) {
        TransactionParser own({head, swaps[1], swaps[3], swaps[4]});
        TransactionParser copy({blockPitHeader(),
                                bpLine("01.02.2024 09:00:00", "Bitpanda Depot - Main", "Trade", "ADA", "2", "ETH",
                                       "0.01", "", "", "", "s1")});
        own.parseFromCsv(Mode::BitpandaCsv);
        copy.parseFromCsv(Mode::BlockPit);
        TransactionManager both;
        both.setTransactions((blockPitFirst ? copy : own).getTransactions(),
                             blockPitFirst ? Mode::BlockPit : Mode::BitpandaCsv);
        both.processTransactions();
        both.appendTransactions((blockPitFirst ? own : copy).getTransactions(),
                                blockPitFirst ? Mode::BitpandaCsv : Mode::BlockPit);
        CHECK(both.getDuplicateSkips() == 1);
        CHECK_NEAR(heldOf(both, "ADA"), 8.0, 1e-12);
        CHECK_NEAR(heldOf(both, "ETH"), 0.01, 1e-12);
        CHECK_NEAR(heldOf(both, "EUR"), -100.0, 1e-9);
    }

    SECTION("bitpanda: importing the file again adds nothing");
    TransactionParser again(lines);
    again.parseFromCsv(Mode::BitpandaCsv);
    CHECK(tm->appendTransactions(again.getTransactions(), Mode::BitpandaCsv) == 0);

    SECTION("bitpanda: unreadable rows are counted, never guessed");
    std::vector<std::string> bad(lines.begin(), lines.begin() + 8);
    bad.push_back("x1,2022-01-05T10:00:00+01:00,teleport,incoming,1,EUR,1,ETH,-,-,Cryptocurrency,1,-,-,-,-,-,-");
    bad.push_back("x2,2022-01-05 10:00:00,buy,outgoing,1,EUR,1,ETH,-,-,Cryptocurrency,1,-,-,-,-,-,-");
    bad.push_back("x3,2022-01-05T10:00:00+01:00,buy,outgoing,1,EUR,oops,ETH,-,-,Cryptocurrency,1,-,-,-,-,-,-");
    bad.push_back("x4,2022-01-05T10:00:00+01:00,buy");
    TransactionParser badParser(bad);
    badParser.parseFromCsv(Mode::BitpandaCsv);
    CHECK(badParser.getFailedLines() == 4);
    CHECK(badParser.getTransactions().size() == 1);
}

void testBitpandaTwoForOneSplit() {
    const std::string head = "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,"
                             "Asset market price,Asset market price currency,Asset class";
    const auto row = [](const char *id, const char *day, const char *type, const char *qty, const char *price) {
        return std::string(id) + "," + day + "T10:00:00Z," + type + (std::string(type) == "transfer" ? ",incoming" : ",outgoing") +
               ",10.00,EUR," + qty + ",ACME," + price + ",EUR,Stock (derivative)";
    };
    const auto kindOf = [](TransactionManager &tm, const std::string &id) {
        for (const auto &tx: tm.getTransactions())
            if (tx.getTransactionHash() == "bpa:" + id) return tx.getTransactionType();
        return NONE;
    };
    const auto unclear = [](TransactionManager &tm) {
        return std::count_if(tm.getTransactions().begin(), tm.getTransactions().end(), [](const BaseTransaction &tx) {
            return tx.getNotes().find("Split unclear") != std::string::npos;
        });
    };
    const std::string buy = row("a1", "2024-01-10", "buy", "2", "100");

    SECTION("bitpanda 2:1 split: as many shares as held, the price half of the one before");
    auto now = buildTmFromBitpanda({head, buy, row("a2", "2024-02-01", "transfer", "2", "51")});
    CHECK(kindOf(*now, "a2") == stock_split);
    CHECK_NEAR(static_cast<double>(now->getWallets().at("ACME").getBonusBalance()), 0.0, 1e-12);

    SECTION("bitpanda 2:1 split: its own row may still carry the old price, the next one has the new");
    auto later = buildTmFromBitpanda({head, buy, row("a2", "2024-02-01", "transfer", "2", "102"),
                                      row("a3", "2024-02-20", "buy", "1", "50")});
    CHECK(kindOf(*later, "a2") == stock_split);
    CHECK_NEAR(static_cast<double>(later->getWallets().at("ACME").getBalance()), 5.0, 1e-12);
    CHECK(unclear(*later) == 0);

    SECTION("bitpanda: a gift of the same size at the same price is a gift");
    auto gift = buildTmFromBitpanda({head, buy, row("a2", "2024-02-01", "transfer", "2", "102"),
                                     row("a3", "2024-02-20", "buy", "1", "99")});
    CHECK(kindOf(*gift, "a2") == crypto_airdrop_credited);
    CHECK(unclear(*gift) == 0);

    SECTION("bitpanda: no price close enough on one side - booked as a gift and marked");
    auto old = buildTmFromBitpanda({head, buy, row("a2", "2024-09-01", "transfer", "2", "51")});
    CHECK(kindOf(*old, "a2") == crypto_airdrop_credited);
    CHECK(unclear(*old) == 1);
    auto last = buildTmFromBitpanda({head, buy, row("a2", "2024-02-01", "transfer", "2", "102")});
    CHECK(kindOf(*last, "a2") == crypto_airdrop_credited);
    CHECK(unclear(*last) == 1);
    auto none = buildTmFromBitpanda({head, buy, row("a2", "2024-02-01", "transfer", "2", "-")});
    CHECK(unclear(*none) == 1);
    const auto marked = none->getUnclearSplits();
    CHECK(marked.size() == 1 && marked[0].rfind("SU;", 0) == 0 && marked[0].find(";ACME;2024-02-01") != std::string::npos);
    CHECK(initWithData({head, buy, row("a2", "2024-02-01", "transfer", "2", "-")}, Mode::BitpandaCsv, "tests.log", 0));
    const auto asked = coreQuery("SPLITCHECK");
    CHECK(asked.size() == 1 && asked[0].rfind("SU;", 0) == 0 && asked[0].find(";ACME;2024-02-01") != std::string::npos);
    clearAll();
}

static void testBitpandaFeeAndMetals() {
    const std::string head = "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,Asset class,Fee,Fee asset";
    SECTION("bitpanda: the fee is inside the amount, whatever its cell holds");
    auto tm = buildTmFromBitpanda({head, "f0,2025-04-01T10:00:00Z,deposit,incoming,50.00,EUR,-,EUR,Fiat,-,-",
                                   "f1,2025-04-28T10:00:00Z,buy,outgoing,21.00,EUR,0.00024985,BTC,Cryptocurrency,0.21,EUR",
                                   "f2,2025-04-29T10:00:00Z,buy,outgoing,9.00,EUR,0.0001,BTC,Cryptocurrency,n/a,EUR"});
    CHECK(tm->getTransactions().size() == 3);
    CHECK_NEAR(heldOf(*tm, "EUR"), 20.0, 1e-9);
    CHECK_NEAR(heldOf(*tm, "BTC"), 0.00034985, 1e-12);

    SECTION("bitpanda: metals under the symbol their price has");
    auto metals = buildTmFromBitpanda({head, "m1,2025-04-01T10:00:00Z,buy,outgoing,100.00,EUR,1,Gold,Metal,-,-",
                                       "m2,2025-04-02T10:00:00Z,buy,outgoing,30.00,EUR,20,Silver,Metal,-,-",
                                       "m3,2025-04-03T10:00:00Z,buy,outgoing,40.00,EUR,2,Platinum,Metal,-,-",
                                       "m4,2025-04-04T10:00:00Z,buy,outgoing,50.00,EUR,3,Palladium,Metal,-,-"});
    CHECK_NEAR(heldOf(*metals, "XAU"), 1.0, 1e-12);
    CHECK_NEAR(heldOf(*metals, "XAG"), 20.0, 1e-12);
    CHECK_NEAR(heldOf(*metals, "XPT"), 2.0, 1e-12);
    CHECK_NEAR(heldOf(*metals, "XPD"), 3.0, 1e-12);
}

void testBitpandaCashSetAside() {
    testBitpandaFeeAndMetals();
    const std::string head = "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,Asset class";
    const auto cash = [](const char *id, const char *time, const char *type, bool in, const char *eur) {
        return std::string(id) + "," + time + "Z," + type + (in ? ",incoming," : ",outgoing,") + eur + ",EUR,-,EUR,Fiat";
    };
    const std::vector<std::string> open{head, cash("c1", "2025-06-01T10:00:00", "deposit", true, "200.00"),
                                        cash("c2", "2025-06-09T10:00:00", "transfer", false, "25.06"),
                                        cash("c3", "2025-06-14T10:00:00", "transfer", false, "60.15")};
    auto all = open;
    // Back in two parts, seconds apart; a bonus and a later move back are no pair of anything.
    all.push_back(cash("c4", "2025-06-13T02:01:00", "transfer", true, "17.54"));
    all.push_back(cash("c5", "2025-06-13T02:01:07", "transfer", true, "7.52"));
    all.push_back(cash("c6", "2025-06-13T17:57:00", "transfer", true, "5.00"));
    all.push_back(cash("c7", "2025-07-19T20:58:00", "transfer", true, "60.15"));
    all.push_back(cash("c8", "2025-08-01T10:00:00", "transfer", false, "100.00"));
    const auto counted = [](TransactionManager &tm) {
        std::set<std::string> ids;
        for (const auto &tx: tm.getTransactions())
            if (!tx.isExcludedFromTotals()) ids.insert(tx.getTransactionHash());
        return ids;
    };
    const std::set<std::string> kept{"bpa:c1", "bpa:c6", "bpa:c8"};

    SECTION("bitpanda: cash set aside that came back never left, also in parts; the rest moves as before");
    auto tm = buildTmFromBitpanda(all);
    CHECK_NEAR(heldOf(*tm, "EUR"), 105.0, 1e-9);
    CHECK(counted(*tm) == kept);
    checkLedgersSurviveLoad(*tm, "bitpanda_set_aside");

    SECTION("bitpanda: the return may come with a later file; the file again changes nothing");
    auto later = buildTmFromBitpanda(open);
    CHECK_NEAR(heldOf(*later, "EUR"), 114.79, 1e-9);
    for (int round = 0; round < 2; ++round) {
        TransactionParser parser(all);
        parser.parseFromCsv(Mode::BitpandaCsv);
        later->appendTransactions(parser.getTransactions(), Mode::BitpandaCsv);
        CHECK(later->getTransactions().size() == 8);
        CHECK_NEAR(heldOf(*later, "EUR"), 105.0, 1e-9);
        CHECK(counted(*later) == kept);
    }
    checkLedgersSurviveLoad(*later, "bitpanda_set_aside_later");

    SECTION("bitpanda: an amount no money has (a damaged file) is no pair and stops nothing");
    all.push_back(cash("c9", "2025-08-02T10:00:00", "transfer", false, "999999999999999999999"));
    all.push_back(cash("d1", "2025-08-03T10:00:00", "transfer", true, "999999999999999999999"));
    auto damaged = kept;
    damaged.insert({"bpa:c9", "bpa:d1"});
    CHECK(counted(*buildTmFromBitpanda(all)) == damaged);
    CHECK(Cents::of(-1e20) == 0 && Cents::of(std::nan("")) == 0 && Cents::of(1e12) == 100000000000000LL);
    CHECK(Cents::of(-17.54) == -1754 && Cents::of(0.005L) == 1);
}

void testBitpandaRenamedCoin() {
    const std::string head = "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,Asset class";
    const std::vector<std::string> own{
            head,
            "g1,2024-01-01T10:00:00Z,buy,outgoing,100.00,EUR,10,GENSYN,Cryptocurrency",
            "g2,2024-02-01T10:00:00Z,buy,outgoing,50.00,EUR,5,GENSYN,Cryptocurrency",
            "g3,2024-02-02T10:00:00Z,buy,outgoing,7.00,EUR,1,BTC,Cryptocurrency",
            "g4,2024-02-03T10:00:00Z,buy,outgoing,9.00,EUR,2,BTC,Cryptocurrency"};
    const char *depot = "Bitpanda Depot - Main";
    const std::vector<std::string> copy{
            blockPitHeader(),
            bpLine("01.01.2024 10:00:00", depot, "Trade", "EUR", "100", "AI", "10", "", "", "", "g1"),
            bpLine("02.02.2024 10:00:00", depot, "Trade", "EUR", "7", "BTC", "1", "", "", "", "g3")};

    SECTION("bitpanda next to blockpit: new rows of a coin BlockPit renamed go to its wallet, in either order");
    for (const bool blockPitFirst: {true, false}) {
        TransactionParser a(own), b(copy), again(own);
        a.parseFromCsv(Mode::BitpandaCsv);
        b.parseFromCsv(Mode::BlockPit);
        again.parseFromCsv(Mode::BitpandaCsv);
        TransactionManager tm;
        tm.setTransactions((blockPitFirst ? b : a).getTransactions(), blockPitFirst ? Mode::BlockPit : Mode::BitpandaCsv);
        tm.processTransactions();
        tm.appendTransactions((blockPitFirst ? a : b).getTransactions(), blockPitFirst ? Mode::BitpandaCsv : Mode::BlockPit);
        CHECK(tm.getTransactions().size() == 4);
        CHECK_NEAR(heldOf(tm, "AI"), 15.0, 1e-12);
        CHECK(tm.getWallets().count("GENSYN") == 0);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("AI").getMoneySpent()), 150.0, 1e-9);
        CHECK_NEAR(heldOf(tm, "BTC"), 3.0, 1e-12);
        CHECK_NEAR(heldOf(tm, "EUR"), -166.0, 1e-9);
        // The file again, under the exchange's name, adds nothing.
        CHECK(tm.appendTransactions(again.getTransactions(), Mode::BitpandaCsv) == 0);
        CHECK_NEAR(heldOf(tm, "AI"), 15.0, 1e-12);
        checkLedgersSurviveLoad(tm, "bitpanda_renamed");
    }

    SECTION("bitpanda next to blockpit: a ticker BlockPit also keeps for some rows is no rename");
    auto mixed = copy;
    mixed.push_back(bpLine("01.02.2024 10:00:00", depot, "Trade", "EUR", "50", "GENSYN", "5", "", "", "", "g2"));
    auto more = own;
    more.push_back("g5,2024-03-01T10:00:00Z,buy,outgoing,30.00,EUR,3,GENSYN,Cryptocurrency");
    TransactionParser a(more), b(mixed);
    a.parseFromCsv(Mode::BitpandaCsv);
    b.parseFromCsv(Mode::BlockPit);
    TransactionManager tm;
    tm.setTransactions(b.getTransactions(), Mode::BlockPit);
    tm.processTransactions();
    tm.appendTransactions(a.getTransactions(), Mode::BitpandaCsv);
    CHECK_NEAR(heldOf(tm, "GENSYN"), 8.0, 1e-12);
    CHECK_NEAR(heldOf(tm, "AI"), 10.0, 1e-12);
}

void testBitpandaSharesAndMetalsLeftOutOfTax() {
    auto has = [](const std::vector<std::string> &lines, const std::string &line) {
        return std::find(lines.begin(), lines.end(), line) != lines.end();
    };
    auto any = [](const std::vector<std::string> &lines, const std::string &prefix) {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
    };
    const std::string head = "\"Transaction ID\",Timestamp,\"Transaction Type\",In/Out,\"Amount Fiat\",Fiat,\"Amount Asset\","
                             "Asset,\"Asset class\"";
    const std::vector<std::string> own = {
            head,
            "Ta1,2023-01-03T10:00:00Z,buy,outgoing,100.00,EUR,1.0,AMZN,\"Stock (derivative)\"",
            "Ta2,2023-01-03T11:00:00Z,buy,outgoing,100.00,EUR,2.0,Gold,Metal",
            "Ta3,2023-01-03T12:00:00Z,buy,outgoing,100.00,CHF,1.0,VOO,\"ETF (derivative)\"",
            "Ta4,2023-01-03T13:00:00Z,buy,outgoing,100.00,EUR,1.0,ETH,Cryptocurrency",
            "Ta5,2024-05-01T10:00:00Z,sell,incoming,150.00,EUR,1.0,AMZN,\"Stock (derivative)\"",
            "Ta6,2024-05-01T11:00:00Z,sell,incoming,170.00,EUR,2.0,Gold,Metal",
            "Ta7,2024-05-01T12:00:00Z,sell,incoming,190.00,CHF,1.0,VOO,\"ETF (derivative)\"",
            "Ta8,2024-05-01T13:00:00Z,sell,incoming,130.00,EUR,1.0,ETH,Cryptocurrency"};
    TransactionParser parser(own);
    parser.parseFromCsv(Mode::BitpandaCsv);
    CHECK(parser.getFailedLines() == 0);
    const auto rows = parser.getTransactions();

    SECTION("bitpanda tax: shares, ETFs and metals are in no figure, their sales are a warning of the year");
    const auto tax = Tax::compute(rows, "");
    CHECK(any(tax, "TY;2024;30;0;0;30;8.25;1;"));
    CHECK(!any(tax, "TD;2024-05-01;AMZN") && !any(tax, "TD;2024-05-01;XAU") && !any(tax, "TD;2024-05-01;VOO"));
    CHECK(any(tax, "TD;2024-05-01;ETH"));
    CHECK(has(tax, "TW;LEFTOUT;2024;3"));
    CHECK(!any(tax, "TW;LEFTOUT;2023"));   // a purchase alone changes no figure
    CHECK(any(tax, "TI;LEFTOUT:2024;"));
    CHECK(!any(tax, "TW;NOPRICE;CHF"));
    CHECK(Tax::needs(rows).empty());

    SECTION("bitpanda tax: the asset class survives next to the row's own currency");
    CHECK(leadingNotesCurrency(rows[2].getNotes()) == "CHF");

    SECTION("bitpanda tax: the E1kv names the left-out rows and never says nothing is to declare");
    const auto form = E1kv::compute(tax);
    CHECK(has(form, "KN;2024;LEFTOUT;3"));
    CHECK(has(form, "KZ;2024;173;30.00;SELL:2024"));
    auto small = own;
    small[8] = "Ta8,2024-05-01T13:00:00Z,sell,incoming,110.00,EUR,1.0,ETH,Cryptocurrency";
    TransactionParser smallParser(small);
    smallParser.parseFromCsv(Mode::BitpandaCsv);
    CHECK(!any(E1kv::compute(Tax::compute(smallParser.getTransactions(), "")), "KN;2024;FREIGRENZE"));

    SECTION("bitpanda tax: BlockPit's copy - metals by their code, shares by Bitpanda's comment");
    auto blockPit = [](const std::vector<std::string> &lines) {
        std::vector<BaseTransaction> out;
        for (const auto &l: lines) out.push_back(parseBlockPit(l));
        return out;
    };
    const char *depot = "Bitpanda Depot - Main";
    auto copy = blockPit({bpLine("27.04.2021 08:01:30", depot, "Gift Received", "", "", "AMZN", "1", "", "", "Stock Giveaway"),
                          bpLine("01.12.2023 10:00:00", depot, "Trade", "EUR", "50", "XAU", "1"),
                          bpLine("11.12.2023 10:00:00", depot, "Trade", "XAU", "1", "EUR", "60"),
                          bpLine("12.12.2023 10:00:00", depot, "Trade", "AMZN", "1", "EUR", "80")});
    const auto copied = Tax::compute(copy, "");
    CHECK(!any(copied, "TY;") && !any(copied, "TD;"));
    CHECK(has(copied, "TW;LEFTOUT;2021;1"));   // shares given away
    CHECK(has(copied, "TW;LEFTOUT;2023;2"));

    SECTION("bitpanda tax: the own export's class covers BlockPit's rows of the asset");
    auto both = rows;
    both.push_back(parseBlockPit(bpLine("01.06.2024 10:00:00", depot, "Trade", "VOO", "1", "EUR", "80")));
    CHECK(has(Tax::compute(both, ""), "TW;LEFTOUT;2024;4"));

    SECTION("bitpanda tax: the same ticker elsewhere stays a coin");
    auto elsewhere = rows;
    elsewhere.push_back(parseBlockPit(bpLine("01.06.2024 10:00:00", "Kraken", "Trade", "VOO", "1", "EUR", "80", "", "", "", "",
                                             "API", "Kraken")));
    CHECK(any(Tax::compute(elsewhere, ""), "TD;2024-06-01;VOO"));

    SECTION("bitpanda tax: a coin traded against metal is bought or sold at its market value");
    const auto swapped = blockPit({bpLine("01.01.2023 10:00:00", depot, "Trade", "EUR", "50", "XAU", "1"),
                                   bpLine("01.02.2023 10:00:00", depot, "Trade", "XAU", "1", "BTC", "0.01"),
                                   bpLine("01.03.2024 10:00:00", depot, "Trade", "BTC", "0.01", "XAU", "2")});
    CHECK((Tax::needs(swapped) == std::vector<std::string>{"PX;BTC;2023-02-01", "PX;BTC;2024-03-01"}));
    const auto valued = Tax::compute(swapped, "PX;BTC;2023-02-01;20000|PX;BTC;2024-03-01;50000");
    CHECK(any(valued, "TD;2024-03-01;BTC;0.01;500;200;300;NEU"));
    CHECK(has(valued, "TW;LEFTOUT;2023;1"));
    CHECK(!any(valued, "TW;LEFTOUT;2024") && !any(valued, "TW;UNPAIREDIN"));
    CHECK(has(Tax::compute(swapped, "PX;BTC;2023-02-01;20000"), "TW;INCOMPLETE;2024;1"));
}

void testDomesticCryptoOnTheE1kv() {
    auto has = [](const std::vector<std::string> &lines, const std::string &line) {
        return std::find(lines.begin(), lines.end(), line) != lines.end();
    };
    auto any = [](const std::vector<std::string> &lines, const std::string &prefix) {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
    };
    SECTION("e1kv: crypto the KESt was withheld on goes to 171 / 173 / 175, the rest stays in 172 / 174 / 176");
    const auto form = E1kv::compute({"TY;2025;100;30;0;85;23.375;3;0;0;0;15", "TX;2025;80;20;10;12.5;0"});
    CHECK(has(form, "KZ;2025;171;10.00;INCOME:2025") && has(form, "KZ;2025;172;5.00;INCOME:2025"));
    CHECK(has(form, "KZ;2025;173;80.00;SELL:2025") && has(form, "KZ;2025;174;20.00;SELL:2025"));
    CHECK(has(form, "KZ;2025;175;20.00;SELL:2025") && has(form, "KZ;2025;176;10.00;SELL:2025"));
    CHECK(has(form, "KZ;2025;899;12.50;TAXPAID:2025"));
    CHECK(has(form, "KN;2025;WITHHELD;-"));
    // 20 - 10 + 5 self-declared, but 85 with what was withheld on: over the 22 EUR of all capital income.
    CHECK(!any(form, "KN;2025;FREIGRENZE"));
    const auto onlyDomestic = E1kv::compute({"TY;2025;80;0;0;80;22;1;0;0;0;0", "TX;2025;80;0;0;22;0"});
    CHECK(!any(onlyDomestic, "KZ;2025;174") && !any(onlyDomestic, "KN;2025;FREIGRENZE"));

    SECTION("e1kv: a domestic crypto profile's sale - gross gain, its tax counted as withheld");
    for (const bool domestic: {true, false}) {
        MappedCsv::Profile p;
        CHECK(MappedCsv::fromLine(std::string("MP;u-coin;Coin;d=%3B|dc=.|c.date=Date|c.kind=Kind|c.asset=Asset|c.quantity=Qty|"
                                              "c.amount=Amount|c.tax=Tax|k.Buy=BUY|k.Sell=SELL|kd=IGNORE|sg=bykind|cu=EUR|"
                                              "t=crypto|cl=1") + (domestic ? "|dm=1" : ""), p));
        TransactionManager tm;
        CHECK(tm.importMapped({"Date;Kind;Asset;Qty;Amount;Tax", "2024-02-01 10:00:00;Buy;BTC;0.01;300;",
                               "2025-02-01 10:00:00;Sell;BTC;0.01;500;55"}, p) == 2);
        const auto tax = Tax::compute(tm.getTransactions(), "");
        CHECK(any(tax, "TY;2025;200;0;0;200;55;1;"));
        CHECK(has(tax, "TC;2025;200;0;55;55"));
        const auto out = E1kv::compute(tax);
        CHECK(has(out, std::string("KZ;2025;") + (domestic ? "173" : "174") + ";200.00;SELL:2025"));
        CHECK(any(out, "KZ;2025;899;55.00") == domestic);
    }

    SECTION("e1kv: Bitpanda withholds from 2024 on; a copy without the tax column says the amount is missing");
    TransactionParser parser({"\"Transaction ID\",Timestamp,\"Transaction Type\",In/Out,\"Amount Fiat\",Fiat,\"Amount Asset\",Asset,"
                              "\"Asset class\",\"Tax Fiat\"",
                              "Tb1,2022-06-03T10:00:00Z,buy,outgoing,300.00,EUR,3.0,ETH,Cryptocurrency,0.00",
                              "Tb2,2023-06-03T10:00:00Z,sell,incoming,150.00,EUR,1.0,ETH,Cryptocurrency,0.00",
                              "Tb3,2025-06-03T10:00:00Z,sell,incoming,180.00,EUR,1.0,ETH,Cryptocurrency,22.00"});
    parser.parseFromCsv(Mode::BitpandaCsv);
    CHECK(parser.getFailedLines() == 0);
    auto rows = parser.getTransactions();
    auto out = E1kv::compute(Tax::compute(rows, ""));
    CHECK(has(out, "KZ;2023;174;50.00;SELL:2023") && !any(out, "KZ;2023;173"));
    CHECK(has(out, "KZ;2025;173;80.00;SELL:2025") && !any(out, "KZ;2025;174"));
    CHECK(has(out, "KZ;2025;899;22.00;TAXPAID:2025"));
    CHECK(!any(out, "KN;2025;NOTAXROW"));
    rows.pop_back();
    rows.push_back(parseBlockPit(bpLine("03.06.2025 10:00:00", "Bitpanda", "Trade", "ETH", "1", "EUR", "180")));
    out = E1kv::compute(Tax::compute(rows, ""));
    CHECK(has(out, "KZ;2025;173;80.00;SELL:2025"));
    CHECK(has(out, "KN;2025;NOTAXROW;1"));
    CHECK(!any(out, "KZ;2025;899"));
}

void testBlockPitNextToOwnWalletAndBroker() {
    const auto bookBlockPit = [](TransactionManager &tm, const std::vector<std::string> &lines) {
        std::vector<std::string> all{blockPitHeader()};
        all.insert(all.end(), lines.begin(), lines.end());
        TransactionParser p(all);
        p.parseFromCsv(Mode::BlockPit);
        auto rows = p.getTransactions();
        tm.appendTransactions(rows, Mode::BlockPit);
    };
    const auto held = [](TransactionManager &tm, const char *coin) {
        const auto it = tm.getWallets().find(coin);
        return it == tm.getWallets().end() ? 0.0 : static_cast<double>(it->second.getBalance());
    };
    SECTION("blockpit next to the on-chain sync: a deposit both hold counts once, in either order");
    const auto chain = loadFixture("onchain_btc.csv");
    const MappedCsv::Profile *onchain = MappedCsv::matchBuiltin(chain);
    CHECK(onchain != nullptr);
    if (onchain == nullptr) return;
    for (const bool blockPitFirst: {false, true}) {
        TransactionManager tm;
        const auto blockPit = [&] {
            bookBlockPit(tm, {bpLine("07.03.2024 09:00:20", "Wallet", "Deposit", "", "", "BTC", "0.0002", "", "", "", "",
                                     "API", "Bitcoin")});
        };
        if (blockPitFirst) blockPit();
        tm.importMapped(chain, *onchain);
        if (!blockPitFirst) blockPit();
        CHECK_NEAR(held(tm, "BTC"), 0.0002 - 0.00005, 1e-12);
        CHECK(tm.getTransactions().size() == 2);
        CHECK(tm.getDuplicateSkips() == 1);
        // The same file again adds nothing.
        tm.importMapped(chain, *onchain);
        CHECK_NEAR(held(tm, "BTC"), 0.0002 - 0.00005, 1e-12);
    }

    SECTION("blockpit next to a mapped or Trade Republic trade: neither the coin nor its cash counts twice");
    MappedCsv::Profile broker;
    CHECK(MappedCsv::fromLine("MP;u-coin;Coin;d=%3B|dc=.|c.date=Date|c.kind=Kind|c.asset=Asset|c.quantity=Qty|c.amount=Amount|"
                              "k.Buy=BUY|k.Sell=SELL|kd=IGNORE|sg=bykind|cu=EUR|t=crypto|cl=1", broker));
    auto tr = loadFixture("tr_transactions.csv");
    CHECK(!tr.empty());
    if (tr.empty()) return;
    tr.resize(1);
    tr.push_back("\"2025-02-01T10:00:00.000Z\",\"2025-02-01\",\"DEFAULT\",\"TRADING\",\"BUY\",\"CRYPTO\",\"Bitcoin\",\"BTC\","
                 "\"0.0100000000\",\"50000.0\",\"-500.00\",\"-1.00\",\"\",\"EUR\",\"\",\"\",\"\",\"Buy trade BTC\",\"c1\",\"\",\"\",\"\",\"\"");
    for (const bool mapped: {true, false}) {
        double cash[2] = {0, 0};
        for (const bool blockPitFirst: {false, true}) {
            TransactionManager tm;
            const auto blockPit = [&] {
                bookBlockPit(tm, {bpLine("01.02.2025 10:00:10", "Broker", "Trade", "EUR", "501", "BTC", "0.01", "", "", "", "",
                                         "API", "Broker")});
            };
            const auto own = [&] {
                if (mapped) tm.importMapped({"Date;Kind;Asset;Qty;Amount", "2025-02-01 10:00:00;Buy;BTC;0.01;501"}, broker);
                else tm.importTradeRepublic(tr);
            };
            if (blockPitFirst) blockPit(); else own();
            if (blockPitFirst) own(); else blockPit();
            CHECK_NEAR(held(tm, "BTC"), 0.01, 1e-12);
            CHECK_NEAR(static_cast<double>(tm.getWallets().at("BTC").getMoneySpent()), 501.0, 1e-9);
            CHECK(tm.getTransactions().size() == 1);
            cash[blockPitFirst] = held(tm, "EUR");
            checkLedgersSurviveLoad(tm, "blockpit_next_to_broker");
        }
        TransactionManager alone;
        bookBlockPit(alone, {bpLine("01.02.2025 10:00:10", "Broker", "Trade", "EUR", "501", "BTC", "0.01", "", "", "", "",
                                    "API", "Broker")});
        CHECK_NEAR(cash[0], held(alone, "EUR"), 1e-9);
        CHECK_NEAR(cash[1], held(alone, "EUR"), 1e-9);
    }
}

namespace {
void bookBlockPit(TransactionManager &tm, std::vector<std::string> rows) {
    rows.insert(rows.begin(), blockPitHeader());
    TransactionParser parser(rows);
    parser.parseFromCsv(Mode::BlockPit);
    tm.appendTransactions(parser.getTransactions(), Mode::BlockPit);
}

void bookBitpanda(TransactionManager &tm, std::vector<std::string> lines) {
    TransactionParser parser(lines);
    parser.parseFromCsv(Mode::BitpandaCsv);
    if (tm.getTransactions().empty()) {
        tm.setTransactions(parser.getTransactions(), Mode::BitpandaCsv);
        tm.processTransactions();
    } else {
        tm.appendTransactions(parser.getTransactions(), Mode::BitpandaCsv);
    }
}
}

void testBrokerFilesInParts() {
    const std::string head = "Transaction ID,Timestamp,Transaction Type,In/Out,Amount Fiat,Fiat,Amount Asset,Asset,"
                             "Asset market price,Asset market price currency,Asset class";
    SECTION("bitpanda in parts: a collective staking row covers payouts of earlier imports too");
    const auto payout = [](const char *id, const char *day, const char *qty) {
        return std::string(id) + "," + day + "T10:00:00Z,reward,incoming,0.10,EUR," + qty + ",ETH,-,-,Cryptocurrency";
    };
    const std::string p0 = payout("p0", "2024-01-05", "0.0007"), p1 = payout("p1", "2024-02-01", "0.0001"),
                      p2 = payout("p2", "2024-03-01", "0.0002"), p3 = payout("p3", "2024-04-01", "0.0003"),
                      p4 = payout("p4", "2024-05-01", "0.0005");
    const std::string one = bpLine("05.01.2024 10:00:00", "Bitpanda", "Staking", "", "", "ETH", "0.0007", "", "", "", "p0");
    const std::string all = bpLine("02.04.2024 10:00:00", "Bitpanda", "Staking", "", "", "ETH", "0.0006", "", "", "", "c1");
    for (const bool wholeFile: {true, false}) {
        TransactionManager tm;
        bookBitpanda(tm, {head, p0, p1, p2});
        bookBlockPit(tm, {one, all});
        bookBitpanda(tm, wholeFile ? std::vector<std::string>{head, p0, p1, p2, p3, p4} : std::vector<std::string>{head, p3, p4});
        CHECK_NEAR(heldOf(tm, "ETH"), 0.0007 + 0.0006 + 0.0005, 1e-12);
        CHECK(tm.getTransactions().size() == 3);
        checkLedgersSurviveLoad(tm, "bitpanda_collective_parts");
        // Nothing more goes with the next import.
        bookBitpanda(tm, {head, p0, p1, p2, p3, p4});
        CHECK_NEAR(heldOf(tm, "ETH"), 0.0018, 1e-12);
    }

    SECTION("bitpanda in parts: a split is one whichever file holds the shares before it");
    const auto share = [](const char *id, const char *day, const char *type, const char *qty) {
        return std::string(id) + "," + day + "T10:00:00Z," + type + (std::string(type) == "transfer" ? ",incoming" : ",outgoing") +
               ",1000.00,EUR," + qty + ",ACME,-,-,Stock (derivative)";
    };
    const std::string buy = share("s1", "2022-01-03", "buy", "0.5"), split = share("s2", "2022-06-03", "transfer", "9"),
                      rest = share("s3", "2022-06-08", "transfer", "0.5"), same = share("s4", "2022-09-08", "transfer", "10");
    const auto typeOf = [](TransactionManager &tm, const std::string &id) {
        for (const auto &tx: tm.getTransactions()) if (tx.getTransactionHash() == "bpa:" + id) return tx.getTransactionType();
        return NONE;
    };
    const std::vector<std::vector<std::vector<std::string>>> orders{
            {{head, buy, split, rest}}, {{head, buy}, {head, split, rest}}, {{head, split, rest}, {head, buy}},
            {{head, buy, split}, {head, rest}}, {{head, rest}, {head, split}, {head, buy}}};
    for (const auto &files: orders) {
        TransactionManager tm;
        for (const auto &file: files) bookBitpanda(tm, file);
        CHECK(typeOf(tm, "s2") == stock_split && typeOf(tm, "s3") == stock_split);
        const auto &w = tm.getWallets().at("ACME");
        CHECK_NEAR(static_cast<double>(w.getBalance()), 10.0, 1e-9);
        CHECK_NEAR(static_cast<double>(w.getBonusBalance()), 0.0, 1e-9);
        CHECK_NEAR(static_cast<double>(w.getMoneySpent()), 1000.0, 1e-9);
        CHECK(tm.getUnclearSplits().empty());
        checkLedgersSurviveLoad(tm, "bitpanda_split_parts");
    }
    // As many as held: without the prices of both files only the user can say.
    TransactionManager twice;
    bookBitpanda(twice, {head, buy, split, rest});
    bookBitpanda(twice, {head, same});
    CHECK(typeOf(twice, "s4") == crypto_airdrop_credited);
    CHECK(twice.getUnclearSplits().size() == 1);
    // A later file with the prices of both sides settles it.
    const std::string tail = ",EUR,Stock (derivative)", before = "g1,2024-01-10T10:00:00Z,buy,outgoing,200.00,EUR,2,ACME,100" + tail,
                      gift = "g2,2024-02-01T10:00:00Z,transfer,incoming,200.00,EUR,2,ACME,102" + tail;
    TransactionManager proven;
    bookBitpanda(proven, {head, before});
    bookBitpanda(proven, {head, gift});
    CHECK(proven.getUnclearSplits().size() == 1);
    bookBitpanda(proven, {head, before, gift, "g3,2024-02-20T10:00:00Z,buy,outgoing,50.00,EUR,1,ACME,50" + tail});
    CHECK(typeOf(proven, "g2") == stock_split && proven.getUnclearSplits().empty());
    CHECK_NEAR(static_cast<double>(proven.getWallets().at("ACME").getBonusBalance()), 0.0, 1e-9);
    // A gift one file has judged by its prices stays judged.
    TransactionManager judged;
    const std::string after = "g3,2024-02-20T10:00:00Z,buy,outgoing,99.00,EUR,1,ACME,99" + tail;
    bookBitpanda(judged, {head, before, gift, after});
    bookBitpanda(judged, {head, before, gift, after, payout("p9", "2024-05-01", "0.0005")});
    CHECK(typeOf(judged, "g2") == crypto_airdrop_credited && judged.getUnclearSplits().empty());

    SECTION("trade republic in parts: a private-market order's fee reaches the shares it paid for");
    const auto tr = loadFixture("tr_transactions.csv");
    CHECK(tr.size() == 14);
    if (tr.size() != 14) return;
    // Newest first: the shares are line 6, the order that paid them line 8.
    const std::vector<std::string> newer(tr.begin(), tr.begin() + 7);
    std::vector<std::string> older{tr[0]};
    older.insert(older.end(), tr.begin() + 7, tr.end());
    const auto figures = [](TransactionManager &tm) {
        double spent = 0, fee = 0;
        for (const auto &tx: tm.getTransactions()) {
            if (tx.getCurrencyType() != "LU3176111881" || tx.getAmount() < 0.0L) continue;
            spent += static_cast<double>(tx.getNativeAmount());
            fee += notesFee(tx.getNotes());
        }
        return std::make_pair(spent, fee);
    };
    for (const auto &files: std::vector<std::vector<std::vector<std::string>>>{
                 {tr}, {older, newer}, {newer, older}, {newer, tr}, {older, tr}, {tr, tr}}) {
        TransactionManager tm;
        for (const auto &file: files) tm.importTradeRepublic(file);
        const auto [spent, fee] = figures(tm);
        CHECK_NEAR(spent, 101.0, 1e-9);
        CHECK_NEAR(fee, 1.0, 1e-9);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("LU3176111881").getMoneySpent()), 101.0 - 110.0 + 1.0, 1e-9);
        checkLedgersSurviveLoad(tm, "tr_private_parts");
    }
}

void testKrakenOlderFileAfterNewer() {
    SECTION("kraken: an older file imported after a newer one pays nothing with later sales");
    const auto lines = loadFixture("kraken_trades.csv");
    if (lines.empty()) return;
    const std::string buy = R"("T1","O1","XETHZEUR","2022-03-02 10:00:00","buy","limit",1000.0,1000.0,0.0,1,0.0,"x","L1")";
    const std::string sell = R"("T2","O2","XETHZEUR","2023-03-02 10:00:00","sell","limit",2400.0,1200.0,0.0,0.5,0.0,"x","L2")";
    const std::string again = R"("T3","O3","XETHZEUR","2024-03-02 10:00:00","buy","limit",3000.0,300.0,0.0,0.1,0.0,"x","L3")";
    const auto parse = [&](const std::vector<std::string> &rows) {
        std::vector<std::string> all{lines[0]};
        all.insert(all.end(), rows.begin(), rows.end());
        TransactionParser p(all);
        p.parseFromCsv(Mode::Kraken);
        return p.getTransactions();
    };
    const auto check = [](TransactionManager &tm) {
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("EUR").getBalance()), 900.0, 1e-9);   // 1200 - 300
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("ETH").getBalance()), 0.6, 1e-12);
    };
    TransactionManager inOrder, reversed;
    auto older = parse({buy}), newer = parse({sell, again});
    inOrder.appendTransactions(older, Mode::Kraken);
    inOrder.appendTransactions(newer, Mode::Kraken);
    check(inOrder);
    older = parse({buy});
    newer = parse({sell, again});
    reversed.appendTransactions(newer, Mode::Kraken);
    reversed.appendTransactions(older, Mode::Kraken);
    check(reversed);
    CHECK_NEAR(static_cast<double>(reversed.getTotalMoneySpent()), static_cast<double>(inOrder.getTotalMoneySpent()), 1e-9);
    checkLedgersSurviveLoad(reversed, "kraken_older_after_newer");
}

void testCdcUnknownKindsMoveTheirCoin() {
    auto line = [](const char *ts, const char *cur, const char *amount, const char *toCur, const char *toAmount,
                   const char *native, const char *kind) {
        return std::string(ts) + ",x," + cur + "," + amount + "," + toCur + "," + toAmount + ",EUR," + native + "," + native +
               "," + kind + ",";
    };
    SECTION("CDC: a kind the app does not know moves its coin by its columns and sign");
    auto tm = buildTmFromCdcLines({
            CDC_HEADER,
            line("2024-01-01 10:00:00", "CRO", "1000", "", "", "100", "crypto_purchase"),
            line("2024-01-02 10:00:00", "CRO", "-100", "", "", "-12", "card_top_up"),
            line("2024-01-03 10:00:00", "CRO", "-50", "", "", "-6", "crypto_payment"),
            line("2024-01-04 10:00:00", "CRO", "-200", "", "", "-24", "crypto_to_exchange_transfer"),
            line("2024-01-05 10:00:00", "CRO", "70", "", "", "8", "exchange_to_crypto_transfer"),
            line("2024-01-06 10:00:00", "CRO", "25", "", "", "3", "referral_gift"),
            line("2024-01-07 10:00:00", "CRO", "-5", "", "", "-1", "reimbursement_reverted"),
            line("2024-01-08 10:00:00", "CRO", "11", "", "", "1", "some_new_kind"),
            line("2024-01-09 10:00:00", "EUR", "-40", "BTC", "0.001", "40", "recurring_buy_order"),
            // Locked, not gone.
            line("2024-01-10 10:00:00", "CRO", "-300", "", "", "-36", "lockup_upgrade"),
    });
    const auto &w = tm->getWallets();
    CHECK_NEAR(static_cast<double>(w.at("CRO").getBalance()), 1000.0 - 100 - 50 - 200 + 70 + 25 - 5 + 11, 1e-9);
    CHECK(w.count("BTC") == 1);
    if (w.count("BTC") == 1) CHECK_NEAR(static_cast<double>(w.at("BTC").getBalance()), 0.001, 1e-12);
    CHECK_NEAR(static_cast<double>(w.at("CRO").getBonusBalance()), 25.0 - 5, 1e-9);
    checkLedgersSurviveLoad(*tm, "cdc_unknown_kinds");

    SECTION("CDC tax: coins paid with are sold at their value; an unknown kind is still named");
    const auto tax = Tax::compute(tm->getTransactions(), "PX;CRO;2024-01-05;0.1|PX;CRO;2024-01-08;0.1");
    const auto any = [&](const std::string &prefix) {
        return std::any_of(tax.begin(), tax.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
    };
    CHECK(any("TD;2024-01-02;CRO;100;12;10;2;NEU"));
    CHECK(any("TD;2024-01-03;CRO;50;6;5;1;NEU"));
    CHECK(any("TW;SKIPPED;some_new_kind;1"));
    CHECK(!any("TW;SKIPPED;card_top_up") && !any("TW;SKIPPED;lockup_upgrade"));
}

void testBitpandaNextToBlockPit() {
    SECTION("bitpanda next to blockpit: a row both hold counts once, in either order");
    const auto lines = loadFixture("bitpanda_export.csv");
    const auto id = [](int n) {
        char buf[40];
        std::snprintf(buf, sizeof buf, "%08d-0000-4000-8000-%012d", n, n);
        return std::string(buf);
    };
    const std::string main = "Bitpanda Depot - Main";
    std::vector<std::string> bp{blockPitHeader()};
    const auto row = [&](const char *ts, const char *label, const char *out, const char *outAmount, const char *in,
                         const char *inAmount, const std::string &trx, const char *comment = "") {
        bp.push_back(bpLine(ts, main.c_str(), label, out, outAmount, in, inAmount, "", "", comment, trx.c_str()));
    };
    row("03.01.2022 09:00:00", "Non-Taxable In", "", "", "EUR", "500", id(1));
    // Another id: matched by coin, amount and minute.
    row("03.01.2022 09:05:01", "Trade", "EUR", "200", "ETH", "0.1", "other-id");
    row("03.01.2022 09:06:00", "Trade", "EUR", "50", "XAU", "1", id(3));
    // BlockPit's name for the coin differs: the id tells.
    row("04.01.2022 09:00:00", "Airdrop", "", "", "BESTX", "10", id(5), "Reward");
    // One row over both staking payouts.
    row("20.07.2022 10:00:00", "Staking", "", "", "ETH", "0.0003", "", "Collective");
    // Cash without the id: the exchange, amount and minute.
    row("07.08.2022 10:00:20", "Non-Taxable Out", "EUR", "100", "", "", "");
    for (const bool blockPitFirst: {false, true}) {
        TransactionParser own(lines), copy(bp);
        own.parseFromCsv(Mode::BitpandaCsv);
        copy.parseFromCsv(Mode::BlockPit);
        TransactionManager tm;
        tm.setTransactions((blockPitFirst ? copy : own).getTransactions(),
                           blockPitFirst ? Mode::BlockPit : Mode::BitpandaCsv);
        tm.processTransactions();
        tm.appendTransactions((blockPitFirst ? own : copy).getTransactions(),
                              blockPitFirst ? Mode::BitpandaCsv : Mode::BlockPit);
        CHECK(tm.getDuplicateSkips() == 7);
        CHECK(tm.getTransactions().size() == 18 - 7 + 6);
        CHECK_NEAR(heldOf(tm, "EUR"), 140.0, 1e-9);
        CHECK_NEAR(heldOf(tm, "ETH"), 0.1003, 1e-12);
        CHECK_NEAR(heldOf(tm, "XAU"), 0.5, 1e-12);
        // It came in and migrated away: both under BlockPit's name.
        CHECK_NEAR(heldOf(tm, "BESTX"), 0.0, 1e-12);
        CHECK(tm.getWallets().count("BEST") == 0);
    }

    SECTION("bitpanda next to blockpit: rows entered there by hand and coins it renamed");
    std::vector<std::string> hand{
            blockPitHeader(),
            // No source name: the integration tells the exchange.
            bpLine("20.07.2022 10:00:00", "Bitpanda Depot - Main", "Staking", "", "", "ETH", "0.0003", "", "", "", "", "", ""),
            // The split dated some days later.
            bpLine("06.06.2022 07:00:00", "Bitpanda Depot - Main", "Airdrop", "", "", "AMZN", "0.036", "", "",
                   "Stock Split", "stock-split-1", "", ""),
            // The old coin already under its new name: the migration is no move there.
            bpLine("04.01.2022 09:00:00", "Bitpanda Depot - Main", "Airdrop", "", "", "VSN", "10", "", "", "Reward",
                   id(5).c_str()),
    };
    auto renamed = lines;   // a rename moves the same amount
    for (auto &l: renamed)
        if (const auto at = l.find("50.00000000,VSN"); at != std::string::npos) l.replace(at, 11, "10.00000000");
    for (const bool blockPitFirst: {false, true}) {
        TransactionParser own(renamed), copy(hand);
        own.parseFromCsv(Mode::BitpandaCsv);
        copy.parseFromCsv(Mode::BlockPit);
        TransactionManager tm;
        tm.setTransactions((blockPitFirst ? copy : own).getTransactions(),
                           blockPitFirst ? Mode::BlockPit : Mode::BitpandaCsv);
        tm.processTransactions();
        tm.appendTransactions((blockPitFirst ? own : copy).getTransactions(),
                              blockPitFirst ? Mode::BitpandaCsv : Mode::BlockPit);
        CHECK(tm.getDuplicateSkips() == 6);
        CHECK_NEAR(heldOf(tm, "ETH"), 0.1003, 1e-12);
        CHECK_NEAR(heldOf(tm, "AMZN"), 0.04, 1e-12);
        CHECK_NEAR(heldOf(tm, "BEST"), 0.0, 1e-12);
        CHECK_NEAR(heldOf(tm, "VSN"), 4.0, 1e-9);   // 10 - 5 - 1
    }

    SECTION("bitpanda next to blockpit: another exchange's cash and an unequal sum stay");
    std::vector<std::string> other{
            blockPitHeader(),
            bpLine("03.01.2022 09:00:00", "Kraken", "Non-Taxable In", "", "", "EUR", "500", "", "", "", "k1", "API", "Kraken"),
            bpLine("20.07.2022 10:00:00", "Bitpanda", "Staking", "", "", "ETH", "0.0004", "", "", "", ""),
    };
    TransactionParser own(lines), copy(other);
    own.parseFromCsv(Mode::BitpandaCsv);
    copy.parseFromCsv(Mode::BlockPit);
    TransactionManager tm;
    tm.setTransactions(own.getTransactions(), Mode::BitpandaCsv);
    tm.processTransactions();
    tm.appendTransactions(copy.getTransactions(), Mode::BlockPit);
    CHECK(tm.getDuplicateSkips() == 0);
    CHECK_NEAR(heldOf(tm, "EUR"), 640.0, 1e-9);
}
