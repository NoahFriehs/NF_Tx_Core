// Core unit tests: BlockPit and CDC parsing, price cache, XML, the series, parse budget, threads.

#include "test_util.h"
#include "../Tax.h"
#include <algorithm>
#include <map>

void testBlockPitParser() {
    SECTION("BlockPit header detection");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda Depot", "Airdrop", "", "", "BTC", "0.5")};
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::BlockPit);
        CHECK(parser.getTransactions().size() == 1);
    }

    SECTION("BlockPit: a comment with a line break stays one row");
    {
        // The export quotes a comment that holds a line break; both rows
        // parse, nothing fails.
        std::vector<std::string> data{
                blockPitHeader(),
                "12.05.2024 18:38:10;Depot;Non-Taxable In;;;LP-TOKEN;4111.6;;;\"note line one",
                "note line two\";0xabc;Chain;Cronos",
                bpLine("12.05.2024 18:41:07", "Depot", "Airdrop", "", "", "BTC", "0.5")};
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::BlockPit);
        CHECK(parser.getTransactions().size() == 2);
        CHECK(parser.getFailedLines() == 0);
    }

    SECTION("Timestamp parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Airdrop;;;BTC;0.5");
        CHECK(TimestampConverter::tmToString(tx.getTransactionData().transactionDate) == "2026-10-01 21:30:23");
    }

    SECTION("Airdrop parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Airdrop;;;BTC;0.50000");
        CHECK(tx.getCurrencyType() == "BTC");
        CHECK_NEAR(tx.getAmount(), 0.5, 1e-6);
        CHECK(tx.getTransactionType() == crypto_airdrop_credited);
        CHECK(tx.getTransactionTypeString() == "airdrop");
    }

    SECTION("Staking parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Staking;;;ETH;1.234");
        CHECK(tx.getCurrencyType() == "ETH");
        CHECK_NEAR(tx.getAmount(), 1.234, 1e-6);
        CHECK(tx.getTransactionType() == crypto_earn_interest_paid);
    }

    SECTION("Trade (EUR -> BTC) parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Trade;EUR;499.99;BTC;0.00205761;EUR;0.99;Buy BTC;");
        CHECK(tx.getCurrencyType() == "BTC");
        CHECK_NEAR(tx.getAmount(), 0.00205761, 1e-8);
        CHECK(tx.getToCurrencyType() == "EUR");
        // The EUR fee is charged on top of the outgoing fiat side
        CHECK_NEAR(tx.getToAmount(), 499.99 + 0.99, 1e-6);
        CHECK(tx.getTransactionType() == crypto_purchase);
        CHECK_NEAR(tx.getFeeAmount(), 0.99, 1e-9);
        CHECK(tx.getFeeAsset() == "EUR");
    }

    SECTION("Trade (BTC -> EUR) sale parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Trade;BTC;0.00205761;EUR;499.99;;;Sell BTC;");
        CHECK(tx.getCurrencyType() == "BTC");
        CHECK(tx.getTransactionType() == crypto_purchase);
        // Sale: the crypto wallet is debited, the fiat proceeds are negative
        // native so the crypto wallet's moneySpent is reduced.
        CHECK_NEAR(tx.getAmount(), -0.00205761, 1e-8);
        CHECK(tx.getToCurrencyType() == "EUR");
        CHECK_NEAR(tx.getToAmount(), 499.99, 1e-6);
        CHECK_NEAR(tx.getNativeAmount(), -499.99, 1e-6);
    }

    SECTION("Deposit parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Kraken;Deposit;;;XRP;100.00");
        CHECK(tx.getCurrencyType() == "XRP");
        CHECK_NEAR(tx.getAmount(), 100.0, 1e-6);
        CHECK(tx.getTransactionType() == crypto_deposit);
    }

    SECTION("Withdrawal parsing");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Kraken;Withdrawal;BTC;0.001;;;0");
        CHECK(tx.getCurrencyType() == "BTC");
        CHECK(tx.getTransactionType() == crypto_withdrawal);
    }

    SECTION("Fee handling");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Trade;EUR;500;BTC;0.01;EUR;2.50;Trade;");
        CHECK_NEAR(tx.getFeeAmount(), 2.50, 1e-6);
        CHECK(tx.getFeeAsset() == "EUR");
    }

    SECTION("Empty optional fields");
    {
        auto tx = parseBlockPit("01.10.2026 21:30:23;Bitpanda;Interest;;;SOL;5.0");
        CHECK(tx.getCurrencyType() == "SOL");
        CHECK_NEAR(tx.getAmount(), 5.0, 1e-6);
        CHECK(tx.getTransactionType() == crypto_earn_interest_paid);
    }
}

void testLargeQuantityLedgerSurvivesLoad() {
    SECTION("save + load: a fully sold coin with tens of millions of units keeps its ledger");
    for (const auto &[bought, sold1, sold2]: {std::tuple{"50123456.37", "-20123455.14", "-30000001.23"},
                                              std::tuple{"987654321.123", "-900000000.077", "-87654321.046"}}) {
        auto tm = buildTmFromCdcLines({CDC_HEADER,
                                       cdcLine("2024-01-01 10:00:00", "SHIB", bought, "500", "crypto_purchase"),
                                       cdcLine("2024-02-01 10:00:00", "SHIB", sold1, "300", "crypto_viban_exchange"),
                                       cdcLine("2024-03-01 10:00:00", "SHIB", sold2, "400", "crypto_viban_exchange")});
        checkLedgersSurviveLoad(*tm, "large_quantity");
    }
}

void testBlockPitStockSplit() {
    SECTION("BlockPit: a stock split is a split, not an airdrop");
    {
        auto split = parseBlockPit("06.06.2022 07:11:10;Bitpanda Depot - Main;Airdrop;;;AMZN;0.0316512;;;"
                                   "Stock Split;stock-split-trade-538b;API;Bitpanda");
        CHECK(split.getTransactionType() == stock_split);
        CHECK(split.getTransactionTypeString() == "stock_split");
        CHECK(split.getCurrencyType() == "AMZN");
        CHECK_NEAR(split.getAmount(), 0.0316512, 1e-9);
        // Either mark alone is enough (an export without the comment).
        CHECK(parseBlockPit("06.06.2022 07:11:10;Bitpanda;Airdrop;;;AMZN;1;;;;stock-split-trade-1;API;Bitpanda")
                      .getTransactionType() == stock_split);
        // A stock reward stays an airdrop.
        CHECK(parseBlockPit("08.06.2022 17:05:55;Bitpanda;Airdrop;;;AMZN;0.0017584;;;Stock Reward;f071;API;Bitpanda")
                      .getTransactionType() == crypto_airdrop_credited);
        CHECK(ttConverter("stock_split") == stock_split);
        CHECK(ttConverter("Stock_Split") == stock_split);
        CHECK(ttConverter("STOCK_SPLIT\xC3\x84") == STRING);   // a UTF-8 tail: no kind, no UB
    }

    SECTION("A split adds shares: no bonus, nothing spent");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.05.2021 10:00:00", "Bitpanda", "Trade", "EUR", "200", "AMZN", "1"),
                                      bpLine("06.06.2022 07:11:10", "Bitpanda", "Airdrop", "", "", "AMZN", "1", "", "",
                                             "Stock Split", "stock-split-trade-1")};
        auto tm = buildTmFromBlockPitLines(data);
        const auto &amzn = tm->getWallets().at("AMZN");
        CHECK_NEAR(amzn.getBalance(), 2.0, 1e-9);
        CHECK_NEAR(amzn.getBonusBalance(), 0.0, 1e-9);
        CHECK_NEAR(amzn.getMoneySpent(), 200.0, 1e-9);
        // Nothing came in from outside: "Invested" must not rise by the new shares' value.
        CHECK(tm->getUncostedLegs().empty());
    }

    SECTION("Tax: a 2:1 split halves the average cost; no reward, no price needed");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.05.2021 10:00:00", "Depot", "Trade", "EUR", "200", "AMZN", "1", "", "", "", "",
                                             "API", "Depot"),
                                      bpLine("06.06.2022 07:11:10", "Depot", "Airdrop", "", "", "AMZN", "1", "", "",
                                             "Stock Split", "stock-split-trade-1", "API", "Depot"),
                                      bpLine("01.03.2023 10:00:00", "Depot", "Trade", "AMZN", "1", "EUR", "120", "", "", "", "",
                                             "API", "Depot")};
        auto tm = buildTmFromBlockPitLines(data);
        const auto &rows = tm->getTransactions();
        for (const auto &need: Tax::needs(rows)) CHECK(need.rfind("PX;AMZN;", 0) != 0);
        const auto out = Tax::compute(rows, "");
        auto starts = [&out](const std::string &prefix) {
            return std::any_of(out.begin(), out.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
        };
        // One share sold for 120 at an average cost of 100: 20 gain, 1 disposal, 0 rewards.
        CHECK(starts("TY;2023;20;0;0;20;5.5;1;0;"));
        CHECK(!starts("TY;2022;"));
        CHECK(!starts("TW;NOPRICE;"));
    }
}

void testBlockPitTokenMigration() {
    // Bitpanda's token migration: a withdrawal of the old coin and a deposit
    // of the new one, both commented "Merger Crypto", in the same second.
    const std::string buy = bpLine("01.06.2023 10:00:00", "Bitpanda", "Trade", "EUR", "100", "OBT", "18");
    const std::string out = bpLine("27.02.2024 12:46:18", "Bitpanda Depot - Main", "Withdrawal", "OBT", "18", "", "",
                                   "", "", "Merger Crypto", "cc8f");
    const std::string in = bpLine("27.02.2024 12:46:18", "Bitpanda Depot - Main", "Deposit", "", "", "OOB", "90",
                                  "", "", "Merger Crypto", "0c84");
    const std::string sell = bpLine("01.03.2025 10:00:00", "Bitpanda", "Trade", "OOB", "90", "EUR", "150");

    SECTION("BlockPit: a merger's legs are a wallet swap, not a deposit / withdrawal");
    {
        auto credit = parseBlockPit(in);
        CHECK(credit.getTransactionType() == crypto_wallet_swap_credited);
        CHECK(credit.getCurrencyType() == "OOB");
        CHECK_NEAR(credit.getAmount(), 90.0, 1e-9);
        auto debit = parseBlockPit(out);
        CHECK(debit.getTransactionType() == crypto_wallet_swap_debited);
        CHECK(debit.getCurrencyType() == "OBT");
        CHECK_NEAR(debit.getAmount(), -18.0, 1e-9);
        // Other comments stay transfers.
        CHECK(parseBlockPit(bpLine("16.07.2025 14:33:57", "Bitpanda", "Deposit", "", "", "VSN", "1", "", "",
                                   "Stake (In)"))
                      .getTransactionType() == crypto_deposit);
    }

    SECTION("A merger moves the balance: no reward, nothing transferred");
    {
        auto tm = buildTmFromBlockPitLines({blockPitHeader(), buy, out, in});
        const auto &wallets = tm->getWallets();
        CHECK_NEAR(wallets.at("OOB").getBalance(), 90.0, 1e-9);
        CHECK_NEAR(wallets.at("OOB").getBonusBalance(), 0.0, 1e-9);
        if (wallets.count("OBT")) CHECK_NEAR(wallets.at("OBT").getBalance(), 0.0, 1e-9);
        checkLedgersSurviveLoad(*tm, "blockpit_merger");
    }

    SECTION("Two mergers in one second in two accounts keep their own cost");
    {
        auto tm = buildTmFromBlockPitLines({
                blockPitHeader(),
                bpLine("01.06.2023 10:00:00", "Depot A", "Trade", "EUR", "100", "OBT", "18"),
                bpLine("01.06.2023 10:00:00", "Depot B", "Trade", "EUR", "300", "XAA", "10"),
                bpLine("27.02.2024 12:46:18", "Depot A", "Withdrawal", "OBT", "18", "", "", "", "", "Merger Crypto", "a1"),
                bpLine("27.02.2024 12:46:18", "Depot B", "Withdrawal", "XAA", "10", "", "", "", "", "Merger Crypto", "b1"),
                bpLine("27.02.2024 12:46:18", "Depot A", "Deposit", "", "", "OOB", "90", "", "", "Merger Crypto", "a2"),
                bpLine("27.02.2024 12:46:18", "Depot B", "Deposit", "", "", "XNN", "10", "", "", "Merger Crypto", "b2"),
        });
        const auto &wallets = tm->getWallets();
        CHECK_NEAR(static_cast<double>(wallets.at("OOB").getMoneySpent()), 100.0, 1e-9);
        CHECK_NEAR(static_cast<double>(wallets.at("XNN").getMoneySpent()), 300.0, 1e-9);
    }

    SECTION("Tax: the basis carries through a merger; no price needed");
    {
        auto tm = buildTmFromBlockPitLines({blockPitHeader(), buy, out, in, sell});
        const auto &rows = tm->getTransactions();
        for (const auto &need: Tax::needs(rows)) CHECK(need.rfind("PX;", 0) != 0);
        const auto res = Tax::compute(rows, "");
        auto starts = [&res](const std::string &prefix) {
            return std::any_of(res.begin(), res.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
        };
        // Sold for 150 at the carried cost of 100: 50 gain, 0 rewards.
        CHECK(starts("TY;2025;50;0;0;50;"));
        CHECK(!starts("TW;NOPRICE;"));
    }
}

void testBlockPitManualTrades() {
    auto starts = [](const std::vector<std::string> &out, const std::string &prefix) {
        return std::any_of(out.begin(), out.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
    };

    SECTION("BlockPit: EUR out + coin in in the same second is one purchase");
    {
        auto tm = buildTmFromBlockPitLines({blockPitHeader(),
                                            bpLine("01.01.2023 10:00:00", "Bank", "Non-Taxable In", "", "", "EUR", "2000"),
                                            bpLine("24.09.2023 14:18:57", "IRL Käufe", "Withdrawal", "EUR", "1120", "", "",
                                                   "", "", "", "", "API", "Manual"),
                                            bpLine("24.09.2023 14:18:57", "Bitcoin old", "Deposit", "", "", "BTC",
                                                   "0.04491481", "", "", "", "", "API", "Manual"),
                                            bpLine("24.09.2023 14:18:57", "Kraken", "Interest", "", "", "ETH", "0.1")});
        const auto &rows = tm->getTransactions();
        CHECK(rows.size() == 3);
        const auto &btc = tm->getWallets().at("BTC");
        CHECK_NEAR(btc.getBalance(), 0.04491481, 1e-12);
        CHECK_NEAR(btc.getMoneySpent(), 1120.0, 1e-9);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 880.0, 1e-9);
        for (const auto &need: Tax::needs(rows)) CHECK(need.rfind("PX;BTC;", 0) != 0);
        CHECK(!starts(Tax::compute(rows, ""), "TW;UNPAIREDIN;"));
        checkLedgersSurviveLoad(*tm, "blockpit_manual_purchase");
    }

    SECTION("Coin out + another coin in in the same second is one swap; the basis carries");
    {
        auto tm = buildTmFromBlockPitLines({blockPitHeader(),
                                            bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "LTC", "1"),
                                            bpLine("07.06.2024 12:00:00", "\"Crypto com Exchange \"", "Deposit", "", "",
                                                   "BCH", "0.16"),
                                            bpLine("07.06.2024 12:00:00", "\"Crypto com Exchange \"", "Withdrawal", "LTC",
                                                   "1", "", ""),
                                            bpLine("01.03.2025 10:00:00", "Kraken", "Trade", "BCH", "0.16", "EUR", "130")});
        const auto &rows = tm->getTransactions();
        CHECK(rows.size() == 3);
        // Swapped, then sold: both coin wallets end empty.
        CHECK_NEAR(tm->getWallets().at("BCH").getBalance(), 0.0, 1e-12);
        CHECK_NEAR(tm->getWallets().at("LTC").getBalance(), 0.0, 1e-12);
        for (const auto &need: Tax::needs(rows)) CHECK(need.rfind("PX;", 0) != 0);
        CHECK(starts(Tax::compute(rows, ""), "TY;2025;30;0;0;30;"));
    }

    SECTION("Not merged: the same coin, two withdrawals in the second, or a merger");
    {
        auto count = [](const std::vector<std::string> &lines) {
            std::vector<std::string> data{blockPitHeader()};
            data.insert(data.end(), lines.begin(), lines.end());
            TransactionParser parser(data);
            parser.parseFromCsv(Mode::BlockPit);
            return parser.getTransactions().size();
        };
        CHECK(count({bpLine("04.12.2024 14:48:43", "Kraken", "Withdrawal", "BTC", "0.5", "", ""),
                     bpLine("04.12.2024 14:48:43", "Wallet", "Deposit", "", "", "BTC", "0.5")}) == 2);
        CHECK(count({bpLine("04.12.2024 14:48:43", "A", "Withdrawal", "EUR", "10", "", ""),
                     bpLine("04.12.2024 14:48:43", "B", "Withdrawal", "EUR", "20", "", ""),
                     bpLine("04.12.2024 14:48:43", "C", "Deposit", "", "", "BTC", "0.5")}) == 3);
        CHECK(count({bpLine("27.02.2026 12:46:18", "Bitpanda", "Withdrawal", "OBT", "18", "", "", "", "",
                            "Merger Crypto"),
                     bpLine("27.02.2026 12:46:18", "Bitpanda", "Deposit", "", "", "OOB", "18", "", "",
                            "Merger Crypto")}) == 2);
    }

    SECTION("Tax: fees and losses leave the lots; auto-balancing is a transfer");
    {
        auto tm = buildTmFromBlockPitLines({blockPitHeader(),
                                            bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "CRO", "100"),
                                            bpLine("02.01.2024 10:00:00", "Cronos", "Fee", "CRO", "10", "", ""),
                                            bpLine("03.01.2024 10:00:00", "Bitpanda", "Lost", "CRO", "10", "", ""),
                                            bpLine("01.03.2025 10:00:00", "Kraken", "Trade", "CRO", "80", "EUR", "120")});
        const auto out = Tax::compute(tm->getTransactions(), "");
        CHECK(!starts(out, "TW;SKIPPED;"));
        CHECK(!starts(out, "TW;UNCOVERED;"));
        // 80 of 100 coins at 1 € each sold for 120: 40 gain.
        CHECK(starts(out, "TY;2025;40;0;0;40;"));
        auto bal = parseBlockPit(bpLine("24.03.2024 10:00:00", "Manual", "Auto-Balancing In", "", "", "CRO", "9.2"));
        CHECK(bal.getTransactionType() == crypto_transfer);
        CHECK(bal.getTransactionData().transactionTypeString == "crypto_transfer");
    }
}

void testTaxMoves() {
    auto taxOf = [](const std::vector<std::string> &lines) {
        std::vector<std::string> data{blockPitHeader()};
        data.insert(data.end(), lines.begin(), lines.end());
        auto tm = buildTmFromBlockPitLines(data);
        return std::make_pair(Tax::needs(tm->getTransactions()), Tax::compute(tm->getTransactions(), ""));
    };
    auto has = [](const std::vector<std::string> &out, const std::string &prefix) {
        return std::any_of(out.begin(), out.end(), [&](const std::string &l) { return l.rfind(prefix, 0) == 0; });
    };
    const std::string buy = bpLine("01.06.2020 10:00:00", "Bitpanda", "Trade", "EUR", "5000", "BTC", "1");
    const std::string sell = bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "BTC", "0.999", "EUR", "40000");

    SECTION("tax: a move between own wallets keeps the lots (Alt stays tax-free)");
    {
        const auto [needs, out] = taxOf({buy,
                                         bpLine("01.10.2023 09:30:24", "Bitcoin old", "Withdrawal", "BTC", "1", "", ""),
                                         bpLine("01.10.2023 09:30:24", "Kraken", "Deposit", "", "", "BTC", "0.999"),
                                         sell});
        for (const auto &n: needs) CHECK(n.rfind("PX;BTC;2023-10-01", 0) != 0);   // no price for a move
        // 0.999 Alt BTC at a basis of 4995 sold for 40000: a tax-free Alt sale
        // (the TY field holds the Alt proceeds), the move did not re-date it.
        CHECK(has(out, "TY;2024;0;0;40000;0;0;1;0;"));
        CHECK(has(out, "TD;2024-01-01;BTC;0.999;40000;4995;35005;ALT"));
        CHECK(has(out, "TI;MOVE:2023;"));
        CHECK(!has(out, "TW;NOPRICE;"));
        CHECK(!has(out, "TW;UNPAIREDIN;"));
    }

    SECTION("tax: a deposit a day before its withdrawal is the same move");
    {
        const auto [needs, out] = taxOf({buy,
                                         bpLine("30.09.2023 09:00:00", "Kraken", "Deposit", "", "", "BTC", "1"),
                                         bpLine("01.10.2023 08:00:00", "Bitcoin old", "Withdrawal", "BTC", "1", "", ""),
                                         bpLine("01.01.2024 10:00:00", "Kraken", "Trade", "BTC", "1", "EUR", "40000")});
        CHECK(has(out, "TD;2024-01-01;BTC;1;40000;5000;35000;ALT"));
    }

    SECTION("tax: too far apart or too much missing is no move");
    {
        // Three days apart: the deposit is valued on arrival (and needs a price).
        const auto [needs, out] = taxOf({buy,
                                         bpLine("01.10.2023 09:30:24", "Bitcoin old", "Withdrawal", "BTC", "1", "", ""),
                                         bpLine("04.10.2023 09:30:24", "Kraken", "Deposit", "", "", "BTC", "1")});
        CHECK(std::find(needs.begin(), needs.end(), "PX;BTC;2023-10-04") != needs.end());
        CHECK(has(out, "TW;UNPAIREDIN;2023;1"));
        CHECK(!has(out, "TI;MOVE:"));
        // 3 % less arrives an hour later: more than a network fee.
        const auto [needs2, out2] = taxOf({buy,
                                           bpLine("01.10.2023 09:30:24", "Bitcoin old", "Withdrawal", "BTC", "1", "", ""),
                                           bpLine("01.10.2023 10:31:00", "Kraken", "Deposit", "", "", "BTC", "0.97")});
        CHECK(has(out2, "TW;UNPAIREDIN;2023;1"));
        // Within 15 minutes up to 10 % may be the fee of a small transfer...
        const auto [needs4, out4] = taxOf({buy,
                                           bpLine("01.10.2023 09:30:24", "Kraken", "Withdrawal", "BTC", "0.00032", "", ""),
                                           bpLine("01.10.2023 09:30:24", "Bitcoin", "Deposit", "", "", "BTC", "0.0003")});
        CHECK(!has(out4, "TW;UNPAIREDIN;"));
        CHECK(has(out4, "TI;MOVE:2023;"));
        // ... but not more.
        const auto [needs5, out5] = taxOf({buy,
                                           bpLine("01.10.2023 09:30:24", "Kraken", "Withdrawal", "BTC", "1", "", ""),
                                           bpLine("01.10.2023 09:35:00", "Bitcoin", "Deposit", "", "", "BTC", "0.89")});
        CHECK(has(out5, "TW;UNPAIREDIN;2023;1"));
        // More arrives than left: not this withdrawal.
        const auto [needs3, out3] = taxOf({buy,
                                           bpLine("01.10.2023 09:30:24", "Bitcoin old", "Withdrawal", "BTC", "0.5", "", ""),
                                           bpLine("01.10.2023 09:31:00", "Kraken", "Deposit", "", "", "BTC", "0.6")});
        CHECK(!has(out3, "TI;MOVE:"));
    }
}

void testBlockPitManager() {
    SECTION("BlockPit airdrop creates wallet and sets bonus");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Airdrop", "", "", "BTC", "0.5")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK(tm->getWallets().count("BTC") == 1);
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), 0.5, 1e-6);
        // Airdrop should set amount to bonus
        auto &wallet = tm->getWallets().at("BTC");
        CHECK(wallet.getBonusBalance() > 0);
    }

    SECTION("BlockPit trade: crypto credited, fiat balance debited");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Trade", "EUR", "500", "BTC", "0.01")};
        auto tm = buildTmFromBlockPitLines(data);
        // BTC wallet is credited with the purchased quantity
        CHECK(tm->getWallets().count("BTC") == 1);
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), 0.01, 1e-9);
        // The fiat cost is tracked on the crypto wallet (like the CDC parser)
        CHECK_NEAR(tm->getWallets().at("BTC").getMoneySpent(), 500.0, 1e-9);
        // The fiat side is the user's exchange fiat balance: the inner EUR
        // wallet is debited (no outside-wallet bookkeeping for trades)
        CHECK(tm->getWallets().count("EUR") == 1);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), -500.0, 1e-9);
        CHECK(tm->getOutWallets().count("EUR") == 0);
    }

    SECTION("BlockPit sale: crypto debited, fiat proceeds credit the fiat balance");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Trade", "BTC", "0.01", "EUR", "500")};
        auto tm = buildTmFromBlockPitLines(data);
        // The BTC wallet is debited
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), -0.01, 1e-9);
        // The sale reduces the crypto wallet's moneySpent
        CHECK_NEAR(tm->getWallets().at("BTC").getMoneySpent(), -500.0, 1e-9);
        // The fiat proceeds land in the inner EUR wallet with a positive balance
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 500.0, 1e-9);
        CHECK(tm->getOutWallets().count("EUR") == 0);
    }

    SECTION("BlockPit fiat balance nets transfers, deposits and trades");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.01.2026 21:30:23", "Bitpanda", "Non-Taxable In", "", "", "EUR", "1000"),
                                      bpLine("02.01.2026 21:30:23", "Bitpanda", "Trade", "EUR", "600", "BTC", "0.006"),
                                      bpLine("03.01.2026 21:30:23", "Bitpanda", "Trade", "BTC", "0.006", "EUR", "700"),
                                      bpLine("04.01.2026 21:30:23", "Bitpanda", "Withdrawal", "EUR", "300", "", "")};
        auto tm = buildTmFromBlockPitLines(data);
        // 1000 in - 600 spent + 700 proceeds - 300 withdrawn = 800
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 800.0, 1e-9);
        // Money spent stays the net purchase cost (the fiat rows carry no native amount)
        CHECK_NEAR(tm->getWallets().at("BTC").getMoneySpent(), 600.0 - 700.0, 1e-9);
        // Fiat rows must not create a duplicate outside EUR wallet
        CHECK(tm->getOutWallets().count("EUR") == 0);
    }

    SECTION("BlockPit fees reduce the paid side; fee tokens settle their own wallet");
    {
        // Purchase with an EUR fee: charged on top of the outgoing fiat side
        auto tx = parseBlockPit(bpLine("01.10.2026 21:30:23", "Kraken", "Trade", "EUR", "50", "BTC", "0.001", "EUR", "1.50"));
        CHECK_NEAR(tx.getToAmount(), 50.0 + 1.50, 1e-9);
        CHECK_NEAR(tx.getNativeAmount(), 50.0 + 1.50, 1e-9);
        CHECK_NEAR(tx.getAmount(), 0.001, 1e-9);

        // Deposit with an EUR fee (the 51 EUR / 1 EUR Binance case):
        // deducted from what arrives
        auto tx2 = parseBlockPit(bpLine("03.04.2022 12:00:00", "Binance", "Non-Taxable In", "", "", "EUR", "51", "EUR", "1"));
        CHECK_NEAR(tx2.getAmount(), 50.0, 1e-9);

        // A KFEE fee is not a side of the trade: row amounts stay untouched,
        // the fee is only recorded for the manager to settle
        auto tx3 = parseBlockPit(bpLine("01.10.2026 21:30:23", "Kraken", "Trade", "EUR", "50", "BTC", "0.001", "KFEE", "28.51"));
        CHECK_NEAR(tx3.getToAmount(), 50.0, 1e-9);
        CHECK_NEAR(tx3.getAmount(), 0.001, 1e-9);
        CHECK(tx3.getFeeAsset() == "KFEE");

        // Manager: the KFEE gift (held position, not a bonus) minus the KFEE
        // fees leaves exactly the remainder that was held
        std::vector<std::string> data{
                blockPitHeader(),
                bpLine("13.10.2023 11:13:00", "Kraken", "Gift Received", "", "", "KFEE", "10000"),
                bpLine("01.11.2023 21:30:23", "Kraken", "Trade", "EUR", "50", "BTC", "0.001", "KFEE", "28.51"),
                bpLine("02.11.2023 21:30:23", "Kraken", "Trade", "EUR", "100", "BTC", "0.002", "KFEE", "14.82")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("KFEE").getBalance(), 10000.0 - 28.51 - 14.82, 1e-9);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), -150.0, 1e-9);
    }

    SECTION("BlockPit withdrawal debits the asset wallet and credits outside");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Kraken", "Deposit", "", "", "BTC", "0.01"),
                                      bpLine("02.10.2026 21:30:23", "Kraken", "Withdrawal", "BTC", "0.001", "", "")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), 0.009, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("BTC").getBalance(), -0.009, 1e-9);
    }

    SECTION("BlockPit Non-Taxable Out debits instead of inflating the balance");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Kraken", "Non-Taxable In", "", "", "LTC", "0.01"),
                                      bpLine("02.10.2026 21:30:23", "Kraken", "Non-Taxable Out", "LTC", "0.002", "", "")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("LTC").getBalance(), 0.008, 1e-9);
    }

    SECTION("BlockPit swap splits into credit and debit on both wallets");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Trade", "DOGE", "10", "ETH", "0.5")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("ETH").getBalance(), 0.5, 1e-9);
        CHECK_NEAR(tm->getWallets().at("DOGE").getBalance(), -10.0, 1e-9);
        // Credit and debit are both stored, so both survive the save format
        CHECK(tm->getWallets().at("ETH").getTransactions().size() == 1);
        CHECK(tm->getWallets().at("DOGE").getTransactions().size() == 1);
        auto dogeTxs = tm->getWallets().at("DOGE").getTransactions();
        const auto &debit = dogeTxs.front();
        CHECK_NEAR(debit.getAmount(), -10.0, 1e-9);
        CHECK(debit.getCurrencyType() == "DOGE");
    }

    SECTION("BlockPit fee and lost labels debit the asset wallet");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Interest", "", "", "KFEE", "100"),
                                      // Real standalone "Fee" label rows carry the fee in the
                                      // outgoing amount only (no fee columns)
                                      bpLine("02.10.2026 21:30:23", "Bitpanda", "Fee", "KFEE", "28.51", "", "", "", ""),
                                      bpLine("03.10.2026 21:30:23", "Bitpanda", "Lost", "KFEE", "5", "", "")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("KFEE").getBalance(), 100 - 28.51 - 5, 1e-9);
    }

    SECTION("BlockPit: every transaction ends up in a wallet (no dangling ids)");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Trade", "EUR", "500", "BTC", "0.01"),
                                      bpLine("02.10.2026 21:30:23", "Bitpanda", "Trade", "DOGE", "10", "ETH", "0.5"),
                                      bpLine("03.10.2026 21:30:23", "Kraken", "Withdrawal", "BTC", "0.001", "", ""),
                                      bpLine("04.10.2026 21:30:23", "Kraken", "Lost", "DOGE", "1", "", ""),
                                      bpLine("05.10.2026 21:30:23", "Bitpanda", "Mystery Label", "", "", "SOL", "2")};
        auto tm = buildTmFromBlockPitLines(data);
        const auto &wallets = tm->getWallets();
        const auto &outside = tm->getOutWallets();
        std::set<int> ids;
        for (const auto &pair: wallets) ids.insert(pair.second.getWalletId());
        for (const auto &pair: outside) ids.insert(pair.second.getWalletId());
        for (const auto &tx: tm->getTransactions()) {
            CHECK(ids.count(tx.getWalletId()) == 1);
        }
    }

    SECTION("BlockPit: types survive a save/load round trip");
    {
        const std::string dir =
                (std::filesystem::temp_directory_path() / "nf_tx_core_tests").string() + "/bp_roundtrip/";
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Airdrop", "", "", "BTC", "0.5"),
                                      bpLine("02.10.2026 21:30:23", "Kraken", "Non-Taxable In", "", "", "LTC", "1")};
        auto tm = buildTmFromBlockPitLines(data);
        tm->saveData(dir);
        TransactionManager restored;
        restored.loadData(dir);
        TransactionType first = NONE, second = NONE;
        for (const auto &tx: restored.getTransactions()) {
            if (tx.getCurrencyType() == "BTC") first = tx.getTransactionType();
            if (tx.getCurrencyType() == "LTC") second = tx.getTransactionType();
        }
        CHECK(first == crypto_airdrop_credited);
        CHECK(second == crypto_transfer);
        std::filesystem::remove_all(dir);
    }

    SECTION("BlockPit interest creates wallet");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Interest", "", "", "ETH", "1.5")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK(tm->getWallets().count("ETH") == 1);
        CHECK_NEAR(tm->getWallets().at("ETH").getBalance(), 1.5, 1e-6);
    }

    SECTION("Multiple transaction types");
    {
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("01.10.2026 21:30:23", "Bitpanda", "Airdrop", "", "", "BTC", "0.5"),
                                      bpLine("02.10.2026 21:30:23", "Bitpanda", "Interest", "", "", "ETH", "1.5"),
                                      bpLine("03.10.2026 21:30:23", "Kraken", "Deposit", "", "", "XRP", "100")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK(tm->getWallets().count("BTC") == 1);
        CHECK(tm->getWallets().count("ETH") == 1);
        CHECK(tm->getWallets().count("XRP") == 1);
        CHECK(tm->getTransactions().size() == 3);
    }

    SECTION("BlockPit deposit credits the asset wallet and debits the outside ledger");
    {
        // A synthetic row in the shape of a chain deposit into a cold
        // wallet (the committed fixture carries the same shape); the pinned
        // booking is the expectation: the asset wallet is credited, the
        // outside ledger is debited by the same amount, and the row is
        // wired to the asset wallet's id.
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("15.03.2025 10:30:00", "Cold Wallet", "Deposit", "", "", "BTC", "0.021547", "", "", "", "", "Manual", "Manual")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK(tm->getWallets().count("BTC") == 1);
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), 0.021547, 1e-12);
        CHECK_NEAR(tm->getWallets().at("BTC").getMoneySpent(), 0.0, 1e-12);
        CHECK(tm->getOutWallets().count("BTC") == 1);
        CHECK_NEAR(tm->getOutWallets().at("BTC").getBalance(), -0.021547, 1e-12);
        const auto &btc = tm->getWallets().at("BTC");
        CHECK(btc.getTransactions().size() == 1);
        CHECK(btc.getTransactions().front().getWalletId() == btc.getWalletId());
    }

    SECTION("BlockPit fiat deposit stays in the wallet map (no outside entry)");
    {
        // A fiat deposit is booked in the inner fiat wallet only - a separate
        // outside bookkeeping wallet would double-count the row in the list.
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("03.04.2025 09:00:00", "Bank", "Deposit", "", "", "EUR", "51")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK(tm->getWallets().count("EUR") == 1);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 51.0, 1e-9);
        CHECK(tm->getOutWallets().count("EUR") == 0);
    }

    SECTION("BlockPit deposit fee in the incoming asset nets the credit");
    {
        // 51 EUR in, 1 EUR fee, 50 nets into the account: the fee in the
        // incoming asset nets the credit.
        std::vector<std::string> data{blockPitHeader(),
                                      bpLine("03.04.2022 12:00:00", "Binance", "Deposit", "", "", "EUR", "51", "EUR", "1")};
        auto tm = buildTmFromBlockPitLines(data);
        CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 50.0, 1e-9);
        CHECK(tm->getOutWallets().count("EUR") == 0);
    }
}

void testBlockPitTimestampParsing() {
    SECTION("DD.MM.YYYY HH:MM:SS format");
    {
        auto tm1 = TimestampConverter::stringToTmBlockPit("01.12.2023 10:30:45");
        CHECK(tm1.tm_mday == 1);
        CHECK(tm1.tm_mon == 11);  // 0-indexed (December = 11)
        CHECK(tm1.tm_year == 123); // 0-indexed (2023 - 1900 = 123)
        CHECK(tm1.tm_hour == 10);
        CHECK(tm1.tm_min == 30);
        CHECK(tm1.tm_sec == 45);
    }

    SECTION("Edge: single digit day/month");
    {
        auto tm1 = TimestampConverter::stringToTmBlockPit("1.5.2023 09:00:00");
        CHECK(tm1.tm_mday == 1);
        CHECK(tm1.tm_mon == 4);   // May
        CHECK(tm1.tm_year == 123);
    }

    SECTION("Empty string throws");
    {
        checkThrows([] { (void) TimestampConverter::stringToTmBlockPit(""); });
    }
}

void testCdcWalletSignRegression() {
    // Pins the signed-amount convention of the CDC/Kraken modes: CSV amounts
    // are signed, wallets always apply them with addTransaction.
    SECTION("CDC withdrawal debits the asset wallet, credits outside");
    {
        std::vector<std::string> data{CDC_HEADER,
                                      cdcLine("2023-04-01 12:34:56", "BTC", "-1", "-100", "crypto_withdrawal")};
        auto tm = buildTmFromCdcLines(data);
        CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), -1.0, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("BTC").getBalance(), 1.0, 1e-9);
        // The native books on the outside wallet only - the inner count
        // would double the "money spent" card.
        CHECK_NEAR(tm->getWallets().at("BTC").getMoneySpent(), 0.0, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("BTC").getMoneySpent(), 100.0, 1e-9);
    }

    SECTION("CDC withdrawal keeps the inner row with a zeroed native");
    {
        // Witness shape (signed-negative amount, positive native): the inner
        // list keeps the row (balance flow + membership) with native 0, the
        // outside list keeps the parsed native, and the master row keeps it
        // too (the UI transaction list is master-based).
        std::vector<std::string> data{CDC_HEADER,
                                      cdcLine("2023-04-01 12:34:56", "CRO", "-38.90", "14.19", "crypto_withdrawal")};
        auto tm = buildTmFromCdcLines(data);
        tm->calculateWalletBalances();
        CHECK_NEAR(tm->getTotalMoneySpent(), 0.0, 1e-9);
        CHECK_NEAR(tm->getWallets().at("CRO").getBalance(), -38.90, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("CRO").getBalance(), 38.90, 1e-9);
        CHECK_NEAR(tm->getWallets().at("CRO").getMoneySpent(), 0.0, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("CRO").getMoneySpent(), -14.19, 1e-9);
        auto innerRows = tm->getWallets().at("CRO").getTransactions();
        CHECK(innerRows.size() == 1);
        CHECK_NEAR(innerRows.front().getAmount(), -38.90, 1e-12);
        CHECK_NEAR(innerRows.front().getNativeAmount(), 0.0, 1e-12);
        auto outerRows = tm->getOutWallets().at("CRO").getTransactions();
        CHECK(outerRows.size() == 1);
        CHECK_NEAR(outerRows.front().getNativeAmount(), 14.19, 1e-12);
        CHECK_NEAR(tm->getTransactions().front().getNativeAmount(), 14.19, 1e-12);
        // The row-based monthly series: the zeroed inner row contributes 0.
        auto series = tm->getMoneySpentSeries();
        CHECK(series.size() == 1);
        const std::string &row = series.front();
        CHECK_NEAR(std::stold(row.substr(row.find(';') + 1)), 0.0, 1e-12);
    }

    SECTION("CDC deposit books the same outside-only native");
    {
        std::vector<std::string> data{CDC_HEADER,
                                      cdcLine("2023-04-01 12:34:56", "CRO", "10.0", "2.0", "crypto_deposit")};
        auto tm = buildTmFromCdcLines(data);
        CHECK_NEAR(tm->getWallets().at("CRO").getMoneySpent(), 0.0, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("CRO").getMoneySpent(), -2.0, 1e-9);
        CHECK_NEAR(tm->getWallets().at("CRO").getBalance(), 10.0, 1e-9);
        CHECK_NEAR(tm->getOutWallets().at("CRO").getBalance(), -10.0, 1e-9);
    }

    SECTION("CDC swap debited is applied as a plain addition of the signed amount");
    {
        std::vector<std::string> data{CDC_HEADER,
                                      cdcLine("2023-04-01 12:34:56", "ETH", "-2", "-200", "crypto_wallet_swap_debited")};
        auto tm = buildTmFromCdcLines(data);
        CHECK_NEAR(tm->getWallets().at("ETH").getBalance(), -2.0, 1e-9);
        CHECK_NEAR(tm->getWallets().at("ETH").getBonusBalance(), 0.0, 1e-9);
    }
}

void testPriceCache() {
    SECTION("PriceCache replaces entries (regression: stale prices)");
    PriceCache cache;
    cache.addPrice("BTC", 100.0);
    CHECK_NEAR(cache.checkCache("BTC"), 100.0, 1e-9);
    cache.addPrice("BTC", 200.0);
    CHECK_NEAR(cache.checkCache("BTC"), 200.0, 1e-9);       // replaced, not stale
    CHECK(cache.testCache("BTC"));
    CHECK(!cache.testCache("NOPE"));
    CHECK_NEAR(cache.checkCache("NOPE"), -1.0, 1e-9);   // "unknown" sentinel

    StaticPrices staticPrices;
    CHECK(staticPrices.prices.count("BTC") == 1);
    CHECK(staticPrices.prices.at("BTC") > 0);
}

void testXmlSerialization() {
    SECTION("serializeToXml (ASan: dangling node names would abort here)");
    TransactionData tx;
    tx.transactionId = 7;
    tx.transactionDate = TimestampConverter::stringToTm("2023-04-01 12:34:56");
    tx.description = "desc";
    tx.currencyType = "BTC";
    tx.transactionTypeString = "crypto_purchase";
    std::string xml = tx.serializeToXml();
    CHECK(xml.find("BTC") != std::string::npos);
    CHECK(xml.find("crypto_purchase") != std::string::npos);
    CHECK(xml.find("2023-04-01 12:34:56") != std::string::npos);

    WalletData wallet;
    wallet.walletId = 3;
    wallet.currencyType = "ETH";
    std::string walletXml = wallet.serializeToXml();
    CHECK(walletXml.find("ETH") != std::string::npos);
}

void testHarnessNear() {
    SECTION("harness: a figure that is no number passes no check");
    CHECK(isNear(1.0, 1.0, 1e-9) && !isNear(1.0, 1.1, 1e-9));
    CHECK(!isNear(std::numeric_limits<double>::quiet_NaN(), 100.0, 1e-9));
    CHECK(!isNear(100.0, std::numeric_limits<double>::quiet_NaN(), 1e-9));
}

void testFileLogLevels() {
    SECTION("FileLog::setMaxLogLevel (regression: setter was a no-op)");
    FileLog::setMaxLogLevel(3);     // was inverted-bounds / self-assign
    FileLog::setMaxLogLevel(0);
    FileLog::v("t", "v message must not crash");
    FileLog::d("t", "d message");
    FileLog::i("t", "i message");
    const int before = FileLog::getMaxLogLevel();
    FileLog::setMaxLogLevel(FileLog::kWarn);
    CHECK(FileLog::getMaxLogLevel() == FileLog::kWarn);
    FileLog::setMaxLogLevel(FileLog::kError + 1);
    CHECK(FileLog::getMaxLogLevel() == FileLog::kWarn);
    FileLog::setMaxLogLevel(before);
    CHECK(FileLog::getMaxLogLevel() == before);
}

void testReferencedQuietWalletKept() {
    // supercharger_deposit is a type that addCDCTransactionsToWallets
    // deliberately does not add to the wallet's own list. The stored
    // transaction still references that wallet, so removeEmptyWallets must
    // keep it - otherwise the id dangles (Room FK violation, broken saves).
    auto tm = buildTmFromCdcLines(
        {cdcLine("2023-05-01 12:00:00", "SC", "0.5", "5.0", "supercharger_deposit")});
    int wid = -1;
    for (const auto &entry: tm->getWallets()) {
        if (entry.second.getCurrencyType() == "SC") wid = entry.second.getWalletId();
    }
    CHECK(wid != -1);
    CHECK(!tm->getTransactions().empty()
          && tm->getTransactions().front().getWalletId() == wid);
}

void testMoneySpentSeries() {
    SECTION("getMoneySpentSeries buckets monthly and sums to the total");
    auto tm = buildTmFromCdcLines({
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-15 12:34:56", "ETH", "2", "50", "crypto_purchase"),
            cdcLine("2023-05-02 12:34:56", "BTC", "3", "75", "crypto_purchase"),
    });
    auto series = tm->getMoneySpentSeries();
    CHECK(series.size() == 2);
    CHECK(series.front().rfind("2023-04;", 0) == 0);
    CHECK(series.back().rfind("2023-05;", 0) == 0);
    long double sum = 0;
    for (const auto &entry: series) {
        const auto semicolon = entry.find(';');
        if (semicolon == std::string::npos) continue;
        sum += std::stold(entry.substr(semicolon + 1));
    }
    // Same per-wallet accounting the card total uses (inner wallets, EUR skipped).
    long double direct = 0;
    for (const auto &entry: tm->getWallets()) {
        if (entry.first == "EUR") continue;
        direct += static_cast<long double>(entry.second.getMoneySpent());
    }
    CHECK(std::abs(sum - direct) < 1e-6L);
}

void testDailySeries() {
    SECTION("getDailySeries replays the ledgers into the four card-consistent series");
    // Signed CDC amounts: the withdrawal row debits the inner BTC wallet and
    // credits the OUTSIDE wallet (out of the inner-wallet scope). The
    // interest row moves into the bonus balance via setAmountToAmountBonus.
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-03-05 12:00:00", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-03-20 12:00:00", "ETH", "2", "50", "crypto_purchase"),
            cdcLine("2023-04-01 12:00:00", "ETH", "3", "75", "crypto_purchase"),
            cdcLine("2023-04-10 12:00:00", "BTC", "-1", "-20", "crypto_withdrawal"),
            cdcLine("2023-04-12 12:00:00", "BTC", "0.5", "10", "crypto_earn_interest_paid"),
    };
    auto tm = buildTmFromCdcLines(data);
    const auto &curs = tm->getCurrencies();
    std::vector<double> prices(curs.size(), 0.0);
    for (size_t i = 0; i < curs.size(); i++) {
        if (curs[i] == "BTC") prices[i] = 100.0;
        if (curs[i] == "ETH") prices[i] = 50.0;
    }
    tm->setPrices(prices);
    tm->calculateWalletBalances();

    auto rows = tm->getDailySeries();
    CHECK(rows.size() == 20); // 5 active days x 4 series
    // std::to_string doubles: 6 fixed decimals (same convention as
    // getMoneySpentSeries).
    CHECK(rows.front() == "spent;2023-03-05;100.000000");

    // Collect the per-day points and check the exact expected values.
    std::map<std::string, long double> spent, value, pl, bonus;
    std::string currentDay;
    bool firstDayRow = true;
    size_t orderInDay = 0;
    for (const auto &row: rows) {
        // "series;YYYY-MM-DD;value"
        auto i1 = row.find(';');
        auto i2 = row.find(';', i1 + 1);
        CHECK(i1 != std::string::npos && i2 != std::string::npos);
        std::string series = row.substr(0, i1);
        std::string key = row.substr(i1 + 1, i2 - i1 - 1);
        long double v = std::stold(row.substr(i2 + 1));
        std::map<std::string, long double> *target = nullptr;
        size_t order = 1; // spent=0, value=1, pl=2, bonus=3
        if (series == "spent") {
            target = &spent;
            order = 0;
        } else if (series == "value") {
            target = &value;
        } else if (series == "pl") {
            target = &pl;
            order = 2;
        } else if (series == "bonus") {
            target = &bonus;
            order = 3;
        } else {
            CHECK(false);
            continue;
        }
        if (key != currentDay) {
            currentDay = key;
            firstDayRow = true;
        }
        // The four rows of one day keep spent..bonus order and days rise.
        CHECK(firstDayRow ? order == 0 : order > orderInDay);
        firstDayRow = false;
        orderInDay = order;
        (*target)[key] = v;
    }
    CHECK(spent["2023-03-05"]== 100.0L);
    CHECK(value["2023-03-05"]== 100.0L); // 1 BTC x 100
    CHECK(pl["2023-03-05"]== 0.0L);
    CHECK(bonus["2023-03-05"]== 0.0L);
    CHECK(spent["2023-03-20"]== 50.0L);
    CHECK(value["2023-03-20"]== 200.0L); // 1 BTC + 2 ETH
    CHECK(pl["2023-03-20"]== 50.0L); // 200 - 150
    CHECK(spent["2023-04-01"]== 75.0L);
    CHECK(value["2023-04-01"]== 350.0L); // 1 BTC + 5 ETH
    // The withdrawal's native books on the outside wallet only: the day
    // still emits (the balance delta is real) with zero spent flow.
    CHECK(spent["2023-04-10"]== 0.0L);
    CHECK(value["2023-04-10"]== 250.0L); // 0 BTC + 5 ETH
    CHECK(pl["2023-04-10"]== 25.0L); // 250 - (100 + 50 + 75 + 0)
    CHECK(spent["2023-04-12"]== 10.0L);
    CHECK(value["2023-04-12"]== 300.0L); // 0.5 BTC + 5 ETH
    CHECK(pl["2023-04-12"]== 65.0L); // 300 - 235
    CHECK(bonus["2023-04-12"]== 50.0L); // 0.5 BTC x 100

    // Telescoping: the series must land exactly on the card totals.
    long double spentSum = 0;
    for (const auto &entry: spent) spentSum += entry.second;
    CHECK_NEAR(static_cast<double>(spentSum), tm->getTotalMoneySpent(), 1e-9);
    CHECK_NEAR(static_cast<double>(value["2023-04-12"]),
               tm->getTotalValueOfAssets(), 1e-9);
    CHECK_NEAR(static_cast<double>(bonus["2023-04-12"]),
               tm->getTotalBonus(), 1e-9);
    CHECK_NEAR(static_cast<double>(pl["2023-04-12"]),
               tm->getTotalValueOfAssets() - tm->getTotalMoneySpent(), 1e-9);

    // An unsorted file yields the same daily series (chronological replay):
    {
        std::vector<std::string> shuffled = data; // header at 0, lines at 1..5
        // Reorder the data lines so the file order no longer matches the dates.
        std::swap(shuffled[3], shuffled[5]);
        std::swap(shuffled[2], shuffled[4]);
        auto tmShuffled = buildTmFromCdcLines(shuffled); // same currencies
        tmShuffled->setPrices(prices);
        tmShuffled->calculateWalletBalances();
        CHECK(tmShuffled->getDailySeries() == rows);
    }

    // An empty manager yields no series lines.
    {
        auto empty = std::make_unique<TransactionManager>();
        CHECK(empty->getDailySeries().empty());
    }
}

void testSubDailySeries() {
    SECTION("sub-daily series bucket into fixed slots and carry state across the fromEpoch cut");
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 06:23:00", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-01 11:59:00", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-01 12:01:00", "ETH", "2", "50", "crypto_purchase"),
            cdcLine("2023-04-02 00:30:00", "BTC", "-1", "-50", "crypto_withdrawal"),
    };
    auto tm = buildTmFromCdcLines(data);
    tm->calculateWalletBalances();

    // 6h slots: 06:23 + 11:59 both floor to the 06:00-12:00 slot. The
    // withdrawal slot carries a balance delta but zero spent flow (its
    // native books outside), so it stays in the wallet series but is
    // skipped by the spent series.
    {
        auto spent = tm->getSubDailySpentSeries(6 * 3600);
        CHECK(spent.size() == 2);
        CHECK(spent[0] == "2023-04-01 06:00;200.000000");
        CHECK(spent[1] == "2023-04-01 12:00;50.000000");
    }
    {
        auto wallet = tm->getSubDailyWalletSeries(6 * 3600);
        // One line per (slot, currency) that changed; running token state.
        CHECK(wallet.size() == 3);
        CHECK(wallet[0] == "BTC;2023-04-01 06:00;2.000000;0.000000");
        CHECK(wallet[1] == "ETH;2023-04-01 12:00;2.000000;0.000000");
        CHECK(wallet[2] == "BTC;2023-04-02 00:00;1.000000;0.000000");
    }

    // 15m slots: 06:23 -> 06:15, 11:59 -> 11:45, 12:01 -> 12:00, 00:30 -> 00:30.
    {
        auto spent = tm->getSubDailySpentSeries(15 * 60);
        CHECK(spent.size() == 3);
        CHECK(spent[0] == "2023-04-01 06:15;100.000000");
        CHECK(spent[1] == "2023-04-01 11:45;100.000000");
        CHECK(spent[2] == "2023-04-01 12:00;50.000000");
    }

    // fromEpoch cut: earlier slots are NOT emitted, but they still fed the
    // running state. The LIMITED wallet window additionally opens with the
    // state carried in from before the cut (BTC held 2.0), at the
    // fromEpoch slot key.
    {
        std::tm cut = {};
        cut.tm_year = 2023 - 1900; cut.tm_mon = 3; cut.tm_mday = 1;
        cut.tm_hour = 12; cut.tm_min = 0; cut.tm_sec = 0;
        const long long from = DateUtil::utcSeconds(cut);
        auto spent = tm->getSubDailySpentSeries(6 * 3600, from);
        CHECK(spent.size() == 1);
        CHECK(spent[0] == "2023-04-01 12:00;50.000000");
        auto wallet = tm->getSubDailyWalletSeries(6 * 3600, from);
        CHECK(wallet.size() == 3);
        CHECK(wallet[0] == "BTC;2023-04-01 12:00;2.000000;0.000000"); // opening line
        CHECK(wallet[1] == "ETH;2023-04-01 12:00;2.000000;0.000000");
        CHECK(wallet[2] == "BTC;2023-04-02 00:00;1.000000;0.000000");
    }

    // Degenerate input: invalid window sizes give no rows (and no crash).
    CHECK(tm->getSubDailySpentSeries(0).empty());
    CHECK(tm->getSubDailyWalletSeries(-5).empty());
}

void testSubDailyOpeningLine() {
    SECTION("limited sub-daily window opens with the state carried in from before the cut");
    // Main dataset (6h slots, cut 2023-03-15 00:00 UTC):
    //  ETH bought well before the cut, then CLOSED before the cut,
    //  BTC bought before the cut, one withdrawal INSIDE the window,
    //  LUNA created inside the window (earn, balance+bonus).
    auto buildMain = []() {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-02-10 09:00:00", "ETH", "3", "60", "crypto_purchase"),
                cdcLine("2023-03-01 10:00:00", "BTC", "2", "200", "crypto_purchase"),
                cdcLine("2023-03-05 22:00:00", "ETH", "-3", "-60", "crypto_withdrawal"),
                cdcLine("2023-03-16 07:00:00", "BTC", "-1", "-100", "crypto_withdrawal"),
                cdcLine("2023-03-18 12:30:00", "LUNA", "2", "4", "crypto_earn_interest_paid"),
        };
        auto tm = buildTmFromCdcLines(data);
        tm->calculateWalletBalances();
        return tm;
    };
    auto cutAt = [](int year, int month, int day) {
        std::tm cut = {};
        cut.tm_year = year - 1900; cut.tm_mon = month - 1; cut.tm_mday = day;
        cut.tm_hour = 0; cut.tm_min = 0; cut.tm_sec = 0;
        return DateUtil::utcSeconds(cut);
    };
    const long long march15 = cutAt(2023, 3, 15);
    const long long march01 = cutAt(2023, 3, 1);

    // Held position (BTC) gets the opening line at the fromEpoch slot key;
    // the changed slot inside the window continues from it (2 - 1 = 1).
    // The closed currency (ETH) and the zero-at-cut currency (LUNA) do not
    // get opening lines.
    {
        auto tm = buildMain();
        auto rows = tm->getSubDailyWalletSeries(6 * 3600, march15);
        CHECK(rows.size() == 3);
        CHECK(rows[0] == "BTC;2023-03-15 00:00;2.000000;0.000000");
        CHECK(rows[1] == "BTC;2023-03-16 06:00;1.000000;0.000000");
        CHECK(rows[2] == "LUNA;2023-03-18 12:00;2.000000;2.000000");
    }

    // A transaction EXACTLY at the cut: the opening line is the state
    // BEFORE it (4.0), the changed-slot line in the same slot is after (3.0).
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-03-01 10:00:00", "BTC", "4", "120", "crypto_purchase"),
                cdcLine("2023-03-15 00:00:00", "BTC", "-1", "-30", "crypto_withdrawal"),
        };
        auto tm = buildTmFromCdcLines(data);
        auto rows = tm->getSubDailyWalletSeries(6 * 3600, march15);
        CHECK(rows.size() == 2);
        CHECK(rows[0] == "BTC;2023-03-15 00:00;4.000000;0.000000");
        CHECK(rows[1] == "BTC;2023-03-15 00:00;3.000000;0.000000");
    }

    // Zero position at the window start (first activity AFTER the cut):
    // no opening line, the plain changed-slot emission only.
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-03-16 07:00:00", "SOL", "2", "40", "crypto_purchase"),
        };
        auto tm = buildTmFromCdcLines(data);
        auto rows = tm->getSubDailyWalletSeries(6 * 3600, march15);
        CHECK(rows.size() == 1);
        CHECK(rows[0] == "SOL;2023-03-16 06:00;2.000000;0.000000");
    }

    // Fully stale export (everything before the cut): the opening state
    // stands alone at the fromEpoch slot key.
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-01-05 09:15:00", "BTC", "1.5", "50", "crypto_purchase"),
        };
        auto tm = buildTmFromCdcLines(data);
        auto rows = tm->getSubDailyWalletSeries(6 * 3600, march01);
        CHECK(rows.size() == 1);
        CHECK(rows[0] == "BTC;2023-03-01 00:00;1.500000;0.000000");
    }

    // Bonus-only position (earned, then the balance drawn down to zero):
    // the opening line carries the bonus with a zero balance.
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-02-20 09:00:00", "LUNA", "2", "4", "crypto_earn_interest_paid"),
                cdcLine("2023-02-21 10:00:00", "LUNA", "-2", "-4", "crypto_withdrawal"),
        };
        auto tm = buildTmFromCdcLines(data);
        auto rows = tm->getSubDailyWalletSeries(6 * 3600, march01);
        CHECK(rows.size() == 1);
        CHECK(rows[0] == "LUNA;2023-03-01 00:00;0.000000;2.000000");
    }

    // Backward compatibility: fromEpoch = 0 (unlimited) emits NO opening
    // line - the plain changed-slot series is byte-identical to before.
    {
        auto tm = buildMain();
        auto rows = tm->getSubDailyWalletSeries(6 * 3600);
        CHECK(rows.size() == 5);
        CHECK((rows == std::vector<std::string>({
                "ETH;2023-02-10 06:00;3.000000;0.000000",
                "BTC;2023-03-01 06:00;2.000000;0.000000",
                "ETH;2023-03-05 18:00;0.000000;0.000000",
                "BTC;2023-03-16 06:00;1.000000;0.000000",
                "LUNA;2023-03-18 12:00;2.000000;2.000000",
        })));
    }
}

void testDailyWalletSeries() {
    SECTION("getDailyWalletSeries: running token amounts per inner wallet (buffer-inclusive scope)");
    // The viban row is written raw (cdcLine cannot fill the To columns): it
    // hits the inner EUR wallet (a first-class line now: the per-wallet
    // family is buffer-inclusive) and the CRO wallet.
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1.0", "100", "crypto_purchase"),
            cdcLine("2023-04-02 09:00:00", "ETH", "2.0", "50", "crypto_purchase"),
            cdcLine("2023-04-03 08:00:00", "LUNA", "3.0", "5", "crypto_earn_interest_paid"),
            cdcLine("2023-04-05 09:00:00", "BTC", "-0.5", "100", "crypto_withdrawal"),
            "2023-04-06 11:00:00,eur buy,EUR,-30,CRO,1.5,USD,30,30,viban_purchase,",
    };
    auto tm = buildTmFromCdcLines(data);
    auto rows = tm->getDailyWalletSeries();
    // One line per (wallet, active day), chronological, running values;
    // per day the currencies are alphabetical (CRO < EUR on the 06th).
    CHECK((rows == std::vector<std::string>({
            "BTC;2023-04-01;1.000000;0.000000",
            "ETH;2023-04-02;2.000000;0.000000",
            "LUNA;2023-04-03;3.000000;3.000000",
            "BTC;2023-04-05;0.500000;0.000000",   // 1.0 - 0.5, carried over the gap
            "CRO;2023-04-06;1.500000;0.000000",
            "EUR;2023-04-06;-30.000000;0.000000"   // the buffer's fiat leg
    })));
    // Telescoping: the last running point of each currency equals its
    // wallet (the EUR side included - that is the buffer-inclusive scope).
    std::map<std::string, long double> lastBal, lastBonus;
    for (const auto &row: rows) {
        auto p1 = row.find(';');
        auto p2 = row.find(';', p1 + 1);
        auto p3 = row.find(';', p2 + 1);
        lastBal[row.substr(0, p1)] = std::stold(row.substr(p2 + 1, p3 - p2 - 1));
        lastBonus[row.substr(0, p1)] = std::stold(row.substr(p3 + 1));
    }
    for (const auto &entry: tm->getWallets()) {
        CHECK_NEAR(lastBal[entry.first], entry.second.getBalance(), 1e-12);
        CHECK_NEAR(lastBonus[entry.first], entry.second.getBonusBalance(), 1e-12);
    }
    // REGRESSION GUARD on the scope split: the 4-line TOTAL family on the
    // SAME state keeps its pinned crypto-only bytes (the buffer flow never
    // leaks into spent/value/pl/bonus) - these are the pre-split bytes of
    // exactly this fixture. The values use the static price table (BTC,
    // ETH, CRO rows), so a table refresh moves them.
    CHECK((tm->getDailySeries() == std::vector<std::string>({
            "spent;2023-04-01;100.000000",
            "value;2023-04-01;43562.000000",
            "pl;2023-04-01;43462.000000",
            "bonus;2023-04-01;0.000000",
            "spent;2023-04-02;50.000000",
            "value;2023-04-02;46472.700000",
            "pl;2023-04-02;46322.700000",
            "bonus;2023-04-02;0.000000",
            "spent;2023-04-03;5.000000",
            "value;2023-04-03;46472.700000",
            "pl;2023-04-03;46317.700000",
            "bonus;2023-04-03;0.000000",
            "spent;2023-04-05;0.000000",
            "value;2023-04-05;24691.700000",
            "pl;2023-04-05;24536.700000",
            "bonus;2023-04-05;0.000000",
            "spent;2023-04-06;30.000000",
            "value;2023-04-06;24691.746517",
            "pl;2023-04-06;24506.746517",
            "bonus;2023-04-06;0.000000"
    })));
    {
        auto emptyTm = std::make_unique<TransactionManager>();
        CHECK(emptyTm->getDailyWalletSeries().empty());
    }
}

void testDailyWalletSeriesEurScope() {
    SECTION("per-wallet daily series: the EUR buffer line is first-class (multi-day running balance)");
    // Multi-day buffer (the exchange-fiat side of internal movements):
    // 1000 in, 600 spent on 0.006 BTC, 700 sale proceeds back, 300
    // withdrawn -> hand-checked running EUR 1000 / 400 / 1100 / 800, with
    // the BTC side 0.006 / 0.0 over days 2..3.
    std::vector<std::string> data{
            blockPitHeader(),
            bpLine("01.01.2026 21:30:23", "Bitpanda", "Non-Taxable In", "", "", "EUR", "1000"),
            bpLine("02.01.2026 21:30:23", "Bitpanda", "Trade", "EUR", "600", "BTC", "0.006"),
            bpLine("03.01.2026 21:30:23", "Bitpanda", "Trade", "BTC", "0.006", "EUR", "700"),
            bpLine("04.01.2026 21:30:23", "Bitpanda", "Withdrawal", "EUR", "300", "", ""),
    };
    auto tm = buildTmFromBlockPitLines(data);
    CHECK((tm->getDailyWalletSeries() == std::vector<std::string>({
            "EUR;2026-01-01;1000.000000;0.000000",
            "BTC;2026-01-02;0.006000;0.000000",
            "EUR;2026-01-02;400.000000;0.000000",
            "BTC;2026-01-03;0.000000;0.000000",
            "EUR;2026-01-03;1100.000000;0.000000",
            "EUR;2026-01-04;800.000000;0.000000"})));
    // The series lands on the wallet balances (the buffer included).
    CHECK_NEAR(tm->getWallets().at("EUR").getBalance(), 800.0, 1e-9);
    CHECK_NEAR(tm->getWallets().at("BTC").getBalance(), 0.0, 1e-9);
}

void testSubDailyWalletSeriesEurScope() {
    SECTION("sub-daily per-wallet series: the EUR line + the limited-window opening carries the buffer");
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-03-01 12:00:00", "BTC", "1.0", "100", "crypto_purchase"),
            "2023-03-02 12:00:00,eur buy,EUR,-30,CRO,1.5,USD,30,30,viban_purchase,",
    };
    auto tm = buildTmFromCdcLines(data);
    // Unlimited: the EUR wallet's changed slot is an emitted line (stable
    // per-slot alphabetical order: CRO before EUR).
    CHECK((tm->getSubDailyWalletSeries(6 * 3600) == std::vector<std::string>({
            "BTC;2023-03-01 12:00;1.000000;0.000000",
            "CRO;2023-03-02 12:00;1.500000;0.000000",
            "EUR;2023-03-02 12:00;-30.000000;0.000000"})));
    // Fully stale limited window (all activity before the cut): only the
    // opening lines, and they carry the EUR position the window inherits.
    const long long from = 1677996000LL; // 2023-03-05 06:00:00 UTC (grid-aligned)
    CHECK((tm->getSubDailyWalletSeries(6 * 3600, from) == std::vector<std::string>({
            "BTC;2023-03-05 06:00;1.000000;0.000000",
            "CRO;2023-03-05 06:00;1.500000;0.000000",
            "EUR;2023-03-05 06:00;-30.000000;0.000000"})));
}

void testUncostedLegs() {
    SECTION("getUncostedLegs: coin movements booked without a cost, per wallet and day");
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1.0", "100", "crypto_purchase"),
            cdcLine("2023-04-02 09:00:00", "ETH", "2.0", "50", "crypto_deposit"),
            cdcLine("2023-04-03 08:00:00", "LUNA", "3.0", "5", "crypto_earn_interest_paid"),
            cdcLine("2023-04-05 09:00:00", "BTC", "-0.5", "100", "crypto_withdrawal"),
            cdcLine("2023-04-05 10:00:00", "BTC", "-0.25", "40", "crypto_withdrawal"),
            cdcLine("2023-04-06 10:00:00", "ETH", "0.5", "20", "crypto_deposit"),
            cdcLine("2023-04-06 11:00:00", "ETH", "-0.5", "20", "crypto_withdrawal"),
            "2023-04-07 11:00:00,eur buy,EUR,-30,CRO,1.5,USD,30,30,viban_purchase,",
    };
    auto tm = buildTmFromCdcLines(data);
    // The purchase, the reward and the EUR-funded buy carry a cost or are
    // income; the deposits and withdrawals book a zero cost on the inner
    // wallet. Same-day legs net; a day that nets to zero emits nothing.
    // Every CDC row carries its EUR value: the legs need no price (the
    // qty without a value is 0). Signed like the qty.
    CHECK((tm->getUncostedLegs() == std::vector<std::string>({
            "ETH;2023-04-02;0.000000;50.000000",
            "BTC;2023-04-05;0.000000;-140.000000",
    })));
    // A deposit without an EUR value: its qty is left for the app to price.
    CHECK((buildTmFromCdcLines({CDC_HEADER,
                                cdcLine("2023-04-02 09:00:00", "ETH", "2.0", "0", "crypto_deposit"),
                                cdcLine("2023-04-03 09:00:00", "ETH", "1.0", "30", "crypto_deposit")})
                   ->getUncostedLegs() == std::vector<std::string>({
            "ETH;2023-04-02;2.000000;0.000000",
            "ETH;2023-04-03;0.000000;30.000000",
    })));
    CHECK(buildTmFromCdcLines({CDC_HEADER,
                               cdcLine("2023-04-01 12:34:56", "BTC", "1.0", "100", "crypto_purchase")})
                  ->getUncostedLegs().empty());
}

void testDailyWalletSeriesEdges() {
    SECTION("getDailyWalletSeries edges: single day, same-day ties, zero-net day, no activity");
    // Single-day wallet: exactly one point, the inception-referenced value.
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-05-10 08:00:00", "BTC", "2.5", "100", "crypto_purchase"),
        };
        auto tm = buildTmFromCdcLines(data);
        CHECK((tm->getDailyWalletSeries() == std::vector<std::string>({
                "BTC;2023-05-10;2.500000;0.000000"})));
    }
    // Same-day ties: several currencies changing on one day keep a
    // deterministic row order (day-major, currencies alphabetical within
    // the day) - re-runs emit byte-identical rows, and the BTC day total
    // is the running sum of its same-day deltas.
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-05-10 08:00:00", "BTC", "1.0", "100", "crypto_purchase"),
                cdcLine("2023-05-10 09:00:00", "ETH", "2.0", "50", "crypto_purchase"),
                cdcLine("2023-05-10 10:00:00", "BTC", "0.5", "50", "crypto_purchase"),
        };
        auto tm = buildTmFromCdcLines(data);
        auto first = tm->getDailyWalletSeries();
        CHECK((first == tm->getDailyWalletSeries()));   // stable across re-runs
        CHECK((first == std::vector<std::string>({
                "BTC;2023-05-10;1.500000;0.000000",
                "ETH;2023-05-10;2.000000;0.000000"})));
    }
    // Zero-net day: a day that returns the balance to the previous running
    // total emits nothing ("totals changed" is the emission contract).
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-05-10 08:00:00", "BTC", "1.0", "100", "crypto_purchase"),
                cdcLine("2023-05-10 09:00:00", "BTC", "-1.0", "100", "crypto_withdrawal"),
        };
        auto tm = buildTmFromCdcLines(data);
        CHECK(tm->getDailyWalletSeries().empty());
    }
    // No activity at all: a manager that processes without any
    // transactions (setTransactions refuses the empty set, so this goes
    // through processTransactions directly) has no wallets and no series.
    {
        TransactionManager empty;
        empty.processTransactions();
        CHECK(empty.getWallets().empty());
        CHECK(empty.getDailyWalletSeries().empty());
    }
}

void testParseBudget() {
    // B22: a hard wall-clock budget must abort a pathological parse instead of
    // wedging the single JNI thread. Negative budget = already expired.
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-02 12:34:56", "ETH", "2", "200", "crypto_purchase"),
    };
    // Expired budget: the parse loop must abort before taking any line
    // (the empty result then surfaces as a clean parse failure upstream).
    ParseBudget::setMs(-1);
    CHECK(ParseBudget::exceeded());
    TransactionParser parserAborted(data);
    parserAborted.parseFromCsv(Mode::CDC);
    CHECK(parserAborted.getTransactions().empty());
    // The cut becomes queryable: both data lines were never parsed (the
    // header is stripped from the loop input before the first line).
    CHECK(ParseBudget::wasCut());
    CHECK(ParseBudget::unprocessedRows() == 2);

    // A fresh parse unit (the positive budget the app always sends) resets
    // the result state: the normal parse of the SAME fixture reports no
    // cut - the flags never leak across parses.
    ParseBudget::setMs(120000);
    CHECK(!ParseBudget::exceeded());
    auto tmOk = buildTmFromCdcLines(data);
    CHECK(tmOk->getTransactions().size() == 2);
    CHECK(tmOk->getWallets().size() == 2);
    CHECK(!ParseBudget::wasCut());
    CHECK(ParseBudget::unprocessedRows() == 0);
}

void testXmlRoundTrip() {
    SECTION("XML round trip: serializeToXml -> deserializeFromXml");
    // The deserialization side used to be unexercised (only the ASan
    // dangling-node serialization check existed); both structs must come
    // back field-for-field, including the awkward ones.
    TransactionData tx;
    tx.transactionId = 12;
    tx.walletId = 3;
    tx.fromWalletId = 5;
    tx.description = "round trip test";
    tx.transactionDate = TimestampConverter::stringToTm("2024-02-29 01:02:03");
    tx.currencyType = "BTC";
    tx.toCurrencyType = "EUR";
    tx.feeAsset = "ETH";
    tx.amount = -0.5L;             // signed (debit) survives
    tx.toAmount = 99999.987654L;   // 6 decimals = std::to_string precision
    tx.nativeAmount = 12.345678L;
    tx.amountBonus = 0.0L;
    tx.transactionTypeOrdinal = 7;
    tx.transactionTypeString = "crypto_sale";
    tx.transactionHash = "abcd1234";
    tx.isOutsideTransaction = true;
    tx.excludedFromTotals = true;
    tx.notes = "";                 // empty field: prints as <notes/>, parses back empty
    std::string xml = tx.serializeToXml();

    TransactionData back;
    back.deserializeFromXml(xml);
    CHECK(back.transactionId == 12);
    CHECK(back.walletId == 3);
    CHECK(back.fromWalletId == 5);
    CHECK(back.description == tx.description);
    CHECK(back.transactionDate.tm_year == tx.transactionDate.tm_year);
    CHECK(back.transactionDate.tm_mon == tx.transactionDate.tm_mon);
    CHECK(back.transactionDate.tm_mday == 29);
    CHECK(back.transactionDate.tm_hour == 1);
    CHECK(back.transactionDate.tm_min == 2);
    CHECK(back.transactionDate.tm_sec == 3);
    CHECK(back.currencyType == "BTC");
    CHECK(back.toCurrencyType == "EUR");
    CHECK(back.feeAsset == "ETH");
    CHECK(back.amount == -0.5L);
    CHECK(back.toAmount == 99999.987654L);
    CHECK(back.nativeAmount == 12.345678L);
    CHECK(back.amountBonus == 0.0L);
    CHECK(back.transactionTypeOrdinal == 7);
    CHECK(back.transactionTypeString == "crypto_sale");
    CHECK(back.transactionHash == "abcd1234");
    CHECK(back.isOutsideTransaction);
    CHECK(back.excludedFromTotals);
    CHECK(back.notes.empty());

    // A leading XML declaration must be stripped before the field scan.
    TransactionData back2;
    back2.deserializeFromXml(std::string("<?xml version='1.0' encoding='UTF-8'?>") + xml);
    CHECK(back2.transactionId == 12);
    CHECK(back2.transactionDate.tm_mday == 29);
    CHECK(back2.amount == -0.5L);

    WalletData w0;
    w0.walletId = 4;
    w0.currencyType = "USDT";
    w0.balance = -12.5;
    w0.nativeBalance = 300.125;
    w0.bonusBalance = 0.012345;
    w0.moneySpent = 777.75;
    w0.isOutsideWallet = false;
    w0.notes = "n";
    WalletData w1;
    WalletData::deserializeFromXml(WalletData::serializeToXml(w0), w1);
    CHECK(w1.walletId == 4);
    CHECK(w1.currencyType == "USDT");
    CHECK(w1.balance == -12.5);
    CHECK(w1.nativeBalance == 300.125);
    CHECK(w1.bonusBalance == 0.012345);
    CHECK(w1.moneySpent == 777.75);
    CHECK(!w1.isOutsideWallet);
    CHECK(w1.notes == "n");
}

void testAssetValue() {
    SECTION("AssetValue: cache hit, static fallback, unknown, mismatched load");
    // AssetValue (the core's no-internet placeholder price path, compiled
    // into the app) had no test coverage of its own.
    AssetValue av;
    CHECK(av.getPrice("ZZZTEST") == 0.0);     // cache miss + not in the table
    StaticPrices staticPrices;
    CHECK(av.getPrice("BTC") == staticPrices.prices.at("BTC"));   // static fallback
    CHECK(av.getPrice("BTC") > 0.0);
    av.loadCacheWithData({"BTC"}, {123.456});
    CHECK(av.getPrice("BTC") == 123.456);     // fresh cache wins over the table
    // Defensive pairing: only the overlapping prefix of mismatched vectors.
    av.loadCacheWithData({"AAA1", "AAA2", "AAA3"}, {1.5, 2.5});
    CHECK(av.getPrice("AAA1") == 1.5);
    CHECK(av.getPrice("AAA2") == 2.5);
    CHECK(av.getPrice("AAA3") == 0.0);
}

void testStaticPricesNoPlaceholders() {
    SECTION("StaticPrices: no guessed placeholder values");
    // A row values a holding until a live price lands and is the reference
    // the namesake guard judges a searched coin against, so a guess shows a
    // wrong value. Guessed rows copy a round value across unrelated coins;
    // real prices almost never repeat.
    StaticPrices table;
    std::map<double, int> uses;
    for (const auto &[symbol, price] : table.prices) {
        CHECK(price >= 0.0);
        if (price > 0.0) ++uses[price];   // 0.0 = deliberately unpriced
    }
    for (const auto &[price, count] : uses)
        CHECK(count <= 2);
    // EV (Everything) was 100x its coin; LKI has no coin to take a price from.
    CHECK(table.prices.at("EV") < 0.001);
    CHECK(table.prices.count("LKI") == 0);
    // Coins held from an exchange whose own list prices them (2026-12-27): the
    // rows were up to 2500x off, and the namesake guard then refused the right price.
    const std::map<std::string, double> listed{{"AI", 0.0092}, {"AIAGENT", 1.28e-05}, {"EYWA", 2.97e-05}, {"GODL", 4.5e-05},
                                               {"KIMA", 0.0036}, {"LUNR", 0.0457}, {"NIGHT", 0.0373}, {"NPC", 0.0089}, {"SUIAI", 0.00105},
                                               {"TAI", 0.00058}};
    for (const auto &[symbol, eur] : listed) {
        CHECK(table.prices.at(symbol) < eur * 2.0);
        CHECK(table.prices.at(symbol) > eur / 2.0);
    }
    // Rows that carried a namesake's price (2026-12-27): ADS was Adshares, EMT EarthMeta,
    // GPT Gold Park, NEIRO the First Neiro, CAM and LAI two unrelated AI coins.
    const std::map<std::string, double> renamed{{"ADS", 0.000167}, {"BEST", 0.173}, {"CAM", 0.00019}, {"EMT", 0.000202},
                                                {"GPT", 2.02e-05}, {"LAI", 4.64e-06}, {"NEIRO", 0.000268}, {"STEEL", 1287.0}};
    for (const auto &[symbol, eur] : renamed) {
        CHECK(table.prices.at(symbol) < eur * 2.0);
        CHECK(table.prices.at(symbol) > eur / 2.0);
    }
}

void testPriceHierarchyReorder() {
    SECTION("AssetValue: stale (any age) beats the static baseline; getStale sentinel");
    // The reordered hierarchy: fresh (5-min TTL) -> stale (any age) ->
    // static baseline -> 0.0, plus the getStale accessor it leans on.
    PriceCache pc;
    CHECK_NEAR(pc.getStale("NEVER1"), -1.0, 1e-9);   // never cached: sentinel
    pc.addPrice("NEVER1", 42.0);
    CHECK_NEAR(pc.getStale("NEVER1"), 42.0, 1e-9);
    pc.addPrice("NEVER1", 0.0);                      // a stored "no value" answer
    CHECK_NEAR(pc.getStale("NEVER1"), 0.0, 1e-9);
    pc.ageEntryForTest("NEVER1", 301);               // just past the TTL
    CHECK_NEAR(pc.checkCache("NEVER1"), -1.0, 1e-9); // fresh read now misses
    CHECK_NEAR(pc.getStale("NEVER1"), 0.0, 1e-9);    // but the stale value survives

    AssetValue av;
    // TTL-expired entry -> the stale (real) price, NOT the 2023-era
    // static baseline (the non-triviality guards keep the assertions
    // from passing against an identical value).
    StaticPrices table;
    CHECK(table.prices.at("LTC") != 55.5);
    av.loadCacheWithData({"LTC"}, {55.5});
    CHECK_NEAR(av.getPrice("LTC"), 55.5, 1e-12);     // fresh
    av.ageCacheEntryForTest("LTC", 301);
    CHECK_NEAR(av.getPrice("LTC"), 55.5, 1e-12);     // stale wins over the table
    CHECK(av.getPrice("LTC") != table.prices.at("LTC"));

    // A stored 0.0 (the endpoint said "no value") counts as the stale
    // entry and beats the static table: no invented baseline.
    CHECK(table.prices.at("BCH") > 0.0);
    av.loadCacheWithData({"BCH"}, {0.0});
    av.ageCacheEntryForTest("BCH", 301);
    CHECK_NEAR(av.getPrice("BCH"), 0.0, 1e-12);

    // Never cached: known symbol -> the static baseline; unknown -> 0.0.
    CHECK_NEAR(av.getPrice("XRP"), table.prices.at("XRP"), 1e-12);
    CHECK(av.getPrice("XRP") > 0.0);
    CHECK_NEAR(av.getPrice("ZZQUNKNOWN"), 0.0, 1e-12);   // not in the table

    // Fresh entry wins over the still-present aged one (regression):
    // replacing an aged entry restores the fresh layer immediately.
    av.loadCacheWithData({"DOGE"}, {1.0});
    av.ageCacheEntryForTest("DOGE", 301);
    CHECK_NEAR(av.getPrice("DOGE"), 1.0, 1e-12);
    CHECK(table.prices.at("DOGE") != 2.0);
    av.loadCacheWithData({"DOGE"}, {2.0});
    CHECK_NEAR(av.getPrice("DOGE"), 2.0, 1e-12);     // fresh replacement wins
}

void testParseBudgetWalletBuildAbort() {
    SECTION("wallet build honours the parse budget (clean abort, no throw)");
    // The parse-loop abort was covered; the wallet-BUILD re-check (the
    // "aborting wallet build" path) was not: an expiry between parse and
    // build must degrade to an empty, still-ready manager, not a throw.
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-02 12:34:56", "ETH", "2", "200", "crypto_purchase"),
    };
    ParseBudget::setMs(0);
    TransactionParser parser(data);
    parser.parseFromCsv(Mode::CDC);
    CHECK(parser.getTransactions().size() == 2);
    ParseBudget::setMs(-1);    // expires before the build
    auto tm = std::make_unique<TransactionManager>();
    tm->setTransactions(parser.getTransactions(), Mode::CDC);
    tm->processTransactions();                   // must not throw
    CHECK(ParseBudget::exceeded());
    bool allEmpty = true;
    for (const auto &ws: tm->getWallets())
        if (!ws.second.getTransactions().empty()) allEmpty = false;
    CHECK(allEmpty);                             // nothing attached to any wallet
    CHECK_NEAR(tm->getTotalMoneySpent(), 0.0, 1e-12);
    CHECK(tm->isReady());                        // pipeline completed, just with no data
    // The cut reports the AGGREGATION stop: every row was already parsed,
    // so the unprocessed count stays 0 (that is what separates this
    // wording from a parser cut).
    CHECK(ParseBudget::wasCut());
    CHECK(ParseBudget::unprocessedRows() == 0);
    // Same payload with a clean budget yields the full state (the abort
    // changed the outcome, not the data) - and the fresh parse unit
    // resets the result state again.
    ParseBudget::setMs(120000);
    auto tmOk = buildTmFromCdcLines(data);
    int attached = 0;
    for (const auto &ws: tmOk->getWallets())
        attached += static_cast<int>(ws.second.getTransactions().size());
    CHECK(attached == 2);
    CHECK(!ParseBudget::wasCut());
    CHECK(ParseBudget::unprocessedRows() == 0);
}

void testThreadLocalBudgetIsolation() {
    SECTION("parse budget is thread_local: an expired budget on one thread cannot starve another");
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-02 12:34:56", "ETH", "2", "200", "crypto_purchase"),
    };
    std::atomic<bool> otherAborted{false};
    std::thread other([&]() {
        // This thread's deadline is expired; if the budget were process-
        // global, the main thread's parse below would abort as well.
        ParseBudget::setMs(-1);
        TransactionParser p(data);
        p.parseFromCsv(Mode::CDC);
        otherAborted = p.getTransactions().empty();
    });
    ParseBudget::setMs(0);     // main thread: no budget
    TransactionParser mainParser(data);
    mainParser.parseFromCsv(Mode::CDC);
    CHECK(mainParser.getTransactions().size() == 2);
    other.join();
    CHECK(otherAborted.load());
    ParseBudget::setMs(0);     // leave the main thread clean
}

void testThreadStress() {
    SECTION("thread stress: parallel instances stay consistent, racing re-runs serialize");
    // The app runs every core op on the single "cpp-core" thread; this is
    // the further guarantee the core should keep: many independent managers
    // alive at once (per-manager state must not leak across instances)
    // and racing processTransactions() calls must serialize through the
    // manager mutex (no torn wallet-build writes, ASan-clean). Note
    // processTransactions() is single-use by design — re-runs append to the
    // ledgers again, so both sides run the SAME number of times.
    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
            cdcLine("2023-04-02 12:34:56", "ETH", "2", "50", "crypto_purchase"),
            cdcLine("2023-04-03 12:34:56", "BTC", "-0.5", "40", "crypto_withdraw"),
    };
    auto ref = buildTmFromCdcLines(data);        // reference state, one build
    const size_t refWallets = ref->getWallets().size();
    const double refSpent = ref->getTotalMoneySpent();

    std::atomic<int> inconsistent{0};
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&inconsistent, &data, refWallets, refSpent]() {
            for (int i = 0; i < 25; ++i) {
                auto m = buildTmFromCdcLines(data);
                if (m->getWallets().size() != refWallets
                    || std::abs(m->getTotalMoneySpent() - refSpent) > 1e-9)
                    inconsistent++;
            }
        });
    }
    for (auto &th: threads) th.join();
    CHECK(inconsistent.load() == 0);

    // Sequential reference: FOUR processTransactions() runs (the app of
    // re-runs — deterministic under correct serialization).
    auto seq = std::make_unique<TransactionManager>();
    TransactionParser seqParser(data);
    seqParser.parseFromCsv(Mode::CDC);
    seq->setTransactions(seqParser.getTransactions(), Mode::CDC);
    for (int i = 0; i < 4; ++i) seq->processTransactions();
    const double seqSpent = seq->getTotalMoneySpent();

    std::atomic<bool> threw{false};
    auto racing = std::make_unique<TransactionManager>();
    TransactionParser raceParser(data);
    raceParser.parseFromCsv(Mode::CDC);
    racing->setTransactions(raceParser.getTransactions(), Mode::CDC);
    std::vector<std::thread> racers;
    racers.reserve(4);
    for (int t = 0; t < 4; ++t) {
        racers.emplace_back([&racing, &threw]() {
            try {
                racing->processTransactions();
            } catch (...) {
                threw = true;
            }
        });
    }
    for (auto &th: racers) th.join();
    CHECK(!threw.load());
    CHECK_NEAR(racing->getTotalMoneySpent(), seqSpent, 1e-9);
}

void testDailySeriesFiatScope() {
    SECTION("daily series: every fiat cash wallet stays out of value / P/L, as on the asset card");
    std::vector<std::string> data{
            blockPitHeader(),
            bpLine("03.01.2024 10:00:00", "Kraken", "Trade", "EUR", "100", "BTC", "0.01"),
            bpLine("03.01.2024 11:00:00", "Kraken", "Trade", "USD", "50", "ETH", "0.02"),
    };
    auto tm = buildTmFromBlockPitLines(data);
    tm->calculateWalletBalances();   // the cash wallets join the currency list
    std::vector<double> prices;
    for (const auto &c: tm->getCurrencies()) prices.push_back(c == "USD" ? 0.9 : c == "EUR" ? 1.0 : 1000.0);
    tm->setPrices(prices);
    tm->calculateWalletBalances();
    CHECK(tm->getWallets().count("USD") == 1);
    double value = 0.0, pl = 0.0, spent = 0.0;
    for (const auto &line: tm->getDailySeries()) {
        const auto f = TextUtil::splitRaw(line, ';');
        if (f.size() != 3) continue;
        if (f[0] == "value") value = std::stod(f[2]);
        if (f[0] == "pl") pl = std::stod(f[2]);
        if (f[0] == "spent") spent += std::stod(f[2]);
    }
    CHECK_NEAR(value, tm->getTotalValueOfAssets(), 1e-6);
    CHECK_NEAR(spent, tm->getTotalMoneySpent(), 1e-6);
    CHECK_NEAR(pl, tm->getTotalValueOfAssets() - tm->getTotalMoneySpent(), 1e-6);
}
