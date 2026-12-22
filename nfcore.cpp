#include "nfcore.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "FileLog.h"
#include "library.h"

namespace {

constexpr char RS = '\x1e';

struct BadPayload {};

// ------------------------------------------------------------- reading --

std::vector<std::string_view> fields(std::string_view payload) {
    std::vector<std::string_view> out;
    size_t start = 0;
    while (true) {
        const size_t end = payload.find(RS, start);
        if (end == std::string_view::npos) {
            out.push_back(payload.substr(start));
            return out;
        }
        out.push_back(payload.substr(start, end - start));
        start = end + 1;
    }
}

template <typename T>
T integer(std::string_view text, int base = 10) {
    T value{};
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value, base);
    if (ec != std::errc() || end != text.data() + text.size()) throw BadPayload{};
    return value;
}

// Doubles as their IEEE-754 bits, 16 hex digits each and nothing between:
// exact for every value, no locale, no decimal parse
// (std::from_chars(double) is missing in the NDK).
std::vector<double> doubles(std::string_view text) {
    constexpr size_t kDigits = 16;
    if (text.size() % kDigits != 0) throw BadPayload{};
    std::vector<double> out;
    out.reserve(text.size() / kDigits);
    for (size_t at = 0; at < text.size(); at += kDigits)
        out.push_back(std::bit_cast<double>(integer<std::uint64_t>(text.substr(at, kDigits), 16)));
    return out;
}

// "<count>" RS element... starting at field [at]; the count must match.
std::vector<std::string> list(const std::vector<std::string_view> &parts, size_t at) {
    if (at >= parts.size()) throw BadPayload{};
    const auto count = integer<size_t>(parts[at]);
    if (parts.size() - at - 1 != count) throw BadPayload{};
    std::vector<std::string> out;
    out.reserve(count);
    for (size_t i = at + 1; i < parts.size(); ++i) out.emplace_back(parts[i]);
    return out;
}

std::vector<std::string_view> exactly(std::string_view payload, size_t count) {
    auto parts = fields(payload);
    if (parts.size() != count) throw BadPayload{};
    return parts;
}

// ------------------------------------------------------------- writing --

void appendClean(std::string &out, std::string_view text) {
    for (char c : text) out.push_back(c == '\0' || c == RS ? ' ' : c);
}

std::string ok() { return "OK"; }

std::string flag(bool value) { return value ? "1" : "0"; }

template <typename T>
std::string number(T value) { return std::to_string(value); }

// %.17g round-trips every double; std::to_chars(double) needs iOS 16.3.
std::string number(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value > 0 ? "Infinity" : "-Infinity";
    char buffer[32];
    const int length = std::snprintf(buffer, sizeof buffer, "%.17g", value);
    std::string out(buffer, length > 0 ? static_cast<size_t>(length) : 0);
    for (char &c : out) {
        if (c == ',') c = '.';
    }
    return out;
}

std::string lines(const std::vector<std::string> &values) {
    size_t size = 16;
    for (const auto &value : values) size += value.size() + 1;
    std::string out;
    out.reserve(size);
    out += 'L';
    out += RS;
    out += std::to_string(values.size());
    for (const auto &value : values) {
        out += RS;
        appendClean(out, value);
    }
    return out;
}

std::string text(const std::string &value) {
    std::string out;
    out.reserve(value.size() + 2);
    out += 'S';
    out += RS;
    for (char c : value) out.push_back(c == '\0' ? ' ' : c);
    return out;
}

// --------------------------------------------------------------- verbs --

using Verb = std::string (*)(std::string_view);

const std::unordered_map<std::string_view, Verb> &verbs() {
    static const std::unordered_map<std::string_view, Verb> table{
            {"INIT", [](std::string_view p) {
                 const auto f = exactly(p, 2);
                 return flag(init(std::string(f[0]), std::string(f[1])));
             }},
            {"DETECT_MODE", [](std::string_view p) { return number(detectMode(list(fields(p), 0))); }},
            {"GET_FAILED_LINES", [](std::string_view) { return number(getFailedLines()); }},
            {"WAS_BUDGET_CUT", [](std::string_view) { return flag(lastParseBudgetCut() != 0); }},
            {"GET_UNPROCESSED_ROWS", [](std::string_view) { return number(lastParseUnprocessedRows()); }},
            {"INIT_WITH_DATA", [](std::string_view p) {
                 const auto f = fields(p);
                 if (f.size() < 4) throw BadPayload{};
                 return flag(initWithData(list(f, 3), integer<int>(f[0]), std::string(f[2]),
                                          integer<long long>(f[1])));
             }},
            {"APPEND_WITH_DATA", [](std::string_view p) {
                 const auto f = fields(p);
                 if (f.size() < 4) throw BadPayload{};
                 return flag(appendWithData(list(f, 3), integer<int>(f[0]), std::string(f[2]),
                                            integer<long long>(f[1])));
             }},
            {"GET_DUP_SKIPS", [](std::string_view) { return number(getDuplicateSkips()); }},
            {"SAVE", [](std::string_view p) { return flag(save(std::string(p))); }},
            {"LOAD", [](std::string_view p) {
                 loadData(std::string(p));
                 return ok();
             }},
            {"GET_MODES", [](std::string_view) { return number(getActiveModes()); }},
            {"SET_WALLET_DATA", [](std::string_view p) {
                 setWalletData(list(fields(p), 0));
                 return ok();
             }},
            {"SET_TX_DATA", [](std::string_view p) {
                 setTransactionData(list(fields(p), 0));
                 return ok();
             }},
            {"SET_CARD_WALLET_DATA", [](std::string_view p) {
                 setCardWalletData(list(fields(p), 0));
                 return ok();
             }},
            {"SET_CARD_TX_DATA", [](std::string_view p) {
                 setCardTransactionData(list(fields(p), 0));
                 return ok();
             }},
            {"CLEAR_ALL", [](std::string_view) {
                 clearAll();
                 return ok();
             }},
            {"CALC_BALANCES", [](std::string_view) {
                 calculateBalances();
                 return ok();
             }},
            {"GET_CURRENCIES", [](std::string_view) { return lines(getCurrencies()); }},
            {"SET_PRICE", [](std::string_view p) {
                 setPrice(doubles(p));
                 return ok();
             }},
            {"GET_TOTAL_SPENT", [](std::string_view) { return number(getTotalMoneySpent()); }},
            {"GET_TOTAL_VALUE", [](std::string_view) { return number(getTotalValueOfAssets()); }},
            {"GET_TOTAL_BONUS", [](std::string_view) { return number(getTotalBonus()); }},
            {"GET_TOTAL_SPENT_CARD", [](std::string_view) { return number(getTotalMoneySpentCard()); }},
            {"GET_TX", [](std::string_view) { return lines(getTransactionsAsStrings()); }},
            {"GET_WALLETS", [](std::string_view) { return lines(getWalletsAsStrings()); }},
            {"GET_CARD_TX", [](std::string_view) { return lines(getCardTransactionsAsStrings()); }},
            {"GET_CARD_WALLETS", [](std::string_view) { return lines(getCardWalletsAsStrings()); }},
            {"GET_WALLET_VALUE", [](std::string_view p) { return number(getValueOfAssets(integer<int>(p))); }},
            {"GET_WALLET_BONUS", [](std::string_view p) { return number(getBonus(integer<int>(p))); }},
            {"GET_WALLET_SPENT", [](std::string_view p) { return number(getMoneySpent(integer<int>(p))); }},
            {"DAILY_SERIES", [](std::string_view) { return lines(getDailySeries()); }},
            {"DAILY_WALLET_SERIES", [](std::string_view) { return lines(getDailyWalletSeries()); }},
            {"UNCOSTED_LEGS", [](std::string_view) { return lines(getUncostedLegs()); }},
            {"SUB_DAILY_SPENT", [](std::string_view p) {
                 const auto f = exactly(p, 2);
                 return lines(getSubDailySpentSeries(integer<int>(f[0]), integer<long long>(f[1])));
             }},
            {"SUB_DAILY_WALLET", [](std::string_view p) {
                 const auto f = exactly(p, 2);
                 return lines(getSubDailyWalletSeries(integer<int>(f[0]), integer<long long>(f[1])));
             }},
            {"QUERY", [](std::string_view p) { return lines(coreQuery(std::string(p))); }},
            {"SHEET_SET", [](std::string_view p) { return flag(sheetSet(std::string(p))); }},
            {"SHEET_DELETE", [](std::string_view p) { return flag(sheetDelete(std::string(p))); }},
            {"SHEET_CLEAR", [](std::string_view) {
                 sheetClear();
                 return ok();
             }},
            {"SHEET_LIST", [](std::string_view p) { return lines(sheetList(std::string(p))); }},
            {"SHEET_SNAPSHOT", [](std::string_view) { return lines(sheetSnapshot()); }},
            // An empty file is the core's "no live core" answer.
            {"EXPORT_CSV", [](std::string_view) {
                 const std::string file = exportCsv();
                 return file.empty() ? std::string("NULL") : text(file);
             }},
            {"ALERT_CHECK", [](std::string_view) { return lines(alertCheck()); }},
            // An empty result stays text: "no valid line" is not "no core".
            {"COMPUTE_RETURNS", [](std::string_view p) { return text(computeReturns(std::string(p))); }},
            {"PREVIEW_MAPPED", [](std::string_view p) {
                 const auto f = fields(p);
                 return lines(previewMapped(list(f, 1), std::string(f[0])));
             }},
            {"MAPPED_BUILTINS", [](std::string_view) { return lines(mappedBuiltins()); }},
    };
    return table;
}

std::string dispatch(const char *verb, const char *payload) {
    if (verb == nullptr) return "ERR;UNKNOWN_VERB";
    const auto &table = verbs();
    const auto found = table.find(verb);
    if (found == table.end()) return "ERR;UNKNOWN_VERB";
    try {
        return found->second(payload != nullptr ? std::string_view(payload) : std::string_view());
    } catch (const BadPayload &) {
        FileLog::e("nfcore", std::string(verb) + ": malformed payload");
        return "ERR;BAD_PAYLOAD";
    } catch (const std::exception &e) {
        FileLog::e("nfcore", std::string(verb) + " failed: " + e.what());
        std::string out = "ERR;EXCEPTION;";
        appendClean(out, e.what());
        return out;
    } catch (...) {
        FileLog::e("nfcore", std::string(verb) + " failed: unknown error");
        return "ERR;EXCEPTION;unknown";
    }
}

char *copy(const std::string &value) {
    auto *out = static_cast<char *>(std::malloc(value.size() + 1));
    if (out == nullptr) return nullptr;
    std::memcpy(out, value.data(), value.size());
    out[value.size()] = '\0';
    return out;
}

} // namespace

extern "C" char *nfc_call(const char *verb, const char *payload) {
    try {
        return copy(dispatch(verb, payload));
    } catch (...) {
        // Only an allocation failure while building the result gets here.
        return nullptr;
    }
}

extern "C" void nfc_free(char *ptr) { std::free(ptr); }

extern "C" double nfc_static_price(const char *symbol) {
    try {
        return getStaticPrice(symbol);
    } catch (...) {
        return 0.0;
    }
}
