cmake_minimum_required(VERSION 3.22.1)
project(NF_Tx_Core)

set(CMAKE_CXX_STANDARD 20)

# Our own sources build warning-clean; the third-party XML header is fenced
# off at its include site.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra)
endif()

# The static core library is also linked into the shared library
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(NF_TX_CORE_SOURCES
        Bank.cpp
        BalanceSheet.cpp
        BalanceSheetEval.cpp
        BalanceSheetLines.cpp
        BinaryStore.cpp
        DataHolder.cpp
        DataHolderQueries.cpp
        Depot.cpp
        E1kv.cpp
        ExportCsv.cpp
        FileLog.cpp
        Fire.cpp
        FlowAnalysis.cpp
        FlatexNote.cpp
        Income.cpp
        LookThrough.cpp
        MappedCsvParse.cpp
        MappedCsvProfile.cpp
        ParseBudget.cpp
        Price/AssetValue.cpp
        Price/Cache.cpp
        Price/PriceCache.cpp
        ReturnMetrics.cpp
        Spending.cpp
        SpendingCategorize.cpp
        SpendingRecurring.cpp
        Tax.cpp
        TaxEvents.cpp
        TaxLots.cpp
        TaxKinds.cpp
        SheetSerde.cpp
        TradeRepublic.cpp
        Transaction/BaseTransaction.cpp
        Transaction/ParseBitpanda.cpp
        Transaction/ParseBlockPit.cpp
        Transaction/ParseCDC.cpp
        Transaction/ParseCurve.cpp
        Transaction/ParseKraken.cpp
        TransactionManager.cpp
        TransactionManagerAppend.cpp
        TransactionManagerBrokers.cpp
        TransactionManagerMapped.cpp
        TransactionManagerLedger.cpp
        TransactionManagerRestore.cpp
        TransactionManagerSeries.cpp
        TransactionManagerState.cpp
        TransactionParser.cpp
        Util/Util.cpp
        Util/CharUtil.cpp
        Util/Date.cpp
        Util/Text.cpp
        Wallet/Wallet.cpp)

# Internal static library (linked by the shared lib and the unit tests)
add_library(NF_Tx_Core_core STATIC ${NF_TX_CORE_SOURCES})

# Shared library with the C/JNI API (used by the tester and the Android app)
add_library(NF_Tx_Core SHARED library.cpp nfcore.cpp)
target_link_libraries(NF_Tx_Core PRIVATE NF_Tx_Core_core)

option(NF_TX_CORE_BUILD_TESTS "Build the unit tests" ON)
if(NF_TX_CORE_BUILD_TESTS)
    enable_testing()
    # library.cpp is compiled in (not linked against the shared lib: the
    # static core it contains would duplicate its globals, an ASan ODR
    # violation). The dlsym-surface sanity test references its plain C
    # names: a C++-linkage (mangled) regression in those definitions fails
    # this target's link, the way the tester's plain-name dlsym would fail
    # at runtime. The JNI section stays out via its __ANDROID__ guard.
    add_executable(NF_Tx_Core_Tests
            Tests/tests.cpp
            Tests/test_basics.cpp
            Tests/test_balance_sheet.cpp
            Tests/test_series.cpp
            Tests/test_import.cpp
            Tests/test_spending.cpp
            Tests/test_state.cpp
            Tests/test_mapped.cpp
            Tests/test_e1kv.cpp
            Tests/test_income.cpp
            Tests/test_lookthrough.cpp
            Tests/test_flatex.cpp
            Tests/test_depots.cpp
            Tests/test_flow.cpp
            Tests/test_nfcore.cpp
            Tests/test_safety.cpp
            Tests/test_import_rules.cpp
            Tests/test_tax_rules.cpp
            Tests/test_tax_law.cpp
            library.cpp
            nfcore.cpp)
    target_link_libraries(NF_Tx_Core_Tests PRIVATE NF_Tx_Core_core)
    target_compile_definitions(NF_Tx_Core_Tests PRIVATE
        NF_TX_CORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")
    add_test(NAME unit_tests COMMAND NF_Tx_Core_Tests)

    # Regenerates Tests/fixtures/blockpit_10k.csv (deterministic - the
    # committed bytes are reproducible from this tool alone).
    add_executable(NF_Tx_Core_GenBlockPit10K Tests/gen_blockpit_10k.cpp)

    # 10k-row parse budget/perf check (separate ctest: the timing cap and
    # the ground-truth wallet totals are asserted here, in their own
    # process, so the unit suite run stays fast on every CI build).
    add_executable(NF_Tx_Core_BigFixture Tests/big_fixture_check.cpp)
    target_link_libraries(NF_Tx_Core_BigFixture PRIVATE NF_Tx_Core_core)
    target_compile_definitions(NF_Tx_Core_BigFixture PRIVATE
        NF_TX_CORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")
    add_test(NAME big_fixture_10k COMMAND NF_Tx_Core_BigFixture)
    set_tests_properties(big_fixture_10k PROPERTIES
        PASS_REGULAR_EXPRESSION "big_fixture_10k: [0-9]+ checks, 0 failures")

    # Text dump of the whole query surface over the fixtures (manual use:
    # Tests/golden.sh diffs two commits' dumps; no ctest entry - some views
    # follow the wall clock). library.cpp is compiled in, as for the tests.
    add_executable(NF_Tx_Core_GoldenDump Tests/golden_dump.cpp library.cpp)
    target_link_libraries(NF_Tx_Core_GoldenDump PRIVATE NF_Tx_Core_core)
    target_compile_definitions(NF_Tx_Core_GoldenDump PRIVATE
        NF_TX_CORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")

    # Local, seedable mutation fuzz loop (manual use: run in a sanitizer
    # build; deliberately not a ctest entry - no CI surface).
    add_executable(NF_Tx_Core_Fuzz Tests/fuzz.cpp)
    target_link_libraries(NF_Tx_Core_Fuzz PRIVATE NF_Tx_Core_core)
    target_compile_definitions(NF_Tx_Core_Fuzz PRIVATE
        NF_TX_CORE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Tests/fixtures")
endif()
