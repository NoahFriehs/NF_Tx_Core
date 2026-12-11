// Unit tests for the Nf_Tx_Core C++ core.
//
// Build with: cmake -B build -DNF_TX_CORE_BUILD_TESTS=ON
//             cmake --build build
// Run with:   ./build/NF_Tx_Core_Tests   (or ctest --test-dir build)
//
// Build with -fsanitize=address,undefined to also catch memory errors
// (the ASan CI job does this).

#include "test_util.h"

int g_checks = 0;
int g_failures = 0;

// The areas (Tests/test_*.cpp). main() runs them in a fixed order: several
// tests share the process DataHolder and rely on the state the earlier ones leave.
void testSplitString();
void testLeadingNotesCurrency();
void testRowSource();
void testSplitCsvLine();
void testJoinQuotedRecords();
void testStringToCharArray();
void testTimestampConverter();
void testBlockPitTimestampParsing();
void testParserHeaders();
void testParserRobustness();
void testParserModes();
void testWalletSemantics();
void testIdCounters();
void testManagerStates();
void testReferencedQuietWalletKept();
void testBlockPitParser();
void testBlockPitManager();
void testBlockPitStockSplit();
void testBlockPitTokenMigration();
void testBlockPitManualTrades();
void testTaxMoves();
void testCdcWalletSignRegression();
void testManagerRoundTrip();
void testTxIdCounterRoundTrip();
void testBinaryUtil();
void testUnlimitedPersistence();
void testLegacyV2Migration();
void testSaveFormatV3LegacyRead();
void testBalanceSheet();
void testDataHolderInstances();
void testNetWorthSnapshot();
void testRetiredStockLines();
void testDeemedLines();
void testTaxPriceLines();
void testPriceCache();
void testPriceHierarchyReorder();
void testXmlSerialization();
void testFileLogLevels();
void testMoneySpentSeries();
void testDailySeries();
void testSubDailySeries();
void testSubDailyOpeningLine();
void testDailyWalletSeries();
void testDailyWalletSeriesEdges();
void testUncostedLegs();
void testDailyWalletSeriesEurScope();
void testSubDailyWalletSeriesEurScope();
void testParseBudget();
void testXmlRoundTrip();
void testAssetValue();
void testParseBudgetWalletBuildAbort();
void testThreadLocalBudgetIsolation();
void testThreadStress();
void testCdcCryptoFixture();
void testCdcUnbookedKinds();
void testCardFixture();
void testCurveCard();
void testKrakenFixture();
void testBlockPitForeignFiat();
void testKrakenCashReinvested();
void testKrakenCashIsKrakensOwn();
void testBlockPitNextToExchange();
void testKrakenLedgerFixture();
void testOnchainProfile();
void testBlockPitFixture();
void testImportStateSemantics();
void testRestoredStateSurvivesLoad();
void testMultiFileAppend();
void testInitWithoutRowsAndSaveStaging();
void testCsvExport();
void testDlsymSurfaceLinkage();
void testAlerts();
void testReturnMetrics();
void testUtf16Boundary();
void testDetectMode();
void testManualEntry();
void testLoadKeepsEachRowOnce();
void testSpending();
void testWatchlist();
void testWrapUpCrypto();
void testCurveTwelveColumns();
void testLedgerRebuildOnLoad();
void testOpenPositions();
void testCdcSellBalances();
void testOwnExportRestore();
void testStateV6();
void testNativeFx();
void testTaxOverview();
void testTaxSecurities();
void testTradeRepublicStatement();
void testTradeRepublicExport();
void testFlatexNotes();
void testFire();
void testMappedCsv();
void testE1kv();
void testIncome();
void testLookThrough();

int main() {
    FileLog::init("tests.log", true, FileLog::LOG_ERROR);   // quiet: only errors go to file

    testSplitString();
    testLeadingNotesCurrency();
    testRowSource();
    testSplitCsvLine();
    testJoinQuotedRecords();
    testStringToCharArray();
    testTimestampConverter();
    testBlockPitTimestampParsing();
    testParserHeaders();
    testParserRobustness();
    testParserModes();
    testWalletSemantics();
    testIdCounters();
    testManagerStates();
    testReferencedQuietWalletKept();
    testBlockPitParser();
    testBlockPitManager();
    testBlockPitStockSplit();
    testBlockPitTokenMigration();
    testBlockPitManualTrades();
    testTaxMoves();
    testCdcWalletSignRegression();
    testManagerRoundTrip();
    testTxIdCounterRoundTrip();
    testBinaryUtil();
    testUnlimitedPersistence();
    testLegacyV2Migration();
    testSaveFormatV3LegacyRead();
    testBalanceSheet();
    testDataHolderInstances();
    testNetWorthSnapshot();
    testRetiredStockLines();
    testDeemedLines();
    testTaxPriceLines();
    testPriceCache();
    testPriceHierarchyReorder();
    testXmlSerialization();
    testFileLogLevels();
    testMoneySpentSeries();
    testDailySeries();
    testSubDailySeries();
    testSubDailyOpeningLine();
    testDailyWalletSeries();
    testDailyWalletSeriesEdges();
    testUncostedLegs();
    testDailyWalletSeriesEurScope();
    testSubDailyWalletSeriesEurScope();
    testParseBudget();
    testXmlRoundTrip();
    testAssetValue();
    testParseBudgetWalletBuildAbort();
    testThreadLocalBudgetIsolation();
    testThreadStress();
    testCdcCryptoFixture();
    testCdcUnbookedKinds();
    testCardFixture();
    testCurveCard();
    testKrakenFixture();
    testBlockPitForeignFiat();
    testKrakenCashReinvested();
    testKrakenCashIsKrakensOwn();
    testBlockPitNextToExchange();
    testKrakenLedgerFixture();
    testOnchainProfile();
    testBlockPitFixture();
    testImportStateSemantics();
    testRestoredStateSurvivesLoad();
    testMultiFileAppend();
    testInitWithoutRowsAndSaveStaging();
    testCsvExport();
    testDlsymSurfaceLinkage();
    testAlerts();
    testReturnMetrics();
    testUtf16Boundary();
    testDetectMode();
    testManualEntry();
    testLoadKeepsEachRowOnce();
    testSpending();
    testWatchlist();
    testWrapUpCrypto();
    testCurveTwelveColumns();
    testLedgerRebuildOnLoad();
    testOpenPositions();
    testCdcSellBalances();
    testOwnExportRestore();
    testStateV6();
    testNativeFx();
    testTaxOverview();
    testTaxSecurities();
    testTradeRepublicStatement();
    testTradeRepublicExport();
    testFlatexNotes();
    testFire();
    testMappedCsv();
    testE1kv();
    testIncome();
    testLookThrough();

    std::printf("\n%d checks, %d failure%s\n", g_checks, g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
