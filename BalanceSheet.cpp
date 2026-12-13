// See BalanceSheet.h for the contract.

#include "BalanceSheet.h"
#include "MappedCsv.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <regex>

#include "FileLog.h"

// ----------------------------------------------------------------------------
// AssetCategory
// ----------------------------------------------------------------------------

const char *categoryToken(AssetCategory c) {
    switch (c) {
        case AssetCategory::RealEstate: return "REAL_ESTATE";
        case AssetCategory::Vehicle: return "VEHICLE";
        case AssetCategory::Art: return "ART";
        case AssetCategory::Collectible: return "COLLECTIBLE";
        case AssetCategory::Commodity: return "COMMODITY";
        case AssetCategory::Other: return "OTHER";
    }
    return "OTHER";   // unreachable: the enum is closed
}

bool categoryFromToken(const std::string &token, AssetCategory &out) {
    if (token == "REAL_ESTATE") { out = AssetCategory::RealEstate; return true; }
    if (token == "VEHICLE") { out = AssetCategory::Vehicle; return true; }
    if (token == "ART") { out = AssetCategory::Art; return true; }
    if (token == "COLLECTIBLE") { out = AssetCategory::Collectible; return true; }
    if (token == "COMMODITY") { out = AssetCategory::Commodity; return true; }
    if (token == "OTHER") { out = AssetCategory::Other; return true; }
    return false;   // unknown token: the serde rejects it
}

const char *metricToken(GoalMetric m) {
    switch (m) {
        case GoalMetric::NetWorth: return "NET_WORTH";
        case GoalMetric::Assets: return "ASSETS";
    }
    return "NET_WORTH";   // unreachable: the enum is closed
}

bool metricFromToken(const std::string &token, GoalMetric &out) {
    if (token == "NET_WORTH") { out = GoalMetric::NetWorth; return true; }
    if (token == "ASSETS") { out = GoalMetric::Assets; return true; }
    return false;   // unknown token: the serde rejects it
}

const char *directionToken(AlertDirection d) {
    switch (d) {
        case AlertDirection::Above: return "ABOVE";
        case AlertDirection::Below: return "BELOW";
    }
    return "ABOVE";   // unreachable: the enum is closed
}

bool directionFromToken(const std::string &token, AlertDirection &out) {
    if (token == "ABOVE") { out = AlertDirection::Above; return true; }
    if (token == "BELOW") { out = AlertDirection::Below; return true; }
    return false;   // unknown token: the serde rejects it
}

// ----------------------------------------------------------------------------
// Liability
// ----------------------------------------------------------------------------

double Liability::balanceAsOf(const std::tm &asOf) const {
    auto monthsIndex = [](int year, int month) { return year * 12 + (month - 1); };
    const long long nElapsed =
            std::max(0LL, static_cast<long long>(monthsIndex(asOf.tm_year + 1900, asOf.tm_mon + 1) -
                                                 monthsIndex(startYear, startMonth)));
    long long n = nElapsed;
    if (hasEndDate) {
        const long long nToEnd =
                std::max(0LL, static_cast<long long>(monthsIndex(endYear, endMonth) -
                                                     monthsIndex(startYear, startMonth)));
        // Month past the end date: the debt is settled by construction.
        if (nElapsed > nToEnd) return 0.0;
        n = std::min(nElapsed, nToEnd);
    }
    const double i = annualRatePct / 1200.0;
    double b;
    if (i <= 0.0) {
        b = monthlyPaymentEur > 0.0 ? principalEur - monthlyPaymentEur * static_cast<double>(n)
                                    : principalEur;
    } else {
        const double f = std::pow(1.0 + i, static_cast<double>(n));
        b = monthlyPaymentEur > 0.0
                   ? principalEur * f - monthlyPaymentEur * (f - 1.0) / i
                   : principalEur * f;
    }
    // An overpay settles the debt: the balance caps at zero, never negative.
    return b > 0.0 ? b : 0.0;
}

// ----------------------------------------------------------------------------
// BalanceSheet
// ----------------------------------------------------------------------------

namespace {

constexpr size_t kMaxIdLength = 64;
constexpr size_t kMaxLabelLength = 512;
constexpr size_t kMaxSymbolLength = 16;

bool validId(const std::string &id) {
    if (id.empty() || id.size() > kMaxIdLength) return false;
    for (char c: id) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') return false;
    }
    return true;
}

bool validLabel(const std::string &label) {
    if (label.empty() || label.size() > kMaxLabelLength) return false;
    // A line break would split the stored line on the next load.
    return std::none_of(label.begin(), label.end(),
                        [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
}

//! A market ticker: 1..16 chars of [A-Z0-9.^=-] (Yahoo's vocabulary:
//! "VWCE.DE", "^GSPC", "EURUSD=X", "BRK-B").
bool validTicker(const std::string &symbol) {
    if (symbol.empty() || symbol.size() > kMaxSymbolLength) return false;
    for (char c: symbol) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '^' || c == '=' || c == '-';
        if (!ok) return false;
    }
    return true;
}

//! 2 letters, 9 letters/digits, a check digit (the shape only).
bool validIsin(const std::string &s) {
    if (s.size() != 12) return false;
    for (size_t i = 0; i < 12; ++i) {
        const char c = s[i];
        const bool letter = c >= 'A' && c <= 'Z';
        const bool digit = c >= '0' && c <= '9';
        if (i < 2 ? !letter : i == 11 ? !digit : !(letter || digit)) return false;
    }
    return true;
}

} // namespace

bool BalanceSheet::parseAssetLine(const std::string &line, std::string &outId,
                                  Asset &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 6 fields (no trailer exists for assets).
    if (f.size() != 7) return false;
    if (f[0] != "A") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    const std::string &label = f[2];
    if (!validLabel(label)) return false;
    AssetCategory category;
    if (!categoryFromToken(f[3], category)) return false;   // the serde IS the validator
    double value = 0.0;
    if (!SheetSerde::parseDecimal(f[4], value) || value < 0.0) return false;
    int y, m, d, h, mi, s;
    if (!SheetSerde::parseTimestamp(f[5], y, m, d, h, mi, s)) return false;
    const std::string note = f[6] == "-" ? std::string() : f[6];
    if (note.size() > kMaxLabelLength) return false;

    out = Asset();
    out.id = outId;
    out.label = label;
    out.category = category;
    out.valueEur = value;
    out.updated = f[5];   // the validated form, stored verbatim
    out.note = std::move(note);
    return true;
}

const char *manualTypeToken(ManualType t) {
    switch (t) {
        case ManualType::Buy: return "BUY";
        case ManualType::Sell: return "SELL";
        case ManualType::Reward: return "REWARD";
        case ManualType::TransferIn: return "TRANSFER_IN";
        case ManualType::TransferOut: return "TRANSFER_OUT";
        case ManualType::Spend: return "SPEND";
    }
    return "BUY";
}

bool manualTypeFromToken(const std::string &token, ManualType &out) {
    static const ManualType all[] = {ManualType::Buy, ManualType::Sell, ManualType::Reward,
                                     ManualType::TransferIn, ManualType::TransferOut,
                                     ManualType::Spend};
    for (ManualType t: all) {
        if (token == manualTypeToken(t)) {
            out = t;
            return true;
        }
    }
    return false;
}

namespace {

//! A crypto currency symbol of a manual row: 1..16 ASCII letters/digits.
bool validCurrencySymbol(const std::string &symbol) {
    if (symbol.empty() || symbol.size() > kMaxSymbolLength) return false;
    for (char c: symbol) {
        if (!std::isalnum(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

} // namespace

bool BalanceSheet::parseManualLine(const std::string &line, std::string &outId,
                                   ManualTx &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 8) return false;
    if (f[0] != "T") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    int y, m, d, h, mi, sec;
    if (!SheetSerde::parseTimestamp(f[2], y, m, d, h, mi, sec)) return false;
    ManualType type;
    if (!manualTypeFromToken(f[3], type)) return false;
    const bool spend = type == ManualType::Spend;
    if (spend ? !validLabel(f[4]) : !validCurrencySymbol(f[4])) return false;
    // The card wallets "EUR" / "EUR -> EUR" are the top-up legs, not merchants.
    if (spend && (f[4] == "EUR" || f[4] == "EUR -> EUR")) return false;
    double amount = 0.0;
    double eur = 0.0;
    if (!SheetSerde::parseDecimal(f[5], amount) || amount < 0.0) return false;
    if (!SheetSerde::parseDecimal(f[6], eur) || eur < 0.0) return false;
    if (spend ? eur <= 0.0 : amount <= 0.0) return false;
    const std::string note = f[7] == "-" ? std::string() : f[7];
    if (note.size() > kMaxLabelLength) return false;

    out = ManualTx();
    out.id = outId;
    out.time = f[2];
    out.type = type;
    out.symbol = f[4];
    out.amount = spend ? eur : amount;
    out.eur = eur;
    out.note = note;
    return true;
}

std::string BalanceSheet::lineOf(const ManualTx &t) {
    std::string line = "T;";
    line += t.id;
    line += ';';
    line += t.time;
    line += ';';
    line += manualTypeToken(t.type);
    line += ';';
    line += SheetSerde::escapeField(t.symbol);
    line += ';';
    line += SheetSerde::formatDecimal(t.amount);
    line += ';';
    line += SheetSerde::formatDecimal(t.eur);
    line += ';';
    line += t.note.empty() ? std::string("-") : SheetSerde::escapeField(t.note);
    return line;
}

bool BalanceSheet::parseOverrideLine(const std::string &line, std::string &outId,
                                     CategoryOverride &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "CM") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (!validLabel(f[2]) || Spending::merchantKey(f[2]).empty()) return false;
    SpendCategory category;
    if (!spendCategoryFromToken(f[3], category)) return false;
    out = CategoryOverride();
    out.id = outId;
    out.merchant = f[2];
    out.category = category;
    return true;
}

bool BalanceSheet::parseBudgetLine(const std::string &line, std::string &outId, Budget &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "BG") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    SpendCategory category;
    if (!spendCategoryFromToken(f[2], category)) return false;
    double limit = 0.0;
    if (!SheetSerde::parseDecimal(f[3], limit) || limit <= 0.0) return false;
    out = Budget();
    out.id = outId;
    out.category = category;
    out.limitEur = limit;
    return true;
}

bool BalanceSheet::parseBudgetLatchLine(const std::string &line, std::string &outKey, int &outLevel) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "BX") return false;
    if (!validId(f[1])) return false;
    int y, m;
    if (!Spending::parseMonth(f[2], y, m)) return false;
    if (f[3] != "80" && f[3] != "100") return false;
    outKey = f[1] + ";" + f[2];
    outLevel = std::stoi(f[3]);
    return true;
}

std::string BalanceSheet::overrideLine(const CategoryOverride &o) {
    return "CM;" + o.id + ";" + SheetSerde::escapeField(o.merchant) + ";" +
           spendCategoryToken(o.category);
}

bool BalanceSheet::parseAliasLine(const std::string &line, std::string &outId, MerchantAlias &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "MA") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (!validLabel(f[2]) || !validLabel(f[3])) return false;
    const std::string from = Spending::merchantKey(f[2]);
    const std::string to = Spending::merchantKey(f[3]);
    if (from.empty() || to.empty() || from == to) return false;
    out = MerchantAlias();
    out.id = outId;
    out.from = f[2];
    out.to = f[3];
    return true;
}

bool BalanceSheet::aliasOfOneKey(const std::string &line) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "MA" || !validId(f[1]) || !validLabel(f[2]) || !validLabel(f[3])) return false;
    const std::string key = Spending::merchantKey(f[2]);
    return !key.empty() && key == Spending::merchantKey(f[3]);
}

std::string BalanceSheet::aliasLine(const MerchantAlias &a) {
    return "MA;" + a.id + ";" + SheetSerde::escapeField(a.from) + ";" + SheetSerde::escapeField(a.to);
}

bool BalanceSheet::resolveAliases(const std::vector<MerchantAlias> &aliases,
                                  std::map<std::string, std::string> &out) {
    // Each merge links two keys; a group is every key linked to another,
    // keyed by its smallest member (any fixed pick works: the shown name
    // comes from the group's newest payment).
    std::map<std::string, std::string> parent;
    std::function<std::string(const std::string &)> root = [&](const std::string &k) -> std::string {
        auto it = parent.find(k);
        if (it == parent.end() || it->second == k) return k;
        return it->second = root(it->second);
    };
    bool redundant = false;
    for (const auto &a: aliases) {
        const std::string x = Spending::merchantKey(a.from);
        const std::string y = Spending::merchantKey(a.to);
        parent.emplace(x, x);
        parent.emplace(y, y);
        const std::string rx = root(x);
        const std::string ry = root(y);
        if (rx == ry) {
            redundant = true;
            continue;
        }
        if (rx < ry) parent[ry] = rx; else parent[rx] = ry;
    }
    out.clear();
    for (const auto &[key, unused]: parent) {
        const std::string r = root(key);
        if (r != key) out[key] = r;
    }
    return !redundant;
}

bool BalanceSheet::parseWatchLine(const std::string &line, std::string &outId, WatchItem &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "W") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (!validTicker(f[2])) return false;
    int y, m, d;
    if (!SheetSerde::parseDate(f[3], y, m, d)) return false;
    out = WatchItem();
    out.id = outId;
    out.symbol = f[2];
    out.added = f[3];
    return true;
}

bool BalanceSheet::parseDeemedLine(const std::string &line, std::string &outId, DeemedDistribution &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 5 || f[0] != "DD") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    int year = 0;
    try {
        size_t used = 0;
        year = std::stoi(f[2], &used);
        if (used != f[2].size()) return false;
    } catch (const std::exception &) {
        return false;
    }
    if (year < 1900 || year > 2100) return false;
    if (!validIsin(f[3])) return false;
    double eur = 0.0;
    if (!SheetSerde::parseDecimal(f[4], eur) || eur < 0.0) return false;
    out = DeemedDistribution();
    out.id = outId;
    out.year = year;
    out.isin = f[3];
    out.eur = eur;
    return true;
}

bool BalanceSheet::parseForeignTaxLine(const std::string &line, std::string &outId, ForeignTax &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "QW") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    int year = 0;
    try {
        size_t used = 0;
        year = std::stoi(f[2], &used);
        if (used != f[2].size()) return false;
    } catch (const std::exception &) {
        return false;
    }
    if (year < 1900 || year > 2100) return false;
    double eur = 0.0;
    if (!SheetSerde::parseDecimal(f[3], eur) || eur < 0.0) return false;
    out = ForeignTax();
    out.id = outId;
    out.year = year;
    out.eur = eur;
    return true;
}

bool BalanceSheet::parseTaxPriceLine(const std::string &line, std::string &outId, TaxPrice &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 6 || f[0] != "TP") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (f[2] != "PX" && f[2] != "FX") return false;
    if (!validTicker(f[3])) return false;
    int y, m, d;
    if (!SheetSerde::parseDate(f[4], y, m, d)) return false;
    double eur = 0.0;
    // A 0 would be the very "no price" this line exists to replace.
    if (!SheetSerde::parseDecimal(f[5], eur) || !(eur > 0.0)) return false;
    out = TaxPrice();
    out.id = outId;
    out.kind = f[2];
    out.symbol = f[3];
    out.day = f[4];
    out.eur = eur;
    return true;
}

std::string BalanceSheet::taxPriceLine(const TaxPrice &t) {
    return "TP;" + t.id + ";" + t.kind + ";" + t.symbol + ";" + t.day + ";" + SheetSerde::formatDecimal(t.eur);
}

bool BalanceSheet::parseReceivedLine(const std::string &line, std::string &outId, ReceivedMark &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 8 || f[0] != "GI") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (!validTicker(f[2])) return false;
    // "YYYY-MM-DD HH:MM"
    int y, m, d;
    if (f[3].size() != 16 || f[3][10] != ' ' || f[3][13] != ':' || !SheetSerde::parseDate(f[3].substr(0, 10), y, m, d))
        return false;
    for (const size_t i: {11u, 12u, 14u, 15u})
        if (f[3][i] < '0' || f[3][i] > '9') return false;
    if (std::stoi(f[3].substr(11, 2)) > 23 || std::stoi(f[3].substr(14, 2)) > 59) return false;
    double amount = 0.0;
    if (!SheetSerde::parseDecimal(f[4], amount) || !(amount > 0.0)) return false;
    if (f[5] != "GIFT" && f[5] != "INCOME") return false;
    const bool gift = f[5] == "GIFT";
    double basis = -1.0;
    std::string acqDay;
    if ((f[6] == "-") != (f[7] == "-")) return false;   // both or neither
    if (f[6] != "-") {
        if (!gift) return false;
        if (!SheetSerde::parseDecimal(f[6], basis) || basis < 0.0) return false;
        if (!SheetSerde::parseDate(f[7], y, m, d)) return false;
        acqDay = f[7];
    }
    out = ReceivedMark();
    out.id = outId;
    out.coin = f[2];
    out.minute = f[3];
    out.amount = amount;
    out.gift = gift;
    out.basisEur = basis;
    out.acqDay = acqDay;
    return true;
}

std::string BalanceSheet::receivedLine(const ReceivedMark &r) {
    return "GI;" + r.id + ";" + r.coin + ";" + r.minute + ";" + SheetSerde::formatDecimal(r.amount) + ";" +
           (r.gift ? "GIFT" : "INCOME") + ";" + (r.basisEur >= 0 ? SheetSerde::formatDecimal(r.basisEur) : "-") +
           ";" + (r.acqDay.empty() ? "-" : r.acqDay);
}

bool BalanceSheet::parseTaxOptionLine(const std::string &line, std::string &outId, TaxOption &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 3 || f[0] != "TO") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    int year = 0;
    try {
        size_t used = 0;
        year = std::stoi(f[2], &used);
        if (used != f[2].size()) return false;
    } catch (const std::exception &) {
        return false;
    }
    if (year < 1900 || year > 2100) return false;
    out = TaxOption();
    out.id = outId;
    out.year = year;
    return true;
}

bool BalanceSheet::parseFundSplitLine(const std::string &line, std::string &outId, FundSplit &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 5 || f[0] != "FS") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    static const std::regex isin("^[A-Z]{2}[A-Z0-9]{9}[0-9]$");
    if (!std::regex_match(f[2], isin)) return false;
    if (f[3] != "COUNTRY" && f[3] != "REGION" && f[3] != "SECTOR") return false;
    FundSplit s;
    s.id = outId;
    s.isin = f[2];
    s.dimension = f[3];
    double sum = 0;
    size_t start = 0;
    const std::string &list = f[4];
    while (start < list.size()) {
        const size_t end = std::min(list.find('|', start), list.size());
        const std::string pair = list.substr(start, end - start);
        start = end + 1;
        const size_t eq = pair.find('=');
        if (eq == std::string::npos || eq == 0) return false;
        double pct = 0;
        if (!SheetSerde::parseDecimal(pair.substr(eq + 1), pct) || !(pct > 0)) return false;
        sum += pct;
        s.weights.emplace_back(pair.substr(0, eq), pct);
    }
    if (s.weights.empty() || sum > 100.0 + 1e-6) return false;
    out = s;
    return true;
}

std::string BalanceSheet::fundSplitLine(const FundSplit &s) {
    std::string list;
    for (const auto &[key, pct]: s.weights) {
        if (!list.empty()) list += '|';
        list += key + "=" + SheetSerde::formatDecimal(pct);
    }
    return "FS;" + s.id + ";" + s.isin + ";" + s.dimension + ";" + list;
}

std::string BalanceSheet::foreignTaxLine(const ForeignTax &t) {
    return "QW;" + t.id + ";" + std::to_string(t.year) + ";" + SheetSerde::formatDecimal(t.eur);
}

std::string BalanceSheet::taxOptionLine(const TaxOption &t) {
    return "TO;" + t.id + ";" + std::to_string(t.year);
}

std::string BalanceSheet::deemedLine(const DeemedDistribution &d) {
    return "DD;" + d.id + ";" + std::to_string(d.year) + ";" + d.isin + ";" + SheetSerde::formatDecimal(d.eur);
}

std::string BalanceSheet::watchLine(const WatchItem &w) {
    return "W;" + w.id + ";" + w.symbol + ";" + w.added;
}

std::string BalanceSheet::budgetLine(const Budget &b) {
    return "BG;" + b.id + ";" + spendCategoryToken(b.category) + ";" +
           SheetSerde::formatDecimal(b.limitEur);
}

std::map<std::string, std::string> BalanceSheet::aliasMap() const {
    std::map<std::string, std::string> map;
    resolveAliases(aliases_, map);
    return map;
}

std::map<std::string, SpendCategory> BalanceSheet::overrideMap() const {
    const auto aliases = aliasMap();
    std::map<std::string, SpendCategory> map;
    // A merged group takes the latest override set on any of its names.
    for (const auto &o: overrides_) {
        const std::string key = Spending::merchantKey(o.merchant);
        const auto group = aliases.find(key);
        map[group == aliases.end() ? key : group->second] = o.category;
    }
    return map;
}

int BalanceSheet::budgetLatch(const std::string &budgetId, const std::string &month) const {
    const auto it = budgetLatches_.find(budgetId + ";" + month);
    return it == budgetLatches_.end() ? 0 : it->second;
}

void BalanceSheet::setBudgetLatch(const std::string &budgetId, const std::string &month, int level) {
    budgetLatches_[budgetId + ";" + month] = level;
}

bool BalanceSheet::pruneBudgetLatches(const std::string &month) {
    bool dropped = false;
    for (auto it = budgetLatches_.begin(); it != budgetLatches_.end();) {
        const std::string id = it->first.substr(0, it->first.find(';'));
        const std::string latchMonth = it->first.substr(it->first.find(';') + 1);
        const bool budgetExists = std::any_of(budgets_.begin(), budgets_.end(),
                                              [&](const Budget &b) { return b.id == id; });
        if (latchMonth != month || !budgetExists) {
            it = budgetLatches_.erase(it);
            dropped = true;
        } else {
            ++it;
        }
    }
    return dropped;
}

bool BalanceSheet::parseGoalLine(const std::string &line, std::string &outId,
                                 Goal &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 5 fields (no trailer exists for goals - the
    // progress lives in the snapshot, not the line).
    if (f.size() != 6) return false;
    if (f[0] != "G") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    const std::string &label = f[2];
    if (!validLabel(label)) return false;
    double target = 0.0;
    if (!SheetSerde::parseDecimal(f[3], target) || target < 0.0) return false;

    out = Goal();
    out.id = outId;
    out.label = label;
    out.targetEur = target;
    if (f[4] != "-") {
        int y, m, d;
        if (!SheetSerde::parseDate(f[4], y, m, d)) return false;
        out.hasTargetDate = true;
        out.targetDate = f[4];   // the validated form, stored verbatim
    }
    if (!metricFromToken(f[5], out.metric)) return false;   // the serde IS the validator
    return true;
}

bool BalanceSheet::parseAlertLine(const std::string &line, std::string &outId,
                                  PriceAlert &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 6 fields.
    if (f.size() != 7) return false;
    if (f[0] != "AL") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    const std::string &symbol = f[2];
    if (symbol.empty() || symbol.size() > kMaxSymbolLength) return false;
    for (char c: symbol) {
        if (!std::isalnum(static_cast<unsigned char>(c))) return false;
    }
    AlertDirection direction;
    if (!directionFromToken(f[3], direction)) return false;   // the serde IS the validator
    double threshold = 0.0;
    if (!SheetSerde::parseDecimal(f[4], threshold) || threshold < 0.0) return false;
    bool fired;
    if (f[5] == "1") {
        fired = true;
    } else if (f[5] == "0") {
        fired = false;
    } else {
        return false;
    }
    // The latch invariant in BOTH directions: a fired alert carries its
    // stamp, an unfired one carries "-" (no half-states on the line).
    if (fired) {
        int y, m, d, h, mi, s;
        if (!SheetSerde::parseTimestamp(f[6], y, m, d, h, mi, s)) return false;
    } else if (f[6] != "-") {
        return false;
    }

    out = PriceAlert();
    out.id = outId;
    out.symbol = symbol;
    out.direction = direction;
    out.thresholdEur = threshold;
    out.fired = fired;
    out.firedIso = fired ? f[6] : std::string();
    return true;
}

bool BalanceSheet::parseGoalLatchLine(const std::string &line, std::string &outGoalId,
                                      std::string &outFiredIso) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // The latch line exists ONLY while latched: kind + goal id + "1" +
    // the strict fired stamp (see goalLatchLine).
    if (f.size() != 4) return false;
    if (f[0] != "GA") return false;
    outGoalId = f[1];
    if (!validId(outGoalId)) return false;
    if (f[2] != "1") return false;
    int y, m, d, h, mi, s;
    if (!SheetSerde::parseTimestamp(f[3], y, m, d, h, mi, s)) return false;
    outFiredIso = f[3];   // the validated form, stored verbatim
    return true;
}

bool BalanceSheet::parseLiabilityLine(const std::string &line, std::string &outId,
                                      Liability &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 7 fields; list form: + the "bal" marker + the value.
    if (f.size() != 8 && f.size() != 10) return false;
    const bool hasBalTrailer = f.size() == 10;
    if (f[0] != "L") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    const std::string &label = f[2];
    if (!validLabel(label)) return false;

    double principal = 0.0;
    double rate = 0.0;
    double payment = 0.0;
    if (!SheetSerde::parseDecimal(f[3], principal) || principal < 0.0) return false;
    if (!SheetSerde::parseDecimal(f[4], rate) || rate < 0.0) return false;
    int sy = 0, sm = 0, sd = 0;
    if (!SheetSerde::parseDate(f[5], sy, sm, sd)) return false;
    const std::string &endField = f[6];
    const std::string &paymentField = f[7];
    if (paymentField != "-" && !SheetSerde::parseDecimal(paymentField, payment)) return false;
    if (payment < 0.0) return false;

    out = Liability();
    out.id = outId;
    out.label = label;
    out.principalEur = principal;
    out.annualRatePct = rate;
    out.startYear = sy;
    out.startMonth = sm;
    out.startDay = sd;
    out.monthlyPaymentEur = paymentField == "-" ? 0.0 : payment;
    if (endField != "-") {
        int ey = 0, em = 0, ed = 0;
        if (!SheetSerde::parseDate(endField, ey, em, ed)) return false;
        if (ey * 10000 + em * 100 + ed < sy * 10000 + sm * 100 + sd) return false;
        out.hasEndDate = true;
        out.endYear = ey;
        out.endMonth = em;
        out.endDay = ed;
    }
    if (hasBalTrailer && f[8] != "bal") return false;
    return true;
}

bool BalanceSheet::setLine(const std::string &line) {
    const std::string kind = line.substr(0, line.find(';'));
    if (kind == "L") {
        std::string id;
        Liability liability;
        if (!parseLiabilityLine(line, id, liability)) {
            FileLog::w("BalanceSheet", "setLine rejected a line (shape/fields failed validation)");
            return false;
        }
        auto it = std::find_if(liabilities_.begin(), liabilities_.end(),
                               [&](const Liability &l) { return l.id == id; });
        if (it != liabilities_.end()) {
            *it = std::move(liability);   // upsert: replace in place, keep the position
        } else {
            liabilities_.push_back(std::move(liability));
        }
        return true;
    }
    if (kind == "A") {
        std::string id;
        Asset asset;
        if (!parseAssetLine(line, id, asset)) {
            FileLog::w("BalanceSheet", "setLine rejected an asset line (shape/fields failed validation)");
            return false;
        }
        auto it = std::find_if(assets_.begin(), assets_.end(),
                               [&](const Asset &a) { return a.id == id; });
        if (it != assets_.end()) {
            *it = std::move(asset);   // upsert: replace in place, keep the position
        } else {
            assets_.push_back(std::move(asset));
        }
        return true;
    }
    if (kind == "G") {
        std::string id;
        Goal goal;
        if (!parseGoalLine(line, id, goal)) {
            FileLog::w("BalanceSheet", "setLine rejected a goal line (shape/fields failed validation)");
            return false;
        }
        auto it = std::find_if(goals_.begin(), goals_.end(),
                               [&](const Goal &g) { return g.id == id; });
        if (it != goals_.end()) {
            *it = std::move(goal);   // upsert: replace in place, keep the position
        } else {
            goals_.push_back(std::move(goal));
        }
        return true;
    }
    if (kind == "AL") {
        std::string id;
        PriceAlert alert;
        if (!parseAlertLine(line, id, alert)) {
            FileLog::w("BalanceSheet", "setLine rejected an alert line (shape/fields failed validation)");
            return false;
        }
        auto it = std::find_if(priceAlerts_.begin(), priceAlerts_.end(),
                               [&](const PriceAlert &a) { return a.id == id; });
        if (it != priceAlerts_.end()) {
            *it = std::move(alert);   // upsert: replace in place, keep the position (an edit re-arms: the UI builds fired = false)
        } else {
            priceAlerts_.push_back(std::move(alert));
        }
        return true;
    }
    if (kind == "CM") {
        std::string id;
        CategoryOverride o;
        if (!parseOverrideLine(line, id, o)) {
            FileLog::w("BalanceSheet", "setLine rejected a category override line");
            return false;
        }
        // One override per merchant key: a new entry for a known merchant
        // replaces the old one whatever its id.
        const std::string key = Spending::merchantKey(o.merchant);
        overrides_.erase(std::remove_if(overrides_.begin(), overrides_.end(),
                                        [&](const CategoryOverride &x) {
                                            return x.id != id && Spending::merchantKey(x.merchant) == key;
                                        }),
                         overrides_.end());
        auto it = std::find_if(overrides_.begin(), overrides_.end(),
                               [&](const CategoryOverride &x) { return x.id == id; });
        if (it != overrides_.end()) {
            *it = std::move(o);
        } else {
            overrides_.push_back(std::move(o));
        }
        return true;
    }
    if (kind == "MA") {
        std::string id;
        MerchantAlias a;
        if (!parseAliasLine(line, id, a)) {
            FileLog::w("BalanceSheet", "setLine rejected a merchant merge line");
            return false;
        }
        std::vector<MerchantAlias> next;
        bool placed = false;
        for (const auto &x: aliases_) {
            if (x.id == id) {
                next.push_back(a);   // an edit keeps its position
                placed = true;
            } else {
                next.push_back(x);
            }
        }
        if (!placed) next.push_back(std::move(a));
        std::map<std::string, std::string> resolved;
        if (!resolveAliases(next, resolved)) {
            FileLog::w("BalanceSheet", "setLine rejected a merge of two merchants already in one group");
            return false;
        }
        aliases_ = std::move(next);
        return true;
    }
    if (kind == "BG") {
        std::string id;
        Budget b;
        if (!parseBudgetLine(line, id, b)) {
            FileLog::w("BalanceSheet", "setLine rejected a budget line");
            return false;
        }
        auto it = std::find_if(budgets_.begin(), budgets_.end(),
                               [&](const Budget &x) { return x.id == id; });
        if (it != budgets_.end()) {
            *it = b;
        } else {
            budgets_.push_back(b);
        }
        return true;
    }
    if (kind == "FS") {
        std::string id;
        FundSplit s;
        if (!parseFundSplitLine(line, id, s)) {
            FileLog::w("BalanceSheet", "setLine rejected a fund split line");
            return false;
        }
        auto it = std::find_if(fundSplits_.begin(), fundSplits_.end(),
                               [&](const FundSplit &x) { return x.id == id; });
        if (it != fundSplits_.end()) *it = s;
        else fundSplits_.push_back(s);
        return true;
    }
    if (kind == "GI") {
        std::string id;
        ReceivedMark r;
        if (!parseReceivedLine(line, id, r)) {
            FileLog::w("BalanceSheet", "setLine rejected a received-transfer line");
            return false;
        }
        auto it = std::find_if(receivedMarks_.begin(), receivedMarks_.end(),
                               [&](const ReceivedMark &x) { return x.id == id; });
        if (it != receivedMarks_.end()) *it = r;
        else receivedMarks_.push_back(r);
        return true;
    }
    if (kind == "TP") {
        std::string id;
        TaxPrice t;
        if (!parseTaxPriceLine(line, id, t)) {
            FileLog::w("BalanceSheet", "setLine rejected a tax price line");
            return false;
        }
        auto it = std::find_if(taxPrices_.begin(), taxPrices_.end(),
                               [&](const TaxPrice &x) { return x.id == id; });
        if (it != taxPrices_.end()) *it = t;
        else taxPrices_.push_back(t);
        return true;
    }
    if (kind == "QW") {
        std::string id;
        ForeignTax t;
        if (!parseForeignTaxLine(line, id, t)) {
            FileLog::w("BalanceSheet", "setLine rejected a foreign tax line");
            return false;
        }
        auto it = std::find_if(foreignTax_.begin(), foreignTax_.end(),
                               [&](const ForeignTax &x) { return x.id == id; });
        if (it != foreignTax_.end()) *it = t;
        else foreignTax_.push_back(t);
        return true;
    }
    if (kind == "TO") {
        std::string id;
        TaxOption t;
        if (!parseTaxOptionLine(line, id, t)) {
            FileLog::w("BalanceSheet", "setLine rejected a tax option line");
            return false;
        }
        auto it = std::find_if(taxOptions_.begin(), taxOptions_.end(),
                               [&](const TaxOption &x) { return x.id == id; });
        if (it != taxOptions_.end()) *it = t;
        else taxOptions_.push_back(t);
        return true;
    }
    if (kind == "DD") {
        std::string id;
        DeemedDistribution d;
        if (!parseDeemedLine(line, id, d)) {
            FileLog::w("BalanceSheet", "setLine rejected a deemed distribution line");
            return false;
        }
        auto it = std::find_if(deemed_.begin(), deemed_.end(),
                               [&](const DeemedDistribution &x) { return x.id == id; });
        if (it != deemed_.end()) {
            *it = d;
        } else {
            deemed_.push_back(d);
        }
        return true;
    }
    if (kind == "MP") {
        MappedCsv::Profile profile;
        if (!MappedCsv::fromLine(line, profile)) {
            FileLog::w("BalanceSheet", "setLine rejected a mapping profile line");
            return false;
        }
        const std::string normalized = MappedCsv::toLine(profile);
        auto it = std::find_if(mappedProfiles_.begin(), mappedProfiles_.end(),
                               [&](const auto &p) { return p.first == profile.id; });
        if (it != mappedProfiles_.end()) {
            it->second = normalized;
        } else {
            mappedProfiles_.emplace_back(profile.id, normalized);
        }
        return true;
    }
    if (kind == "W") {
        std::string id;
        WatchItem w;
        if (!parseWatchLine(line, id, w)) {
            FileLog::w("BalanceSheet", "setLine rejected a watchlist line");
            return false;
        }
        auto it = std::find_if(watchlist_.begin(), watchlist_.end(),
                               [&](const WatchItem &x) { return x.id == id; });
        if (it != watchlist_.end()) {
            *it = w;
        } else {
            watchlist_.push_back(w);
        }
        return true;
    }
    if (kind == "T") {
        std::string id;
        ManualTx tx;
        if (!parseManualLine(line, id, tx)) {
            FileLog::w("BalanceSheet", "setLine rejected a manual line (shape/fields failed validation)");
            return false;
        }
        auto it = std::find_if(manualTxs_.begin(), manualTxs_.end(),
                               [&](const ManualTx &t) { return t.id == id; });
        if (it != manualTxs_.end()) {
            *it = std::move(tx);
        } else {
            manualTxs_.push_back(std::move(tx));
        }
        return true;
    }
    if (kind == "FI") {
        FireSettings settings;
        if (!Fire::parseLine(line, SheetSerde::todayWallClock().tm_year + 1900, settings)) {
            FileLog::w("BalanceSheet", "setLine rejected a FIRE settings line");
            return false;
        }
        fire_ = settings;
        fireSet_ = true;
        return true;
    }
    // The "GA" kind is core-owned alert state: never user-editable (the
    // automaton is the single writer of a goal latch). Any other kind:
    // inactive.
    FileLog::w("BalanceSheet", "setLine rejected a line (kind not activated)");
    return false;
}

bool BalanceSheet::deleteEntry(const std::string &kindId) {
    if (kindId.empty()) return false;
    // The FIRE settings are a single line without an id: deleting resets them.
    if (kindId == "FI") {
        if (!fireSet_) return false;
        fire_ = FireSettings();
        fireSet_ = false;
        return true;
    }
    // The two-char kinds first ("CM", "BG", "DD"); no single-char kind
    // starts with 'C', 'B' or 'D'.
    if (kindId.size() > 2 && kindId.compare(0, 2, "MP") == 0) {
        const std::string pid = kindId.substr(2);
        auto it = std::find_if(mappedProfiles_.begin(), mappedProfiles_.end(),
                               [&](const auto &p) { return p.first == pid; });
        if (it == mappedProfiles_.end()) return false;
        mappedProfiles_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "FS") == 0) {
        const std::string sid = kindId.substr(2);
        auto it = std::find_if(fundSplits_.begin(), fundSplits_.end(),
                               [&](const FundSplit &x) { return x.id == sid; });
        if (it == fundSplits_.end()) return false;
        fundSplits_.erase(it);
        return true;
    }
    // "GI" before the single-char goal kind "G".
    if (kindId.size() > 2 && kindId.compare(0, 2, "GI") == 0) {
        const std::string rid = kindId.substr(2);
        auto it = std::find_if(receivedMarks_.begin(), receivedMarks_.end(),
                               [&](const ReceivedMark &x) { return x.id == rid; });
        if (it == receivedMarks_.end()) return false;
        receivedMarks_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "TP") == 0) {
        const std::string pid = kindId.substr(2);
        auto it = std::find_if(taxPrices_.begin(), taxPrices_.end(),
                               [&](const TaxPrice &x) { return x.id == pid; });
        if (it == taxPrices_.end()) return false;
        taxPrices_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "QW") == 0) {
        const std::string qid = kindId.substr(2);
        auto it = std::find_if(foreignTax_.begin(), foreignTax_.end(),
                               [&](const ForeignTax &x) { return x.id == qid; });
        if (it == foreignTax_.end()) return false;
        foreignTax_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "TO") == 0) {
        const std::string oid = kindId.substr(2);
        auto it = std::find_if(taxOptions_.begin(), taxOptions_.end(),
                               [&](const TaxOption &x) { return x.id == oid; });
        if (it == taxOptions_.end()) return false;
        taxOptions_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "DD") == 0) {
        const std::string did = kindId.substr(2);
        auto it = std::find_if(deemed_.begin(), deemed_.end(),
                               [&](const DeemedDistribution &x) { return x.id == did; });
        if (it == deemed_.end()) return false;
        deemed_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "MA") == 0) {
        const std::string aid = kindId.substr(2);
        auto it = std::find_if(aliases_.begin(), aliases_.end(),
                               [&](const MerchantAlias &x) { return x.id == aid; });
        if (it == aliases_.end()) return false;
        aliases_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "CM") == 0) {
        const std::string oid = kindId.substr(2);
        auto it = std::find_if(overrides_.begin(), overrides_.end(),
                               [&](const CategoryOverride &x) { return x.id == oid; });
        if (it == overrides_.end()) return false;
        overrides_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "BG") == 0) {
        const std::string bid = kindId.substr(2);
        auto it = std::find_if(budgets_.begin(), budgets_.end(),
                               [&](const Budget &x) { return x.id == bid; });
        if (it == budgets_.end()) return false;
        budgets_.erase(it);
        return true;
    }
    // "AL" is a two-char kind: it dispatches BEFORE the single-char
    // "A" (asset) branch (kindId = kind prefix + id, id is app-
    // generated and never starts with the other kind's prefix).
    if (kindId.size() > 2 && kindId[0] == 'A' && kindId[1] == 'L') {
        const std::string alertId = kindId.substr(2);
        auto it = std::find_if(priceAlerts_.begin(), priceAlerts_.end(),
                               [&](const PriceAlert &a) { return a.id == alertId; });
        if (it == priceAlerts_.end()) return false;
        priceAlerts_.erase(it);
        return true;
    }
    const std::string id = kindId.substr(1);
    if (kindId[0] == 'L') {
        auto it = std::find_if(liabilities_.begin(), liabilities_.end(),
                               [&](const Liability &l) { return l.id == id; });
        if (it == liabilities_.end()) return false;
        liabilities_.erase(it);
        return true;
    }
    if (kindId[0] == 'A') {
        auto it = std::find_if(assets_.begin(), assets_.end(),
                               [&](const Asset &a) { return a.id == id; });
        if (it == assets_.end()) return false;
        assets_.erase(it);
        return true;
    }
    if (kindId[0] == 'G') {
        auto it = std::find_if(goals_.begin(), goals_.end(),
                               [&](const Goal &g) { return g.id == id; });
        if (it == goals_.end()) return false;
        goals_.erase(it);
        goalLatches_.erase(id);   // the goal is gone: its latch is too
        return true;
    }
    if (kindId[0] == 'T') {
        auto it = std::find_if(manualTxs_.begin(), manualTxs_.end(),
                               [&](const ManualTx &t) { return t.id == id; });
        if (it == manualTxs_.end()) return false;
        manualTxs_.erase(it);
        return true;
    }
    if (kindId[0] == 'W') {
        auto it = std::find_if(watchlist_.begin(), watchlist_.end(),
                               [&](const WatchItem &w) { return w.id == id; });
        if (it == watchlist_.end()) return false;
        watchlist_.erase(it);
        return true;
    }
    return false;
}

std::string BalanceSheet::liabilityLine(const Liability &l) {
    std::string line = "L;";
    line += l.id;
    line += ';';
    line += SheetSerde::escapeField(l.label);
    line += ';';
    line += SheetSerde::formatDecimal(l.principalEur);
    line += ';';
    line += SheetSerde::formatDecimal(l.annualRatePct);
    line += ';';
    line += SheetSerde::formatDate(l.startYear, l.startMonth, l.startDay);
    line += ';';
    line += l.hasEndDate
            ? SheetSerde::formatDate(l.endYear, l.endMonth, l.endDay)
            : std::string("-");
    line += ';';
    line += l.monthlyPaymentEur > 0.0
            ? SheetSerde::formatDecimal(l.monthlyPaymentEur)
            : std::string("-");
    return line;
}

std::string BalanceSheet::lineOf(const Liability &l, const std::tm &asOf) {
    std::string line = liabilityLine(l);
    line += ";bal;";
    line += SheetSerde::formatDecimal(l.balanceAsOf(asOf));
    return line;
}

std::string BalanceSheet::lineOf(const Liability &l) {
    return liabilityLine(l);
}

std::string BalanceSheet::assetLine(const Asset &a) {
    std::string line = "A;";
    line += a.id;
    line += ';';
    line += SheetSerde::escapeField(a.label);
    line += ';';
    line += categoryToken(a.category);
    line += ';';
    line += SheetSerde::formatDecimal(a.valueEur);
    line += ';';
    line += a.updated;
    line += ';';
    line += a.note.empty()
                ? std::string("-")
                : SheetSerde::escapeField(a.note);
    return line;
}

std::string BalanceSheet::lineOf(const Asset &a) {
    return assetLine(a);
}

std::string BalanceSheet::alertLine(const PriceAlert &a) {
    std::string line = "AL;";
    line += a.id;
    line += ';';
    line += a.symbol;
    line += ';';
    line += directionToken(a.direction);
    line += ';';
    line += SheetSerde::formatDecimal(a.thresholdEur);
    line += ';';
    line += a.fired ? std::string("1") : std::string("0");
    line += ';';
    line += a.firedIso.empty() ? std::string("-") : a.firedIso;
    return line;
}

std::string BalanceSheet::goalLatchLine(const std::string &goalId,
                                        const std::string &firedIso) {
    return "GA;" + goalId + ";1;" + firedIso;
}

std::string BalanceSheet::goalLine(const Goal &g) {
    std::string line = "G;";
    line += g.id;
    line += ';';
    line += SheetSerde::escapeField(g.label);
    line += ';';
    line += SheetSerde::formatDecimal(g.targetEur);
    line += ';';
    line += g.hasTargetDate ? g.targetDate : std::string("-");
    line += ';';
    line += metricToken(g.metric);
    return line;
}

std::string BalanceSheet::lineOf(const Goal &g) {
    return goalLine(g);
}

double BalanceSheet::netWorth(double trackedAssetsEur, const std::tm &asOf) const {
    double liabilities = 0.0;
    for (const auto &l: liabilities_) liabilities += l.balanceAsOf(asOf);
    return trackedAssetsEur + assetsTotal() - liabilities;
}

std::vector<std::string> BalanceSheet::listLines(const std::string &kind, const std::tm &asOf) const {
    std::vector<std::string> lines;
    if (kind == "L") {
        lines.reserve(liabilities_.size());
        for (const auto &l: liabilities_) lines.push_back(lineOf(l, asOf));
    } else if (kind == "A") {
        lines.reserve(assets_.size());
        for (const auto &a: assets_) lines.push_back(assetLine(a));
    } else if (kind == "G") {
        lines.reserve(goals_.size());
        for (const auto &g: goals_) lines.push_back(goalLine(g));
    } else if (kind == "AL") {
        lines.reserve(priceAlerts_.size());
        for (const auto &a: priceAlerts_) lines.push_back(alertLine(a));
    } else if (kind == "CM") {
        for (const auto &o: overrides_) lines.push_back(overrideLine(o));
    } else if (kind == "MA") {
        for (const auto &a: aliases_) lines.push_back(aliasLine(a));
    } else if (kind == "BG") {
        for (const auto &b: budgets_) lines.push_back(budgetLine(b));
    } else if (kind == "W") {
        for (const auto &w: watchlist_) lines.push_back(watchLine(w));
    } else if (kind == "DD") {
        for (const auto &d: deemed_) lines.push_back(deemedLine(d));
    } else if (kind == "QW") {
        for (const auto &t: foreignTax_) lines.push_back(foreignTaxLine(t));
    } else if (kind == "TP") {
        for (const auto &t: taxPrices_) lines.push_back(taxPriceLine(t));
    } else if (kind == "GI") {
        for (const auto &r: receivedMarks_) lines.push_back(receivedLine(r));
    } else if (kind == "TO") {
        for (const auto &t: taxOptions_) lines.push_back(taxOptionLine(t));
    } else if (kind == "FS") {
        for (const auto &s: fundSplits_) lines.push_back(fundSplitLine(s));
    } else if (kind == "MP") {
        for (const auto &p: mappedProfiles_) lines.push_back(p.second);
    } else if (kind == "T") {
        lines.reserve(manualTxs_.size());
        for (const auto &t: manualTxs_) lines.push_back(lineOf(t));
    } else if (kind == "FI") {
        if (fireSet_) lines.push_back(Fire::lineOf(fire_));
    }
    // other collections resolve empty until active
    return lines;
}

std::string BalanceSheet::serialize(const std::tm &asOf, bool withSheetValues) const {
    std::string text;
    // All collections, one line each, in the stored order (later phases
    // append their entries here - the section shape never changes).
    for (const auto &l: liabilities_) {
        if (!text.empty()) text += '\n';
        text += lineOf(l, asOf);
    }
    for (const auto &a: assets_) {
        if (!text.empty()) text += '\n';
        text += assetLine(a);
    }
    for (const auto &g: goals_) {
        if (!text.empty()) text += '\n';
        text += goalLine(g);
    }
    for (const auto &a: priceAlerts_) {
        if (!text.empty()) text += '\n';
        text += alertLine(a);
    }
    for (const auto &t: manualTxs_) {
        if (!text.empty()) text += '\n';
        text += lineOf(t);
    }
    for (const auto &o: overrides_) {
        if (!text.empty()) text += '\n';
        text += overrideLine(o);
    }
    for (const auto &a: aliases_) {
        if (!text.empty()) text += '\n';
        text += aliasLine(a);
    }
    for (const auto &b: budgets_) {
        if (!text.empty()) text += '\n';
        text += budgetLine(b);
    }
    for (const auto &w: watchlist_) {
        if (!text.empty()) text += '\n';
        text += watchLine(w);
    }
    for (const auto &d: deemed_) {
        if (!text.empty()) text += '\n';
        text += deemedLine(d);
    }
    for (const auto &t: foreignTax_) {
        if (!text.empty()) text += '\n';
        text += foreignTaxLine(t);
    }
    for (const auto &t: taxPrices_) {
        if (!text.empty()) text += '\n';
        text += taxPriceLine(t);
    }
    for (const auto &r: receivedMarks_) {
        if (!text.empty()) text += '\n';
        text += receivedLine(r);
    }
    for (const auto &t: taxOptions_) {
        if (!text.empty()) text += '\n';
        text += taxOptionLine(t);
    }
    for (const auto &s: fundSplits_) {
        if (!text.empty()) text += '\n';
        text += fundSplitLine(s);
    }
    for (const auto &p: mappedProfiles_) {
        if (!text.empty()) text += '\n';
        text += p.second;
    }
    if (fireSet_) {
        if (!text.empty()) text += '\n';
        text += Fire::lineOf(fire_);
    }
    for (const auto &[key, level]: budgetLatches_) {
        if (!text.empty()) text += '\n';
        text += "BX;" + key + ";" + std::to_string(level);
    }
    if (withSheetValues) {
        for (const auto &[day, eur]: sheetValues_) {
            if (!text.empty()) text += '\n';
            text += "SV;" + day + ";" + SheetSerde::formatDecimalSigned(eur);
        }
    }
    // The goal latches: emitted ONLY while latched (the fired state is
    // the only non-default state; absence = disarmed).
    for (const auto &entry: goalLatches_) {
        if (!text.empty()) text += '\n';
        text += goalLatchLine(entry.first, entry.second.firedIso);
    }
    return text;
}

namespace {

//! Upsert [line] into [out] by [id] (the alert collection is a vector;
//! the load path keeps the first-seen order and replaces in place).
void upsertAlertById(std::vector<PriceAlert> *out, const std::string &id,
                      const PriceAlert &alert) {
    for (auto &a: *out) {
        if (a.id == id) {
            a = alert;
            return;
        }
    }
    out->push_back(alert);
}

} // namespace

size_t BalanceSheet::parse(const std::string &text) {
    size_t rejected = 0;
    std::vector<Liability> nextLiabilities;
    std::vector<Asset> nextAssets;
    std::vector<Goal> nextGoals;
    std::vector<PriceAlert> nextAlerts;
    std::map<std::string, GoalLatch> nextLatches;
    std::vector<ManualTx> nextManual;
    std::vector<CategoryOverride> nextOverrides;
    std::vector<MerchantAlias> nextAliases;
    std::vector<Budget> nextBudgets;
    std::map<std::string, int> nextBudgetLatches;
    std::vector<WatchItem> nextWatchlist;
    std::vector<DeemedDistribution> nextDeemed;
    std::vector<ForeignTax> nextForeignTax;
    std::vector<TaxPrice> nextTaxPrices;
    std::vector<ReceivedMark> nextReceived;
    std::vector<TaxOption> nextTaxOptions;
    std::vector<FundSplit> nextFundSplits;
    std::vector<std::pair<std::string, std::string>> nextProfiles;
    FireSettings nextFire;
    bool nextFireSet = false;
    std::map<std::string, double> nextSheetValues;
    if (!text.empty()) {
        std::size_t start = 0;
        while (start <= text.size()) {
            std::size_t nl = text.find('\n', start);
            std::string line = text.substr(
                    start, nl == std::string::npos ? std::string::npos : nl - start);
            start = (nl == std::string::npos) ? text.size() + 1 : nl + 1;
            if (line.empty()) continue;
            const std::string kind = line.substr(0, line.find(';'));
            if (kind == "L") {
                std::string id;
                Liability liability;
                if (parseLiabilityLine(line, id, liability)) {
                    nextLiabilities.push_back(std::move(liability));
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "A") {
                std::string id;
                Asset asset;
                if (parseAssetLine(line, id, asset)) {
                    nextAssets.push_back(std::move(asset));
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "G") {
                std::string id;
                Goal goal;
                if (parseGoalLine(line, id, goal)) {
                    nextGoals.push_back(std::move(goal));
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "AL") {
                std::string id;
                PriceAlert alert;
                if (parseAlertLine(line, id, alert)) {
                    upsertAlertById(&nextAlerts, id, alert);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "S") {
                // The retired stock holdings: positions are ISIN wallets
                // now. The line is logged whole, the next save drops it.
                FileLog::w("BalanceSheet", "Retired stock line dropped on load: " + line);
            } else if (kind == "CM" || kind == "MA" || kind == "BG" || kind == "BX") {
                std::string id;
                CategoryOverride o;
                MerchantAlias a;
                Budget b;
                int level = 0;
                if (kind == "CM" && parseOverrideLine(line, id, o)) {
                    nextOverrides.push_back(std::move(o));
                } else if (kind == "MA" && parseAliasLine(line, id, a)) {
                    nextAliases.push_back(std::move(a));
                } else if (kind == "MA" && aliasOfOneKey(line)) {
                    // The two spellings share one key by now: the merge is
                    // built in, the next save drops the line.
                    FileLog::i("BalanceSheet", "Merchant merge of one key dropped on load: " + line);
                } else if (kind == "BG" && parseBudgetLine(line, id, b)) {
                    nextBudgets.push_back(b);
                } else if (kind == "BX" && parseBudgetLatchLine(line, id, level)) {
                    nextBudgetLatches[id] = level;
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "SV") {
                const std::vector<std::string> f = SheetSerde::splitLine(line);
                int y, m, d;
                double eur = 0.0;
                if (f.size() == 3 && SheetSerde::parseDate(f[1], y, m, d) &&
                    SheetSerde::parseDecimal(f[2], eur)) {
                    nextSheetValues[f[1]] = eur;
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "DD") {
                std::string id;
                DeemedDistribution d;
                if (parseDeemedLine(line, id, d)) {
                    nextDeemed.push_back(d);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "FS") {
                std::string id;
                FundSplit s;
                if (parseFundSplitLine(line, id, s)) {
                    nextFundSplits.push_back(s);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "QW") {
                std::string id;
                ForeignTax t;
                if (parseForeignTaxLine(line, id, t)) {
                    nextForeignTax.push_back(t);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "GI") {
                std::string id;
                ReceivedMark r;
                if (parseReceivedLine(line, id, r)) {
                    nextReceived.push_back(r);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "TP") {
                std::string id;
                TaxPrice t;
                if (parseTaxPriceLine(line, id, t)) {
                    nextTaxPrices.push_back(t);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "TO") {
                std::string id;
                TaxOption t;
                if (parseTaxOptionLine(line, id, t)) {
                    nextTaxOptions.push_back(t);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "MP") {
                MappedCsv::Profile profile;
                if (MappedCsv::fromLine(line, profile)) {
                    nextProfiles.emplace_back(profile.id, MappedCsv::toLine(profile));
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "W") {
                std::string id;
                WatchItem w;
                if (parseWatchLine(line, id, w)) {
                    nextWatchlist.push_back(w);
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "T") {
                std::string id;
                ManualTx tx;
                if (parseManualLine(line, id, tx)) {
                    nextManual.push_back(std::move(tx));
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "FI") {
                FireSettings settings;
                if (Fire::parseLine(line, SheetSerde::todayWallClock().tm_year + 1900, settings)) {
                    nextFire = settings;
                    nextFireSet = true;
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "GA") {
                std::string goalId;
                std::string firedIso;
                if (parseGoalLatchLine(line, goalId, firedIso)) {
                    GoalLatch latch;
                    latch.fired = true;
                    latch.firedIso = firedIso;
                    nextLatches[goalId] = latch;
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else {
                ++rejected;
                FileLog::e("BalanceSheet",
                           "Sheet section line rejected on load (skipped): " + line);
            }
        }
    }
    liabilities_ = std::move(nextLiabilities);
    assets_ = std::move(nextAssets);
    goals_ = std::move(nextGoals);
    priceAlerts_ = std::move(nextAlerts);
    goalLatches_ = std::move(nextLatches);
    manualTxs_ = std::move(nextManual);
    overrides_ = std::move(nextOverrides);
    aliases_ = std::move(nextAliases);
    budgets_ = std::move(nextBudgets);
    budgetLatches_ = std::move(nextBudgetLatches);
    sheetValues_ = std::move(nextSheetValues);
    watchlist_ = std::move(nextWatchlist);
    deemed_ = std::move(nextDeemed);
    foreignTax_ = std::move(nextForeignTax);
    taxPrices_ = std::move(nextTaxPrices);
    receivedMarks_ = std::move(nextReceived);
    taxOptions_ = std::move(nextTaxOptions);
    fundSplits_ = std::move(nextFundSplits);
    mappedProfiles_ = std::move(nextProfiles);
    fire_ = nextFire;
    fireSet_ = nextFireSet;
    return rejected;
}

