// Core unit tests: string / CSV / parser basics, wallets, ids, persistence and save-format migrations.

#include "test_util.h"

void testSplitString() {
    SECTION("splitRaw");
    CHECK((TextUtil::splitRaw("a,b,c", ',') == std::vector<std::string>({"a", "b", "c"})));
    CHECK((TextUtil::splitRaw("a,b,", ',') == std::vector<std::string>({"a", "b", ""})));
    CHECK(splitCsvLine("", ',').empty());
    CHECK((TextUtil::splitRaw("x", ',') == std::vector<std::string>({"x"})));
    CHECK((TextUtil::splitRaw("a;b", ';') == std::vector<std::string>({"a", "b"})));
}

// Every reader of an unconverted row's native currency (FXNEEDS, the tax
// overview, the EUR conversion) takes it from the same notes rule.
void testLeadingNotesCurrency() {
    SECTION("leadingNotesCurrency: the code leading a row's notes");
    CHECK(leadingNotesCurrency("USD") == "USD");                       // CDC / Kraken / mapped
    CHECK(leadingNotesCurrency("EUR") == "EUR");
    CHECK(leadingNotesCurrency("USD | Source: Kraken") == "USD");      // BlockPit
    CHECK(leadingNotesCurrency("Source: Kraken").empty());             // a EUR BlockPit row
    CHECK(leadingNotesCurrency("EUR (USD -12.5)").empty());            // converted at import
    CHECK(leadingNotesCurrency("EUR (USD -12.5) | Source: Kraken").empty());
    CHECK(leadingNotesCurrency("DCA buy").empty());                    // a manual note
    CHECK(leadingNotesCurrency("ATM withdrawal").empty());             // a code-like first word
    CHECK(leadingNotesCurrency("usd").empty());
    CHECK(leadingNotesCurrency("USDC").empty());
    CHECK(leadingNotesCurrency("").empty());
}

// A quoted field may hold a line break: the physical lines rejoin into one
// record; a stray quote never swallows the rest of the file.
void testJoinQuotedRecords() {
    SECTION("joinQuotedRecords: multi-line quoted fields");
    {
        const std::vector<std::string> plain{"a;b;c", "d;e;f"};
        CHECK(joinQuotedRecords(plain, ';') == plain);

        const std::vector<std::string> split{"1;\"first part", "second part\";x", "2;y"};
        const auto joined = joinQuotedRecords(split, ';');
        CHECK(joined.size() == 2);
        CHECK(joined[0] == "1;\"first part\nsecond part\";x");
        CHECK(joined[1] == "2;y");
        // The joined record splits into the intended fields.
        const auto fields = splitCsvLine(joined[0], ';');
        CHECK(fields.size() == 3);
        CHECK(fields[1] == "first part\nsecond part");

        // CRLF lines: the '\r' of each joined physical line is dropped.
        const auto crlf = joinQuotedRecords({"1,\"a\r", "b\",c\r"}, ',');
        CHECK(crlf.size() == 1);
        CHECK(crlf[0] == "1,\"a\nb\",c");

        // A doubled quote inside the field does not close it.
        const auto escaped = joinQuotedRecords({"1;\"say \"\"hi", "there\"\"\";z"}, ';');
        CHECK(escaped.size() == 1);

        // A literal quote mid-field opens nothing.
        const std::vector<std::string> literal{"1;5\" pipe;x", "2;y"};
        CHECK(joinQuotedRecords(literal, ';') == literal);

        // A quote never closed within the bound: the lines stay as they were.
        std::vector<std::string> stray{"1;\"never closed"};
        for (int i = 0; i < 30; ++i) stray.push_back(std::to_string(i + 2) + ";row");
        CHECK(joinQuotedRecords(stray, ';', 20) == stray);

        // A stray quote followed by a row with a quoted field: the next row
        // starts like every record (a timestamp), so it is not swallowed.
        const std::vector<std::string> swallow{
                "Timestamp,Description,Amount",
                "2024-01-01 10:00:00,\"broken,1",
                "2024-01-02 10:00:00,\"good\",2",
                "2024-01-03 10:00:00,plain,3",
                "2024-01-04 10:00:00,\"two\nlines\",4",
        };
        const auto kept = joinQuotedRecords(swallow, ',');
        CHECK(kept.size() == 5);
        CHECK(kept.size() == 5 && kept[2] == "2024-01-02 10:00:00,\"good\",2");
        // A real multi-line field still joins when its continuation does not look like a record.
        const auto multi = joinQuotedRecords({"Timestamp,Description,Amount", "2024-01-01 10:00:00,\"first",
                                              "second\",1", "2024-01-02 10:00:00,x,2", "2024-01-03 10:00:00,y,3"},
                                             ',');
        CHECK(multi.size() == 4);
        CHECK(multi.size() == 4 && multi[1] == "2024-01-01 10:00:00,\"first\nsecond\",1");
    }
}

void testSplitCsvLine() {
    SECTION("splitCsvLine (RFC-4180)");
    CHECK((splitCsvLine("a,b,c", ',') == std::vector<std::string>({"a", "b", "c"})));
    // quoted field keeps the delimiter
    CHECK((splitCsvLine("a,\"b, c\",d", ',') == std::vector<std::string>({"a", "b, c", "d"})));
    // doubled quotes are an escaped quote
    CHECK((splitCsvLine("\"He said \"\"hi\"\"\",b", ',')
           == std::vector<std::string>({"He said \"hi\"", "b"})));
    // quote not at field start stays literal
    CHECK((splitCsvLine("ab\"cd,e", ',') == std::vector<std::string>({"ab\"cd", "e"})));
    // quoted field containing only delimiter
    CHECK((splitCsvLine("a,\"\",b", ',') == std::vector<std::string>({"a", "", "b"})));
    // trailing delimiter: no extra empty token
    CHECK((splitCsvLine("a,b,", ',') == std::vector<std::string>({"a", "b"})));
    // empty input
    CHECK(splitCsvLine("", ',').empty());
    // custom delimiter
    CHECK((splitCsvLine("a;\"b; c\"", ';') == std::vector<std::string>({"a", "b; c"})));
}

void testStringToCharArray() {
    SECTION("stringToCharArray (bounds)");
    char exact[4];
    stringToCharArray(exact, sizeof(exact), "abc");
    CHECK(std::string(exact) == "abc");

    char small[4];
    stringToCharArray(small, sizeof(small), "abcdef");
    CHECK(std::string(small) == "abc");          // truncated, NUL terminated
    CHECK('\0' == small[3]);

    char empty[3];
    stringToCharArray(empty, sizeof(empty), "");
    CHECK(std::string(empty) == "");

    // exact fit including NUL
    char fit[3];
    stringToCharArray(fit, sizeof(fit), "ab");
    CHECK(std::string(fit) == "ab");
}

void testTimestampConverter() {
    SECTION("TimestampConverter");
    const char *s = "2023-04-01 12:34:56";
    auto tm = TimestampConverter::stringToTm(s);
    CHECK(TimestampConverter::tmToString(tm) == std::string(s));
    // fractional seconds are tolerated (Kraken exports)
    auto tm2 = TimestampConverter::stringToTm("2023-06-19 13:34:05.4856");
    CHECK(TimestampConverter::tmToString(tm2) == "2023-06-19 13:34:05");
    checkThrows([] { (void) TimestampConverter::stringToTm("not a date"); });
    checkThrows([] { (void) TimestampConverter::stringToTm("2023-99-99 00:00:00"); });
}

void testParserHeaders() {
    SECTION("header detection (BOM / CRLF)");
    // plain header is removed
    {
        std::vector<std::string> data{CDC_HEADER, cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase")};
        auto tm = buildTmFromCdcLines(data);
        CHECK(tm->getTransactions().size() == 1);
    }
    // UTF-8 BOM before the header (Windows exports)
    {
        std::vector<std::string> data{BOM + std::string(CDC_HEADER),
                                      cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase")};
        auto tm = buildTmFromCdcLines(data);
        CHECK(tm->getTransactions().size() == 1);
    }
    // CRLF line endings: header and data lines carry a trailing \r
    {
        std::vector<std::string> data{std::string(CDC_HEADER) + "\r",
                                      cdcLine("2023-04-01 12:34:56", "ETH", "2", "50", "crypto_purchase") + "\r"};
        auto tm = buildTmFromCdcLines(data);
        CHECK(tm->getTransactions().size() == 1);
        CHECK(tm->getTransactions()[0].getTransactionTypeString() == "crypto_purchase");
    }
}

void testParserRobustness() {
    SECTION("malformed lines are skipped and counted");
    {
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
                "only,four,columns,here",                       // too short
                cdcLine("2023-04-01 12:34:56", "ETH", "abc", "50", "crypto_purchase"), // bad amount
                cdcLine("2023-04-02 00:00:00", "BTC", "2", "200", "crypto_purchase"),
        };
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::CDC);
        CHECK(parser.getTransactions().size() == 2);
        CHECK(parser.getFailedLines() == 2);
    }
    // quoted description containing a comma stays one field
    {
        const char *line =
                "2023-04-01 12:34:56,\"Buy, then sell\",BTC,1.0,,,USD,100.0,100.0,crypto_purchase,";
        auto tx = parseCdc(line);
        CHECK(tx.getTransactionData().description == "Buy, then sell");
        CHECK(tx.getCurrencyType() == "BTC");
    }
    // Default mode behaves like CDC
    {
        std::vector<std::string> data{CDC_HEADER,
                                      cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase")};
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::Default);
        CHECK(parser.getTransactions().size() == 1);
    }
    // empty data throws
    checkThrows([] {
        std::vector<std::string> empty;
        (void) TransactionParser(empty);
    });
}

void testParserModes() {
    SECTION("card + kraken parsing");
    // card: 11-column lines, needs at least 8
    {
        std::vector<std::string> data{
                CDC_HEADER,
                "2023-04-01 12:34:56,coffee,EUR,3.20,EUR -> EUR,3.20,USD,3.20,3.20,card_purchase,",
                "2023-04-02 09:00:00,groceries,EUR,50.00,EUR -> EUR,50.00,USD,50.00,50.00,card_purchase,",
        };
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::Card);
        CHECK(parser.getTransactions().size() == 2);
        CHECK(parser.getFailedLines() == 0);
        CHECK(parser.getTransactions()[0].getAmount() == 3.2L);
    }
    // kraken: quoted, comma inside ledgers
    {
        const char *line = R"raw("T67CDX-SB6EI-XIRITS","O3VT22","XXBTZEUR","2023-06-19 13:34:05.4856","buy","limit",24300.00000,49.99992,0.13000,0.00205761,0.00000,"initiated","LUBMNQ-ZAVX6-IGKZMJ,LWLY4J-OZSCV-P4RHND")raw";
        std::vector<std::string> data{
                R"raw("txid","ordertxid","pair","time","type","ordertype","price","cost","fee","vol","margin","misc","ledgers")raw",
                line};
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::Kraken);
        CHECK(parser.getTransactions().size() == 1);
        auto &tx = parser.getTransactions()[0];
        CHECK(tx.getCurrencyType() == "BTC");
        CHECK_NEAR(tx.getAmount(), 0.00205761, 1e-12);   // vol
        CHECK_NEAR(tx.getNativeAmount(), 49.99992 + 0.13, 1e-9);   // cost + fee
        // sell flips the sign
        const char *sellLine = R"raw("T0","O0","XXBTZEUR","2023-06-19 13:34:05","sell","limit",24300.0,49.99,0.13,0.002,0.0,"initiated","L1,L2")raw";
        BaseTransaction stx;
        stx.parseKraken(sellLine);
        CHECK(stx.getAmount() < 0);
    }
}

void testWalletSemantics() {
    SECTION("Wallet add/remove (regression: removal used to wipe the wallet)");
    Wallet wallet("BTC");
    auto t1 = parseCdc(cdcLine("2023-04-01 12:34:56", "BTC", "1.0", "100", "crypto_purchase"));
    auto t2 = parseCdc(cdcLine("2023-04-01 13:00:00", "BTC", "2.0", "200", "crypto_purchase"));
    auto t3 = parseCdc(cdcLine("2023-04-01 14:00:00", "BTC", "3.0", "300", "crypto_purchase"));
    wallet.addTransaction(t1);
    wallet.addTransaction(t2);
    wallet.addTransaction(t3);
    CHECK(wallet.getTransactions().size() == 3);
    CHECK_NEAR(wallet.getBalance(), 6.0, 1e-9);
    CHECK_NEAR(wallet.getMoneySpent(), 600.0, 1e-9);

    wallet.removeTransaction(t2);
    CHECK(wallet.getTransactions().size() == 2);          // exactly one removed
    CHECK_NEAR(wallet.getBalance(), 4.0, 1e-9);
    CHECK_NEAR(wallet.getMoneySpent(), 400.0, 1e-9);

    wallet.removeTransaction(t1);
    CHECK(wallet.getTransactions().size() == 1);
    CHECK_NEAR(wallet.getBalance(), 3.0, 1e-9);

    // A withdraw booked the negation: removing it undoes exactly that.
    Wallet out("BTC");
    out.setIsOutWallet(true);
    out.withdraw(t3);
    CHECK_NEAR(out.getBalance(), -3.0, 1e-9);
    out.removeTransaction(t3);
    CHECK_NEAR(out.getBalance(), 0.0, 1e-9);
    CHECK_NEAR(out.getMoneySpent(), 0.0, 1e-9);

    // A row whose EUR value changed (a rate that came later) moves the total and its ledger entry.
    Wallet updated("BTC");
    updated.addTransaction(t1);
    updated.addTransaction(t2);
    TransactionStruct rated = t2.getTransactionStruct();
    rated.nativeAmount = 50;
    BaseTransaction half;
    half.fromTransactionStruct(rated);
    updated.updateTransaction(half);
    CHECK_NEAR(updated.getMoneySpent(), 150.0, 1e-9);
    CHECK_NEAR(static_cast<double>(updated.getLedger().at(1).spent), 50.0, 1e-9);
    Wallet drawn("BTC");
    drawn.withdraw(t2);
    drawn.updateTransaction(half);
    CHECK_NEAR(drawn.getMoneySpent(), -50.0, 1e-9);
}

void testIdCounters() {
    SECTION("id counters are forward-only and never throw");
    int before = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(before + 100);        // raise: allowed
    CHECK(BaseTransaction::getTxIdCounter() == before + 100);
    int high = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(before);              // lower: must NOT reset
    CHECK(BaseTransaction::getTxIdCounter() == high);

    int walletBefore = Wallet::getWalletIdCounter();
    Wallet::setWalletIdCounter(walletBefore + 50);
    CHECK(Wallet::getWalletIdCounter() == walletBefore + 50);
    int walletHigh = Wallet::getWalletIdCounter();
    Wallet::setWalletIdCounter(0);
    CHECK(Wallet::getWalletIdCounter() == walletHigh);    // stays forward

    // and the next transaction picks up the raised counter
    auto tx = parseCdc(cdcLine("2023-04-01 12:34:56", "BTC", "1", "10", "crypto_purchase"));
    CHECK(tx.getTransactionId() >= high);
}

void testRestoredIdsMoveTheCounters() {
    SECTION("set*Data: restored wallet and row ids push the id counters past them");
    TransactionManager tm;
    const int walletHigh = Wallet::getWalletIdCounter() + 1000;
    const int txHigh = BaseTransaction::getTxIdCounter() + 1000;
    WalletData restored;
    WalletData::deserializeFromXml(walletDataXml(walletHigh, "BTC", 1.0), restored);
    tm.setWalletData({restored});
    WalletData restoredCard;
    WalletData::deserializeFromXml(walletDataXml(walletHigh + 5, "CRO", 2.0), restoredCard);
    tm.setCardWalletData({restoredCard});
    TransactionData row;
    row.deserializeFromXml(txDataXml(txHigh, "BTC", 1.0));
    tm.setTransactionData({row});
    TransactionData cardRow;
    cardRow.deserializeFromXml(txDataXml(txHigh + 7, "EUR", -2.0));
    tm.setCardTransactionData({cardRow});
    // A wallet or row created after the restore (a manual entry) must not
    // reuse an id the restored state already holds.
    CHECK(Wallet().getWalletId() > walletHigh + 5);
    auto tx = parseCdc(cdcLine("2023-04-01 12:34:56", "ETH", "1", "10", "crypto_purchase"));
    CHECK(tx.getTransactionId() > txHigh + 7);
}

void testRestoredRowTextsAreDecoded() {
    SECTION("set*Data: a restored row's XML escapes are decoded (the app's cloud restore)");
    // What the app writes for a restored row: the serializer's declaration,
    // & < > escaped, a character beyond the BMP as a numeric reference.
    const std::string appXml =
            "<?xml version='1.0' encoding='UTF-8' standalone='yes' ?><TransactionData>"
            "<transactionId>7</transactionId><description>H&amp;M &lt;Shop&gt; \"q\" 'a'</description>"
            "<walletId>1</walletId><fromWalletId>-1</fromWalletId><currencyType>EUR</currencyType>"
            "<toCurrencyType></toCurrencyType><amount>-12.5</amount><toAmount>0</toAmount>"
            "<nativeAmount>-12.5</nativeAmount><amountBonus>0</amountBonus><tTO>1</tTO>"
            "<tTS>Procter &amp; Gamble</tTS><transactionHash>card:x</transactionHash><outTx>false</outTx>"
            "<notes>x&#128512;y&#xE9;</notes><source>CDC</source><party>iban=AT1&amp;2</party>"
            "<transactionDate>2024-05-02 10:00:00</transactionDate></TransactionData>";
    TransactionData row;
    row.deserializeFromXml(appXml);
    CHECK(row.description == "H&M <Shop> \"q\" 'a'");
    CHECK(row.transactionTypeString == "Procter & Gamble");
    CHECK(row.notes == "x\xF0\x9F\x98\x80y\xC3\xA9");
    CHECK(row.party == "iban=AT1&2");
    CHECK(row.amount == -12.5L);

    // The core's own print (rapidxml escapes all five) reads back unchanged.
    TransactionData own;
    own.transactionId = 8;
    own.description = "A&B <x> \"y\" 'z'";
    own.notes = "&amp; literal";
    TransactionData back;
    back.deserializeFromXml(own.serializeToXml());
    CHECK(back.description == own.description);
    CHECK(back.notes == own.notes);

    // A bare '&' or an unknown name is text, not an error.
    TransactionData loose;
    loose.deserializeFromXml("<TransactionData><transactionId>9</transactionId><walletId>0</walletId>"
                             "<fromWalletId>0</fromWalletId><amount>0</amount><toAmount>0</toAmount>"
                             "<nativeAmount>0</nativeAmount><amountBonus>0</amountBonus><tTO>0</tTO>"
                             "<description>AT&T &nbsp; &#; &#x110000; 5 & 6</description></TransactionData>");
    CHECK(loose.description == "AT&T &nbsp; &#; &#x110000; 5 & 6");

    // A wallet's name (a card wallet is named after its merchant) decodes the same way.
    WalletData wallet;
    wallet.walletId = 3;
    wallet.currencyType = "McDonald's & \"Co\" <AT>";
    wallet.notes = "a&b";
    WalletData walletBack;
    WalletData::deserializeFromXml(wallet.serializeToXml(), walletBack);
    CHECK(walletBack.currencyType == wallet.currencyType);
    CHECK(walletBack.notes == wallet.notes);
    WalletData bare;
    WalletData::deserializeFromXml("<WalletData><walletId>4</walletId><currencyType>H&M</currencyType>"
                                   "<balance>0</balance><nativeBalance>0</nativeBalance><bonusBalance>0</bonusBalance>"
                                   "<moneySpent>0</moneySpent></WalletData>", bare);
    CHECK(bare.currencyType == "H&M");
}

void testManagerStates() {
    SECTION("TransactionManager state flags (regression: inverted card condition)");
    {
        // empty manager: no tx data, no card data
        TransactionManager tm;
        auto state = tm.getTransactionManagerState();
        CHECK(!state.hasTxData);
        CHECK(!state.hasCardTxData);
    }
    {
        // crypto-only data
        std::vector<std::string> data{
                CDC_HEADER,
                cdcLine("2023-04-01 12:34:56", "BTC", "1", "100", "crypto_purchase"),
                cdcLine("2023-04-02 12:34:56", "ETH", "1", "50", "crypto_purchase")};
        auto tm = buildTmFromCdcLines(data);
        auto state = tm->getTransactionManagerState();
        CHECK(state.hasTxData);
        CHECK(!state.hasCardTxData);
        const auto &currencies = tm->getCurrencies();
        CHECK(currencies.size() >= 2);
    }
    {
        // card-only data: card flags must be true, crypto flags false
        std::vector<std::string> data{
                CDC_HEADER,
                "2023-04-01 12:34:56,coffee,EUR,3.20,EUR -> EUR,3.20,USD,3.20,3.20,card_purchase,"};
        TransactionParser parser(data);
        parser.parseFromCsv(Mode::Card);
        TransactionManager tm;
        tm.setTransactions(parser.getTransactions(), Mode::Card);
        tm.processTransactions();
        auto state = tm.getTransactionManagerState();
        (void) state;
        CHECK(state.hasCardTxData);
        CHECK(!state.hasTxData);
        CHECK(state.cardTxTypes[0][0] != '\0');
    }
}

void testManagerRoundTrip() {
    SECTION("state round trip + saveData/loadData");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-04-01 12:34:56", "BTC", "1.5", "150", "crypto_purchase"),
            cdcLine("2023-04-02 12:34:56", "ETH", "2.0", "100", "crypto_purchase")};
    auto tm = buildTmFromCdcLines(data);
    double spentBefore = 0;
    for (const auto &wc: tm->getWallets()) spentBefore += wc.second.getMoneySpent();
    CHECK_NEAR(spentBefore, 250.0, 1e-9);

    // state round trip (the tx id counter is a process-global, forward-only
    // counter, so only the equality against the captured value is testable)
    {
        auto state = tm->getTransactionManagerState();
        CHECK(state.txIdCounter >= 2);
        CHECK(state.hasTxData);
        TransactionManager restored;
        restored.setTransactionManagerState(state);
        auto state2 = restored.getTransactionManagerState();
        CHECK(state2.txIdCounter == state.txIdCounter);
        CHECK(state2.hasTxData);
        CHECK(std::string(state2.currencies[0]) == std::string(state.currencies[0]));
    }

    // binary round trip via saveData/loadData
    tm->saveData(dir);
    CHECK(tm->checkSavedData(dir));
    CHECK(!TransactionManager().checkSavedData(dir + "definitely_missing/"));

    // Save into a nested directory that does not exist yet: the writer
    // must create it (Android never pre-creates the save directory).
    const std::string nested = dir + "nested/does/not/exist/";
    std::filesystem::remove_all(nested);
    CHECK(tm->saveData(nested));
    CHECK(tm->checkSavedData(nested));

    // A save whose last file cannot be staged writes nothing: the staged
    // files are removed and the previous save stays whole.
    {
        const std::string failing = dir + "failing/";
        std::filesystem::remove_all(failing);
        CHECK(tm->saveData(failing));
        const auto bytesOf = [](const std::string &path) {
            std::ifstream f(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(f), {});
        };
        const std::string walletsBefore = bytesOf(failing + "wallets");
        const std::string stateBefore = bytesOf(failing + "state");
        std::filesystem::create_directories(failing + "state.tmp/blocker");   // "state.tmp" cannot be opened as a file
        CHECK(!tm->saveData(failing));
        CHECK(!std::filesystem::exists(failing + "wallets.tmp"));
        CHECK(!std::filesystem::exists(failing + "cardWallets.tmp"));
        CHECK(bytesOf(failing + "wallets") == walletsBefore);
        CHECK(bytesOf(failing + "state") == stateBefore);
        std::filesystem::remove_all(failing + "state.tmp");
        CHECK(tm->checkSavedData(failing));
        std::filesystem::remove_all(failing);
    }

    TransactionManager loaded;
    loaded.loadData(dir);
    double spentLoaded = 0;
    for (const auto &wc: loaded.getWallets()) spentLoaded += wc.second.getMoneySpent();
    CHECK_NEAR(spentLoaded, spentBefore, 1e-9);
    CHECK(loaded.getWallets().size() == tm->getWallets().size());
    CHECK(loaded.getTransactions().size() == 2);
    const auto &loadedWallets = loaded.getWallets();
    CHECK(loadedWallets.count("BTC") == 1);
    CHECK_NEAR(loadedWallets.at("BTC").getBalance(), 1.5, 1e-9);

    // prices: setPrices + calculateWalletBalances values the assets
    {
        const auto &curs = tm->getCurrencies();
        std::vector<double> prices(curs.size(), 1.0);
        int btcWalletId = -1;
        for (size_t i = 0; i < curs.size(); i++) {
            if (curs[i] == "BTC") prices[i] = 100.0;
            if (curs[i] == "ETH") prices[i] = 50.0;
        }
        for (const auto &wc: tm->getWallets())
            if (wc.first == "BTC") btcWalletId = wc.second.getWalletId();
        tm->setPrices(prices);
        tm->calculateWalletBalances();
        CHECK_NEAR(tm->getValueOfAssets(btcWalletId), 1.5 * 100.0, 1e-6);
    }

    std::filesystem::remove_all(dir);
}

// The "careful when loading from DB" pin: a relaunched process starts the
// process-global id counter at 0, so only the counter persisted in the v3
// state blob keeps a restored core from re-issuing saved ids. This walks the
// exact load seam (import -> saveData -> fresh process -> loadData -> new
// import) and asserts the fresh import's ids continue strictly above the
// saved ones, monotonic and without duplicates.
// The guarded setter deliberately refuses backwards moves, so the emulation
// of the process start goes through the test-only reset.

void testTxIdCounterRoundTrip() {
    SECTION("txIdCounter round trip: no id reuse after state restore");
    const std::string dir = (std::filesystem::temp_directory_path() /
                             "nf_tx_core_txid_roundtrip").string() + "/";
    std::filesystem::remove_all(dir);

    std::vector<std::string> data{
            CDC_HEADER,
            cdcLine("2023-06-01 10:00:00", "BTC", "1.0", "10", "crypto_purchase"),
            cdcLine("2023-06-01 11:00:00", "BTC", "2.0", "20", "crypto_purchase"),
            cdcLine("2023-06-02 10:00:00", "ETH", "1.0", "10", "crypto_purchase"),
            cdcLine("2023-06-03 10:00:00", "BTC", "3.0", "30", "crypto_purchase"),
            cdcLine("2023-06-04 10:00:00", "ETH", "1.0", "10", "crypto_purchase")};
    auto tm = buildTmFromCdcLines(data);
    CHECK(tm->getTransactions().size() == 5);
    const int first = tm->getTransactions().front().getTransactionId();
    const int last = tm->getTransactions().back().getTransactionId();
    CHECK(last - first == 4);                           // contiguous within the batch
    CHECK(BaseTransaction::getTxIdCounter() == last + 1);  // counter sits past the batch
    CHECK(tm->saveData(dir));

    std::set<int> savedIds;
    for (const auto &tx: tm->getTransactions()) savedIds.insert(tx.getTransactionId());

    // Fresh process: the counter starts at 0 (see the comment above).
    BaseTransaction::resetTxIdCounterForTests();
    CHECK(BaseTransaction::getTxIdCounter() == 0);

    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(BaseTransaction::getTxIdCounter() == last + 1);   // restored by the blob, not 0
    CHECK(loaded.getTransactions().size() == 5);

    // A new import on top of the restored state: ids unique, monotonic, and
    // strictly above every saved id (no cross-import duplicates).
    std::vector<std::string> data2{
            CDC_HEADER,
            cdcLine("2023-06-05 10:00:00", "BTC", "1.0", "10", "crypto_purchase"),
            cdcLine("2023-06-06 10:00:00", "ETH", "2.0", "20", "crypto_purchase")};
    TransactionParser parser2(data2);
    parser2.parseFromCsv(Mode::CDC);
    auto fresh = parser2.getTransactions();
    CHECK(fresh.size() == 2);
    for (size_t i = 0; i < fresh.size(); ++i) {
        CHECK(fresh[i].getTransactionId() > last);
        CHECK(savedIds.count(fresh[i].getTransactionId()) == 0);
        if (i > 0) {
            CHECK(fresh[i].getTransactionId() > fresh[i - 1].getTransactionId());
        }
    }

    // A second fresh import in the same process must not collide either.
    std::vector<std::string> data3{
            CDC_HEADER,
            cdcLine("2023-06-07 10:00:00", "BTC", "1.0", "10", "crypto_purchase")};
    TransactionParser parser3(data3);
    parser3.parseFromCsv(Mode::CDC);
    auto second = parser3.getTransactions();
    CHECK(second.size() == 1);
    CHECK(second.front().getTransactionId() > fresh.back().getTransactionId());
    CHECK(savedIds.count(second.front().getTransactionId()) == 0);

    std::filesystem::remove_all(dir);
}

void testBinaryUtil() {
    SECTION("binary format (v5): portable layout, explicit little-endian");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests_bin").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // state round trip incl. strings longer than the legacy 100-char limit
    {
        TransactionManagerState st;
        st.hasTxData = true;
        st.hasCardTxData = true;
        st.isReadyFlag = true;
        st.txIdCounter = 424242;
        st.walletIdCounter = 7;
        st.currencies = {"BTC",
                         "ETH",
                         std::string(150, 'a') /* > legacy limit */};
        st.cardTxTypes = {"buy", "sell"};
        // The additive v5 section: the user-owned sheet text rides the
        // v5 state file and round-trips byte-exact.
        st.balanceSheetText = "L;id1;Home\u00a6loan;150000;3.575;2019-02-01;-;-";
        CHECK(BinaryUtil::writeStateFile(dir + "state", st));
        TransactionManagerState in;
        in.txIdCounter = -1;
        CHECK(BinaryUtil::readStateFile(dir + "state", in) == BinaryUtil::kVersionCurrent);
        CHECK(in.hasTxData && in.hasCardTxData && in.isReadyFlag);
        CHECK(in.txIdCounter == 424242);
        CHECK(in.walletIdCounter == 7);
        CHECK(in.currencies == st.currencies);
        CHECK(in.cardTxTypes == st.cardTxTypes);
        CHECK(in.balanceSheetText == st.balanceSheetText);
    }

    // explicit byte layout: CWCP, version 5, little-endian
    {
        TransactionManagerState st;
        st.txIdCounter = 3;
        CHECK(BinaryUtil::writeStateFile(dir + "st2", st));
        std::ifstream f(dir + "st2", std::ios::binary);
        char b[14] = {};
        f.read(b, sizeof b);
        CHECK(f.gcount() == static_cast<std::streamsize>(sizeof b));
        CHECK(std::memcmp(b, "CWCP", 4) == 0);
        CHECK(b[4] == BinaryUtil::kVersionCurrent);
        CHECK(static_cast<unsigned char>(b[5]) == 0);   // flags
        int32_t txCounter = 0, walletCounter = 0;
        std::memcpy(&txCounter, b + 6, 4);
        std::memcpy(&walletCounter, b + 10, 4);
        CHECK(txCounter == 3);                          // LE int
        CHECK(walletCounter == 0);
    }

    // empty store: header + zero count is a complete file
    {
        CHECK(BinaryUtil::writeWalletStore(dir + "empty", {}));
        CHECK(std::filesystem::file_size(dir + "empty") == 5 + 4);
        std::vector<WalletStruct> in;
        CHECK(BinaryUtil::readWalletStore(dir + "empty", in) == BinaryUtil::kVersionCurrent);
        CHECK(in.empty());
    }

    // garbage magic / missing file
    {
        std::ofstream f(dir + "garbage", std::ios::binary);
        f.write(std::string(64, 'X').c_str(), 64);
        f.close();
        std::vector<WalletStruct> in;
        CHECK(BinaryUtil::readWalletStore(dir + "garbage", in) == 0);
        CHECK(in.empty());
        CHECK(BinaryUtil::readWalletStore(dir + "no_such_file", in) == 0);
    }

    // corrupt counts are clamped by the remaining file bytes, never fatal
    {
        std::ofstream f(dir + "badcount", std::ios::binary);
        f.write("CWCP", 4);
        f.write("\x03", 1);
        f.write("\xff\xff\xff\xff", 4);   // count = 4 GiB, file has nothing
        f.close();
        std::vector<WalletStruct> in;
        // The crafted header says v3: the reader honours it (layout v3),
        // clamps the count to zero, and reports the file's version.
        CHECK(BinaryUtil::readWalletStore(dir + "badcount", in) == BinaryUtil::kVersionV3);
        CHECK(in.empty());

        std::ofstream g(dir + "badstring", std::ios::binary);
        g.write("CWCP", 4);
        g.write("\x03", 1);
        g.write("\x01", 1);                    // flags: hasTxData
        g.write("\x01\x00\x00\x00", 4);        // txIdCounter
        g.write("\x00\x00\x00\x00", 4);        // walletIdCounter
        g.write("\xff\xff\xff\x7f", 4);        // currency count = 2^31-1
        g.close();
        TransactionManagerState st;
        st.txIdCounter = -1;
        // Crafted v3 header: the reader honours the version byte.
        CHECK(BinaryUtil::readStateFile(dir + "badstring", st) == BinaryUtil::kVersionV3);
        CHECK(st.hasTxData);
        CHECK(st.txIdCounter == 1);
        CHECK(st.currencies.empty());
    }

    // a v2 header from a foreign ABI is rejected (long double mismatch)
    {
        std::ofstream f(dir + "wrong_abi", std::ios::binary);
        f.write("CWCP", 4);
        const int version = 2;
        f.write(reinterpret_cast<const char *>(&version), 4);
        const int wrongSize = static_cast<int>(sizeof(long double)) == 16 ? 8 : 16;
        f.write(reinterpret_cast<const char *>(&wrongSize), 4);
        f.close();
        TransactionManagerState st;
        st.txIdCounter = -1;
        CHECK(BinaryUtil::readStateFile(dir + "wrong_abi", st) == 0);
        CHECK(st.txIdCounter == -1);   // untouched
    }
    std::filesystem::remove_all(dir);
}

void testUnlimitedPersistence() {
    SECTION("v4 stores hold more wallets/transactions/chars than the legacy caps");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests_big").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    const size_t nWallets = 150;        // legacy cap: 100 wallets
    const size_t nTxsPerWallet = 1200;  // legacy cap: 1000 transactions per wallet
    const std::string longDescription(300, 'x');  // legacy cap: 100 chars
    const std::string longNotes(250, 'n');        // legacy cap: 100 / 255

    std::vector<WalletStruct> in;
    for (size_t i = 0; i < nWallets; i++) {
        WalletStruct w;
        w.walletId = static_cast<int>(i);
        w.currencyType = "CUR" + std::to_string(i % 17);
        w.balance = 1.25 * (i % 11);
        w.nativeBalance = 2.5;
        w.bonusBalance = 0.0;
        w.moneySpent = 0.5;
        w.isOutsideWallet = (i % 2 == 0);
        w.notes = (i == 0) ? longNotes : "note";
        for (size_t j = 0; j < nTxsPerWallet; j++) {
            TransactionStruct t;
            t.transactionId = static_cast<int>(i * nTxsPerWallet + j);
            t.walletId = static_cast<int>(i);
            t.fromWalletId = -1;
            t.description = (i == 0 && j == 0) ? longDescription : "d";
            t.transactionDate = TimestampConverter::stringToTm("2023-05-06 07:08:09");
            t.currencyType = "BTC";
            t.toCurrencyType = "USD";
            t.amount = 1.5;
            t.toAmount = 100.25;
            t.nativeAmount = 100.25;
            t.amountBonus = 0.0;
            t.transactionType = TransactionType::crypto_purchase;
            t.transactionTypeString = "crypto_purchase";
            t.transactionHash = "hash";
            t.isOutsideTransaction = false;
            t.notes = "";
            w.transactions.push_back(std::move(t));
        }
        in.push_back(std::move(w));
    }

    CHECK(BinaryUtil::writeWalletStore(dir + "big", in));

    std::vector<WalletStruct> out;
    CHECK(BinaryUtil::readWalletStore(dir + "big", out) == BinaryUtil::kVersionCurrent);
    CHECK(out.size() == nWallets);
    CHECK(out[0].transactions.size() == nTxsPerWallet);
    CHECK(out[149].walletId == 149);
    CHECK(out[148].isOutsideWallet);
    CHECK(out[149].isOutsideWallet == false);
    CHECK(out[1].isOutsideWallet == false);
    CHECK(out[0].notes == longNotes);
    CHECK(out[0].transactions[0].description == longDescription);
    CHECK(out[0].transactions[1199].transactionId == 1199);
    CHECK_NEAR(static_cast<double>(out[3].balance), 1.25 * 3, 1e-12);
    CHECK(out[0].transactions[0].transactionDate.tm_hour == 7);

    // compact: no per-wallet 1000-slot slab (the legacy writer needed
    // multiple gigabytes for this data), and a small store is small
    CHECK(std::filesystem::file_size(dir + "big") < 40u * 1024 * 1024);
    {
        std::vector<WalletStruct> one = in;
        one.resize(1);
        CHECK(BinaryUtil::writeWalletStore(dir + "small", one));
        CHECK(std::filesystem::file_size(dir + "small") < 300 * 1024);
    }

    // full TransactionManager pipeline with the legacy caps exceeded
    {
        std::vector<std::string> lines{CDC_HEADER};
        const int nLines = 1100;   // > 1000 transactions, > 100 currencies
        for (int i = 0; i < nLines; i++) {
            char cur[16];
            std::snprintf(cur, sizeof cur, "CUR%03d", i);
            lines.push_back(cdcLine("2023-01-01 00:00:00", cur, "2.0", "200", "crypto_purchase"));
        }
        TransactionParser parser(lines);
        parser.parseFromCsv(Mode::CDC);
        TransactionManager tm;
        tm.setTransactions(parser.getTransactions(), Mode::CDC);
        tm.processTransactions();
        CHECK(tm.getWallets().size() == static_cast<size_t>(nLines));
        CHECK(tm.getCurrencies().size() == static_cast<size_t>(nLines));
        tm.saveData(dir);

        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(loaded.getWallets().size() == static_cast<size_t>(nLines));
        CHECK(loaded.getCurrencies().size() == static_cast<size_t>(nLines));
        CHECK(loaded.getTransactions().size() == static_cast<size_t>(nLines));
    }
    std::filesystem::remove_all(dir);
}

void testLegacyV2Migration() {
    SECTION("legacy v2 files stay readable and are upgraded to v4 on save");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests_legacy").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // synthesize what the old writer produced: header + native u64 + raw structs
    {
        std::ofstream f(dir + "wallets", std::ios::binary | std::ios::trunc);
        f.write(BinaryUtil::kMagic, 4);
        const int version = 2;
        const int lds = static_cast<int>(sizeof(long double));
        f.write(reinterpret_cast<const char *>(&version), 4);
        f.write(reinterpret_cast<const char *>(&lds), 4);
        const uint64_t count = 2;
        f.write(reinterpret_cast<const char *>(&count), 8);

        BinaryUtil::V2::Wallet a{};
        a.walletId = 11;
        std::strcpy(a.currencyType, "BTC");
        a.numTransactions = 1;
        a.balance = 3.5L;
        std::strcpy(a.notes, "legacy");
        auto &t = a.transactions[0];
        t.transactionId = 5;
        t.walletId = 11;
        std::strcpy(t.description, "coffee");
        std::strcpy(t.dateTimeStr, "2023-04-01 12:34:56");
        std::strcpy(t.currencyType, "EUR");
        std::strcpy(t.toCurrencyType, "USD");
        t.amount = 3.2L;
        t.nativeAmount = 3.2L;
        t.transactionType = TransactionType::crypto_purchase;
        std::strcpy(t.transactionTypeString, "crypto_purchase");

        BinaryUtil::V2::Wallet b{};
        b.walletId = 12;
        std::strcpy(b.currencyType, "ETH");

        f.write(reinterpret_cast<const char *>(&a), sizeof a);
        f.write(reinterpret_cast<const char *>(&b), sizeof b);
    }
    {
        std::ofstream f(dir + "state", std::ios::binary | std::ios::trunc);
        f.write(BinaryUtil::kMagic, 4);
        const int version = 2;
        const int lds = static_cast<int>(sizeof(long double));
        f.write(reinterpret_cast<const char *>(&version), 4);
        f.write(reinterpret_cast<const char *>(&lds), 4);
        BinaryUtil::V2::State s{};
        s.hasTxData = true;
        s.txIdCounter = 100;
        s.walletIdCounter = 200;
        std::strcpy(s.currencies[0], "BTC");
        std::strcpy(s.currencies[1], "ETH");
        f.write(reinterpret_cast<const char *>(&s), sizeof s);
    }
    // cardWallets: empty v2 store
    {
        std::ofstream f(dir + "cardWallets", std::ios::binary | std::ios::trunc);
        f.write(BinaryUtil::kMagic, 4);
        const int version = 2;
        const int lds = static_cast<int>(sizeof(long double));
        f.write(reinterpret_cast<const char *>(&version), 4);
        f.write(reinterpret_cast<const char *>(&lds), 4);
        const uint64_t count = 0;
        f.write(reinterpret_cast<const char *>(&count), 8);
    }

    // direct reader checks
    std::vector<WalletStruct> in;
    CHECK(BinaryUtil::readWalletStore(dir + "wallets", in) == 2);
    CHECK(in.size() == 2);
    CHECK(in[0].walletId == 11);
    CHECK(in[0].currencyType == "BTC");
    CHECK(in[0].notes == "legacy");
    CHECK_NEAR(static_cast<double>(in[0].balance), 3.5, 1e-12);
    CHECK(in[0].transactions.size() == 1);
    CHECK(in[0].transactions[0].description == "coffee");
    CHECK(in[0].transactions[0].currencyType == "EUR");
    CHECK(in[0].transactions[0].transactionDate.tm_hour == 12);
    CHECK(in[1].currencyType == "ETH");

    // full pipeline: load the legacy dir, re-save -> v3, re-load -> identical
    TransactionManager tm;
    tm.loadData(dir);
    CHECK(tm.getTransactionManagerState().hasTxData);
    CHECK(tm.getWallets().size() == 2);
    CHECK(tm.getCurrencies().size() == 2);
    CHECK(tm.getTransactions().size() == 1);
    const double spent = tm.getWallets().at("BTC").getMoneySpent();

    tm.saveData(dir);

    // the files are now v5
    for (const char *name: {"wallets", "state", "cardWallets"}) {
        std::ifstream f(dir + name, std::ios::binary);
        char hb[5] = {};
        f.read(hb, 5);
        CHECK(std::memcmp(hb, "CWCP", 4) == 0);
        CHECK(hb[4] == BinaryUtil::kVersionCurrent);
    }

    TransactionManager loaded;
    loaded.loadData(dir);
    CHECK(loaded.getWallets().size() == 2);
    CHECK(loaded.getTransactions().size() == 1);
    CHECK_NEAR(static_cast<double>(loaded.getWallets().at("BTC").getMoneySpent()), spent, 1e-12);
    {
        Wallet btcWallet = loaded.getWallets().at("BTC");
        const auto txs = btcWallet.getTransactions();
        CHECK(!txs.empty() && txs[0].getTransactionData().description == "coffee");
    }

    std::filesystem::remove_all(dir);
}

// The v3 -> v4 format split (the review fix for the mid-record
// excludedFromTotals byte): files the PRE-Curve device builds wrote
// (version byte 3, transaction record with ONE flag byte) must still
// read - with excludedFromTotals defaulting to false - and a legacy
// store is re-saved in v4 on the next save. The legacy bytes are
// written by hand here: the byte-exact mirror of the CURRENT
// writeTransaction MINUS the excludedFromTotals byte is what pins the
// old layout (the truncation section pins the mid-record guard).
void testSaveFormatV3LegacyRead() {
    SECTION("legacy v3 store (one flag byte) reads, v3 flag defaults off, save upgrades to v4");
    const std::string dir =
            (std::filesystem::temp_directory_path() / "nf_tx_core_tests_v3legacy").string() + "/";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // Little-endian byte assembler for the legacy v3 files.
    auto bytes = std::vector<char>{};
    auto push_u8 = [&bytes](uint8_t v) { bytes.push_back(static_cast<char>(v)); };
    auto push_i32 = [&bytes](int32_t v) {
        const uint32_t u = static_cast<uint32_t>(v);
        for (int i = 0; i < 4; i++) bytes.push_back(static_cast<char>((u >> (8 * i)) & 0xFF));
    };
    auto push_f64 = [&bytes](double v) {
        uint64_t u = 0;
        std::memcpy(&u, &v, sizeof(u));
        for (int i = 0; i < 8; i++) bytes.push_back(static_cast<char>((u >> (8 * i)) & 0xFF));
    };
    auto push_str = [&bytes, &push_i32](const std::string &s) {
        push_i32(static_cast<int32_t>(s.size()));
        bytes.insert(bytes.end(), s.begin(), s.end());
    };
    auto header = [&bytes, &push_u8](uint8_t version) {
        bytes.insert(bytes.end(), BinaryUtil::kMagic, BinaryUtil::kMagic + 4);
        push_u8(version);
    };
    auto write_file = [&dir, &bytes](const std::string &name) {
        std::ofstream f(dir + name, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        bytes.clear();   // the next file assembles fresh
    };

    // wallets: ONE wallet (BTC) with ONE transaction in the LEGACY layout
    // (isOutsideTransaction byte only - no excludedFromTotals byte).
    {
        header(BinaryUtil::kVersionV3);
        push_i32(1);   // 1 wallet (list counts are u32)
        // wallet fixed fields
        push_i32(1);                    // walletId
        push_f64(100.0);                // balance
        push_f64(100.0);                // nativeBalance
        push_f64(0.0);                  // bonusBalance
        push_f64(50.0);                 // moneySpent
        push_u8(0);                     // flags (not outside)
        push_str("BTC");                // currencyType
        push_str("");                   // notes
        push_i32(1);                    // 1 transaction
        // transaction, legacy v3 layout
        push_i32(1);                    // transactionId
        push_i32(1);                    // walletId
        push_i32(0);                    // fromWalletId
        push_i32(0);                    // transactionTypeOrdinal
        // date 2026-03-01 09:30:00 (the file stores the ABSOLUTE year;
        // the reader restores tm_year = year - 1900)
        push_i32(2026);
        push_u8(3);                     // month (stored as tm_mon + 1)
        push_u8(1);                     // mday
        push_u8(9);                     // hour
        push_u8(30);                    // min
        push_u8(0);                     // sec
        push_f64(-50.0);                // amount
        push_f64(0.0);                  // toAmount
        push_f64(-50.0);                // nativeAmount
        push_f64(0.0);                  // amountBonus
        push_u8(0);                     // the ONE flag byte (isOutsideTransaction)
        push_str("Legacy Shop");        // description
        push_str("BTC");                // currencyType
        push_str("");                   // toCurrencyType
        push_str("Legacy Shop");        // transactionTypeString
        push_str("");                   // transactionHash
        push_str("");                   // notes
        write_file("wallets");
    }
    // cardWallets: empty store
    {
        header(BinaryUtil::kVersionV3);
        push_i32(0);
        write_file("cardWallets");
    }
    // state: hasTxData | isReadyFlag, counters, one currency, no card types
    {
        header(BinaryUtil::kVersionV3);
        push_u8(1 | 4);   // flags
        push_i32(2);      // txIdCounter
        push_i32(2);      // walletIdCounter
        push_i32(1);      // 1 currency
        push_str("BTC");
        push_i32(0);      // 0 card tx types
        write_file("state");
    }

    // Direct reader: the version byte is honoured, the record reads with
    // the ONE-flag-byte layout.
    {
        std::vector<WalletStruct> direct;
        CHECK(BinaryUtil::readWalletStore(dir + "wallets", direct) == BinaryUtil::kVersionV3);
        CHECK(direct.size() == 1);
        CHECK(direct[0].transactions.size() == 1);
        CHECK(direct[0].transactions[0].description == "Legacy Shop");
        CHECK(direct[0].transactions[0].excludedFromTotals == false);
    }

    // Full pipeline: load the legacy dir...
    TransactionManager tm;
    tm.loadData(dir);
    {
        const auto st = tm.getTransactionManagerState();
        CHECK(st.hasTxData);
        CHECK(!st.hasCardTxData);
        CHECK(st.isReadyFlag);
        CHECK(tm.getWallets().size() == 1);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("BTC").getBalance()), 100.0, 1e-12);
        CHECK_NEAR(static_cast<double>(tm.getWallets().at("BTC").getMoneySpent()), 50.0, 1e-12);
        const auto txs = tm.getTransactions();
        CHECK(txs.size() == 1);
        CHECK(!txs[0].isExcludedFromTotals());   // the missing v3 byte = false, never garbage
        CHECK(txs[0].getTransactionData().description == "Legacy Shop");
        const auto &d = txs[0].getTransactionData();
        CHECK(d.transactionDate.tm_year == 2026 - 1900);
        CHECK(d.transactionDate.tm_mon == 2);
        CHECK(d.transactionDate.tm_mday == 1);
    }

    // ...re-save -> CURRENT format (v5, incl. the sheet section) on every
    // file...
    CHECK(tm.saveData(dir));
    for (const char *name: {"wallets", "state", "cardWallets"}) {
        std::ifstream f(dir + name, std::ios::binary);
        char hb[5] = {};
        f.read(hb, 5);
        CHECK(std::memcmp(hb, "CWCP", 4) == 0);
        CHECK(hb[4] == BinaryUtil::kVersionCurrent);
    }

    // ...and the v4 round trip keeps the row (flag still false).
    {
        TransactionManager loaded;
        loaded.loadData(dir);
        CHECK(loaded.getWallets().size() == 1);
        const auto txs = loaded.getTransactions();
        CHECK(txs.size() == 1);
        CHECK(!txs[0].isExcludedFromTotals());
        CHECK_NEAR(static_cast<double>(loaded.getWallets().at("BTC").getBalance()), 100.0, 1e-12);
    }
    SECTION("a wallet store truncated mid-record reads as absent (the loader guard)");
    {
        // [dir] still holds the v4 store of the first section: cut the
        // wallet file mid-record (20 bytes from the end lands inside the
        // first transaction's string region) into a side-by-side dir.
        const std::string cut = dir + "cut/";
        std::filesystem::remove_all(cut);
        std::filesystem::create_directories(cut);
        std::ifstream in(dir + "wallets", std::ios::binary);
        std::istreambuf_iterator<char> inBegin(in), inEnd;
        const std::vector<char> all(inBegin, inEnd);
        const size_t keep = all.size() - 20;
        std::ofstream out(cut + "wallets", std::ios::binary | std::ios::trunc);
        out.write(all.data(), static_cast<std::streamsize>(keep));
        for (const char *name: {"state", "cardWallets"}) {
            std::filesystem::copy(dir + name, cut + name,
                                  std::filesystem::copy_options::overwrite_existing);
        }
        // The reader refuses the half-read store...
        std::vector<WalletStruct> out2;
        CHECK(BinaryUtil::readWalletStore(cut + "wallets", out2) == 0);
        CHECK(out2.empty());
        // ...and the loader treats an inconsistent store as absent.
        TransactionManager tm2;
        tm2.loadData(cut);
        const auto st = tm2.getTransactionManagerState();
        CHECK(!st.hasTxData);
        CHECK(tm2.getWallets().empty());
        CHECK(tm2.getTransactions().empty());
    }
    std::filesystem::remove_all(dir);
}

// The user-owned balance sheet (liabilities): the line serde (the single
// escape rule, upsert/delete, validation), the closed-form amortization
// math (hand-computed fixtures), the v5 storage (round trip, the v3/v4
// upgrade-on-save, clearAll preservation) and the load-bearing state
// semantics on the C surface (the init/restore sequence must not wipe
// the sheet).

void testCardWalletWordMatch() {
    SECTION("card wallets: a payment joins a wallet by its first word, never by a part of a word");
    std::vector<std::string> data{
            CDC_HEADER,
            "2024-04-01 12:00:00,EUR -> EUR,EUR,100.00,,,EUR,100.00,110.00,0,",
            "2024-04-02 12:00:00,SPARKASSE,EUR,-20.00,,,EUR,-20.00,-22.00,0,",
            "2024-04-03 12:00:00,SPAR DANKT 1,EUR,-5.00,,,EUR,-5.00,-5.50,0,",
            "2024-04-04 12:00:00,SPAR DANKT 2,EUR,-6.00,,,EUR,-6.00,-6.60,0,",
            "2024-04-05 12:00:00,EUR FX FEE,EUR,-1.00,,,EUR,-1.00,-1.10,0,",
    };
    TransactionParser parser(data);
    parser.parseFromCsv(Mode::Card);
    TransactionManager tm;
    tm.setTransactions(parser.getTransactions(), Mode::Card);
    tm.processTransactions();
    std::map<std::string, size_t> rowsByName;
    for (const auto &[key, wallet]: tm.getCardWallets())
        rowsByName[wallet.getCurrencyType()] += wallet.getTransactions().size();
    CHECK(rowsByName["EUR -> EUR"] == 1);   // the top-up wallet keeps its name and rows
    CHECK(rowsByName["SPARKASSE"] == 1);    // "SPAR" is not part of it
    CHECK(rowsByName["SPAR"] == 2);         // one word, one merchant
    size_t total = 0;
    for (const auto &[name, n]: rowsByName) total += n;
    CHECK(total == 5);
}
