// The plain-C app entry (nfcore.h): every verb against its library.h call,
// the framing, the error answers and the static price.
#include "test_util.h"

#include "../nfcore.h"

#include <bit>
#include <cstdint>

namespace {

const char RS = '\x1e';

std::string call(const char *verb, const std::string &payload = "") {
    char *raw = nfc_call(verb, payload.c_str());
    if (raw == nullptr) return "<null>";
    std::string out(raw);
    nfc_free(raw);
    return out;
}

std::string framed(const std::vector<std::string> &head, const std::vector<std::string> &items) {
    std::string out;
    for (const auto &field : head) out += field + RS;
    out += std::to_string(items.size());
    for (const auto &item : items) out += RS + item;
    return out;
}

// A list result decoded; a malformed one fails the check and reads as {"<bad>"}.
std::vector<std::string> decoded(const std::string &result) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t end = result.find(RS, start);
        parts.push_back(result.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    const bool shaped = parts.size() >= 2 && parts[0] == "L" &&
                        std::to_string(parts.size() - 2) == parts[1];
    CHECK(shaped);
    if (!shaped) return {"<bad>"};
    return {parts.begin() + 2, parts.end()};
}

double decimal(const std::string &result) { return std::strtod(result.c_str(), nullptr); }

std::string bits(double value) {
    char buffer[24];
    std::snprintf(buffer, sizeof buffer, "%016llx",
                  static_cast<unsigned long long>(std::bit_cast<std::uint64_t>(value)));
    return buffer;
}

//! The SET_PRICE payload: 16 hex digits per price, nothing between.
std::string joined(const std::vector<std::string> &prices) {
    std::string out;
    for (const auto &p : prices) out += p;
    return out;
}

} // namespace

void testNfcore() {
    DataHolder::getInstance().resetForTests();
    SECTION("nfcore: unknown verbs, no live core, stateless verbs");
    CHECK(call("NOPE") == "ERR;UNKNOWN_VERB");
    CHECK(call("") == "ERR;UNKNOWN_VERB");
    {
        char *raw = nfc_call(nullptr, nullptr);
        CHECK(raw != nullptr && std::string(raw) == "ERR;UNKNOWN_VERB");
        nfc_free(raw);
        nfc_free(nullptr);
    }
    CHECK(call("GET_FAILED_LINES") == "-1");
    CHECK(call("GET_DUP_SKIPS") == "0");
    CHECK(call("GET_TOTAL_SPENT").rfind("ERR;EXCEPTION;", 0) == 0);
    CHECK(call("GET_TX").rfind("ERR;EXCEPTION;", 0) == 0);
    CHECK(call("EXPORT_CSV") == "NULL");
    CHECK(call("COMPUTE_RETURNS") == std::string("S") + RS);
    CHECK(call("MAPPED_BUILTINS") == "L" + std::string(1, RS) + std::to_string(mappedBuiltins().size()) +
                                             [] {
                                                 std::string tail;
                                                 for (const auto &line : mappedBuiltins()) tail += RS + line;
                                                 return tail;
                                             }());
    CHECK(call("DETECT_MODE", framed({}, APPEND_FILE_A)) == std::to_string(detectMode(APPEND_FILE_A)));
    CHECK(call("DETECT_MODE", framed({}, {})) == std::to_string(detectMode({})));
    {
        const auto profiles = mappedBuiltins();
        CHECK(!profiles.empty());
        const std::vector<std::string> head(APPEND_FILE_A.begin(), APPEND_FILE_A.end());
        CHECK(decoded(call("PREVIEW_MAPPED", framed({profiles[0]}, head))) == previewMapped(head, profiles[0]));
        CHECK(decoded(call("PREVIEW_MAPPED", framed({"x"}, head))) == std::vector<std::string>{"BAD"});
        CHECK(call("PREVIEW_MAPPED", "x") == "ERR;BAD_PAYLOAD");
    }

    SECTION("nfcore: malformed payloads");
    const std::string log = "tests.log";
    const std::string cdc = std::to_string(static_cast<int>(Mode::CDC));
    CHECK(call("INIT_WITH_DATA", "") == "ERR;BAD_PAYLOAD");
    CHECK(call("INIT_WITH_DATA", framed({"x", "0", log}, APPEND_FILE_A)) == "ERR;BAD_PAYLOAD");
    CHECK(call("INIT_WITH_DATA", framed({cdc, "0", log}, APPEND_FILE_A) + RS + "extra") == "ERR;BAD_PAYLOAD");
    CHECK(call("INIT_WITH_DATA", cdc + RS + "0" + RS + log + RS + "3" + RS + "a") == "ERR;BAD_PAYLOAD");
    CHECK(call("SUB_DAILY_SPENT", "900") == "ERR;BAD_PAYLOAD");
    CHECK(call("GET_WALLET_VALUE", "1x") == "ERR;BAD_PAYLOAD");
    CHECK(call("SET_PRICE", "3ff800000000000") == "ERR;BAD_PAYLOAD");
    CHECK(call("INIT", "only-one-field") == "ERR;BAD_PAYLOAD");

    SECTION("nfcore: import, append and the read verbs match library.h");
    CHECK(call("INIT_WITH_DATA", framed({cdc, "0", log}, APPEND_FILE_A)) == "1");
    CHECK(call("APPEND_WITH_DATA", framed({cdc, "0", log}, APPEND_FILE_B)) == "1");
    CHECK(call("APPEND_WITH_DATA", framed({cdc, "0", log}, APPEND_FILE_A)) == "1");
    CHECK(call("GET_DUP_SKIPS") == std::to_string(getDuplicateSkips()));
    CHECK(getDuplicateSkips() == 2);
    CHECK(call("GET_FAILED_LINES") == std::to_string(getFailedLines()));
    CHECK(call("WAS_BUDGET_CUT") == "0");
    CHECK(call("GET_UNPROCESSED_ROWS") == "0");
    CHECK(call("GET_MODES") == "1");
    CHECK(decoded(call("GET_TX")) == getTransactionsAsStrings());
    CHECK(getTransactionsAsStrings().size() == 4);
    CHECK(decoded(call("GET_WALLETS")) == getWalletsAsStrings());
    // The figures themselves: both sides above come from the same function.
    std::map<std::string, WalletData> read;
    for (const auto &xml: decoded(call("GET_WALLETS"))) {
        WalletData w;
        WalletData::deserializeFromXml(xml, w);
        if (!w.isOutsideWallet) read[w.currencyType] = w;
    }
    std::set<int> ids;
    for (const auto &[currency, w]: read) {
        double amount = 0, spent = 0;
        for (const auto &xml: getTransactionsAsStrings()) {
            TransactionData t;
            t.deserializeFromXml(xml);
            if (t.currencyType != currency) continue;
            amount += static_cast<double>(t.amount);
            spent += static_cast<double>(t.nativeAmount);
        }
        CHECK(std::fabs(amount) > 1e-9);
        CHECK_NEAR(static_cast<double>(w.balance), amount, 1e-9);
        CHECK_NEAR(static_cast<double>(w.moneySpent), spent, 1e-9);
        CHECK(ids.insert(w.walletId).second);
    }
    CHECK(!read.empty());
    CHECK(decoded(call("GET_CARD_TX")) == getCardTransactionsAsStrings());
    CHECK(decoded(call("GET_CARD_WALLETS")) == getCardWalletsAsStrings());
    CHECK(decoded(call("GET_CURRENCIES")) == getCurrencies());
    CHECK(decoded(call("DAILY_SERIES")) == getDailySeries());
    CHECK(decoded(call("DAILY_WALLET_SERIES")) == getDailyWalletSeries());
    CHECK(decoded(call("UNCOSTED_LEGS")) == getUncostedLegs());
    CHECK(decoded(call("SUB_DAILY_SPENT", std::string("900") + RS + "0")) == getSubDailySpentSeries(900, 0));
    CHECK(decoded(call("SUB_DAILY_WALLET", std::string("21600") + RS + "0")) ==
          getSubDailyWalletSeries(21600, 0));
    CHECK(!getDailySeries().empty());
    CHECK(decoded(call("QUERY", "RECURRING")) == coreQuery("RECURRING"));
    CHECK(decoded(call("QUERY", "NO_SUCH_QUERY")).empty());
    CHECK(decoded(call("SHEET_SNAPSHOT")) == sheetSnapshot());
    CHECK(decoded(call("ALERT_CHECK")).empty());
    CHECK(call("GET_TOTAL_SPENT") != "" && decimal(call("GET_TOTAL_SPENT")) == getTotalMoneySpent());
    CHECK(decimal(call("GET_TOTAL_BONUS")) == getTotalBonus());
    CHECK(decimal(call("GET_TOTAL_SPENT_CARD")) == getTotalMoneySpentCard());
    CHECK(decimal(call("GET_WALLET_SPENT", "0")) == getMoneySpent(0));
    CHECK(decimal(call("GET_WALLET_BONUS", "0")) == getBonus(0));
    CHECK(decimal(call("GET_WALLET_VALUE", "0")) == getValueOfAssets(0));

    SECTION("nfcore: prices in as bits, exact doubles out");
    {
        const auto currencies = getCurrencies();
        CHECK(!currencies.empty());
        CHECK(bits(1.0) == "3ff0000000000000");
        CHECK(bits(-0.0) == "8000000000000000");
        std::vector<std::string> prices(currencies.size(), bits(0.0));
        for (size_t i = 0; i < currencies.size(); ++i) {
            if (currencies[i] == "BTC") prices[i] = bits(12345.678901234567);
            if (currencies[i] == "ETH") prices[i] = bits(1e-300);
        }
        CHECK(call("SET_PRICE", joined(prices)) == "OK");
        const double value = getTotalValueOfAssets();
        CHECK(decimal(call("GET_TOTAL_VALUE")) == value);
        CHECK_NEAR(value, 4 * 12345.678901234567, 1e-6);
        std::vector<std::string> special(currencies.size(), bits(std::nan("")));
        special[0] = bits(HUGE_VAL);
        if (special.size() > 1) special[1] = bits(-0.0);
        CHECK(call("SET_PRICE", joined(special)) == "OK");
        CHECK(call("SET_PRICE", "3ff800000000000g") == "ERR;BAD_PAYLOAD");
        CHECK(call("SET_PRICE", "+3ff80000000000 ") == "ERR;BAD_PAYLOAD");
        CHECK(call("SET_PRICE", joined(prices)) == "OK");
    }

    SECTION("nfcore: sheet text crosses intact, separators in results become spaces");
    {
        const std::string label = "CM;n1;Caf\xC3\xA9 \xF0\x9F\x9A\x97;GROCERIES";
        CHECK(call("SHEET_SET", label) == "1");
        const auto listed = decoded(call("SHEET_LIST", "CM"));
        CHECK(listed == sheetList("CM"));
        CHECK(listed.size() == 1 && listed[0].find("Caf\xC3\xA9 \xF0\x9F\x9A\x97") != std::string::npos);
        CHECK(call("SHEET_DELETE", "CMn1") == "1");
        CHECK(call("SHEET_DELETE", "CMn1") == "0");
        CHECK(call("SHEET_SET", "garbage") == "0");
        const std::string file = exportCsv();
        CHECK(!file.empty());
        CHECK(call("EXPORT_CSV") == std::string("S") + RS + file);
        CHECK(call("SHEET_CLEAR") == "OK");
        CHECK(sheetList("CM").empty());
    }

    SECTION("nfcore: save, clear, load and the restore setters");
    {
        const std::string dir = (std::filesystem::temp_directory_path() / "nf_tx_core_nfcore").string() + "/";
        std::filesystem::remove_all(dir);
        const auto tx = getTransactionsAsStrings();
        const auto wallets = getWalletsAsStrings();
        CHECK(call("SAVE", dir) == "1");
        CHECK(call("CLEAR_ALL") == "OK");
        CHECK(getTransactionsAsStrings().empty());
        CHECK(call("LOAD", dir) == "OK");
        CHECK(getTransactionsAsStrings().size() == tx.size());
        CHECK(call("CLEAR_ALL") == "OK");
        CHECK(call("SET_WALLET_DATA", framed({}, wallets)) == "OK");
        CHECK(call("SET_TX_DATA", framed({}, tx)) == "OK");
        CHECK(call("SET_CARD_WALLET_DATA", framed({}, {})) == "OK");
        CHECK(call("SET_CARD_TX_DATA", framed({}, {})) == "OK");
        CHECK(call("CALC_BALANCES") == "OK");
        CHECK(getTransactionsAsStrings().size() == tx.size());
        CHECK(call("INIT", log + RS + dir) == "1");
        std::filesystem::remove_all(dir);
    }

    SECTION("nfcore: a separator inside a core text becomes a space");
    {
        std::vector<std::string> file{CDC_HEADER, cdcLine("2023-06-01 10:00:00", "BTC", "1", "100", "crypto_purchase",
                                                          "Split\x1eShop")};
        CHECK(initWithData(file, static_cast<int>(Mode::CDC), log, 0));
        const auto raw = getTransactionsAsStrings();
        const auto tx = decoded(call("GET_TX"));
        CHECK(raw.size() == 1 && tx.size() == 1);
        CHECK(raw.size() == 1 && raw[0].find("Split\x1eShop") != std::string::npos);
        CHECK(tx.size() == 1 && tx[0].find("Split Shop") != std::string::npos);
    }

    SECTION("nfcore: the static price is the library table");
    CHECK(nfc_static_price("BTC") == getStaticPrice("BTC"));
    CHECK(nfc_static_price("BTC") > 0.0);
    CHECK(nfc_static_price("NO_SUCH_COIN") == 0.0);
    CHECK(nfc_static_price(nullptr) == 0.0);
    DataHolder::getInstance().resetForTests();
}
