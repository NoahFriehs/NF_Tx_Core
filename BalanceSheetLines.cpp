// The sheet line serde: the kind tokens, one parser and one writer per
// line kind. See BalanceSheet.h for the contract.

#include "BalanceSheet.h"

#include <algorithm>
#include <cctype>
#include <functional>

#include "FlowAnalysis.h"
#include "Util/Ids.h"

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
// BalanceSheet
// ----------------------------------------------------------------------------

namespace {

constexpr size_t kMaxLabelLength = 512;
constexpr size_t kMaxSymbolLength = 16;

bool validLabel(const std::string &label) {
    if (label.empty() || label.size() > kMaxLabelLength) return false;
    // A line break would split the stored line on the next load.
    return std::none_of(label.begin(), label.end(),
                        [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
}

//! A note may be pasted with line breaks; the stored line cannot hold them.
std::string noteOf(const std::string &field) {
    if (field == "-") return "";
    std::string out;
    for (const char c: field) {
        const bool control = static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
        if (!control) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    return out;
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

//! A coin code as an export writes it: like a ticker, lower case too ("stETH").
bool validCoinCode(const std::string &code) {
    std::string upper = code;
    for (char &c: upper) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return validTicker(upper);
}

} // namespace

bool BalanceSheet::parseAssetLine(const std::string &line, std::string &outId,
                                  Asset &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 6 fields (no trailer exists for assets).
    if (f.size() != 7) return false;
    if (f[0] != "A") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    const std::string &label = f[2];
    if (!validLabel(label)) return false;
    AssetCategory category;
    if (!categoryFromToken(f[3], category)) return false;   // the serde IS the validator
    double value = 0.0;
    if (!SheetSerde::parseDecimal(f[4], value) || value < 0.0) return false;
    int y, m, d, h, mi, s;
    if (!SheetSerde::parseTimestamp(f[5], y, m, d, h, mi, s)) return false;
    const std::string note = noteOf(f[6]);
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
    if (!IdUtil::isValidId(outId)) return false;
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
    const std::string note = noteOf(f[7]);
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
    line += SheetSerde::formatEntry(t.amount);
    line += ';';
    line += SheetSerde::formatEntry(t.eur);
    line += ';';
    line += t.note.empty() ? std::string("-") : SheetSerde::escapeField(t.note);
    return line;
}

bool BalanceSheet::parseOverrideLine(const std::string &line, std::string &outId,
                                     CategoryOverride &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "CM") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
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
    if (!IdUtil::isValidId(outId)) return false;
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
    if (!IdUtil::isValidId(f[1])) return false;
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
    if (!IdUtil::isValidId(outId)) return false;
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
    if (f.size() != 4 || f[0] != "MA" || !IdUtil::isValidId(f[1]) || !validLabel(f[2]) || !validLabel(f[3])) return false;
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
    if ((f.size() != 4 && f.size() != 6) || f[0] != "W") return false;
    if (f.size() == 6 && f[4] != "COIN" && f[4] != "STOCK") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    if (!validTicker(f[2])) return false;
    int y, m, d;
    if (!SheetSerde::parseDate(f[3], y, m, d)) return false;
    out = WatchItem();
    out.id = outId;
    out.symbol = f[2];
    out.added = f[3];
    if (f.size() == 6) {
        out.kind = f[4];
        out.name = f[5];
    }
    return true;
}

bool BalanceSheet::parseDeemedLine(const std::string &line, std::string &outId, DeemedDistribution &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if ((f.size() != 5 && f.size() != 6) || f[0] != "DD") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    int year = 0;
    if (!SheetSerde::parseIntIn(f[2], 1900, 2100, year)) return false;
    if (!IdUtil::isIsin(f[3])) return false;
    double eur = 0.0;
    if (!SheetSerde::parseDecimal(f[4], eur) || eur < 0.0) return false;
    int y = 0, m = 0, d = 0;
    if (f.size() == 6 && (!SheetSerde::parseDate(f[5], y, m, d) || y != year)) return false;
    out = DeemedDistribution();
    if (f.size() == 6) out.day = f[5];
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
    if (!IdUtil::isValidId(outId)) return false;
    int year = 0;
    if (!SheetSerde::parseIntIn(f[2], 1900, 2100, year)) return false;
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
    if (!IdUtil::isValidId(outId)) return false;
    if (f[2] != "PX" && f[2] != "FX") return false;
    if (!validCoinCode(f[3])) return false;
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
    return "TP;" + t.id + ";" + t.kind + ";" + t.symbol + ";" + t.day + ";" + SheetSerde::formatEntry(t.eur);
}

bool BalanceSheet::parseBankBalanceLine(const std::string &line, std::string &outId, BankBalance &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 5 || f[0] != "BK") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    if (!validLabel(f[2])) return false;
    int y, m, d;
    if (!SheetSerde::parseDate(f[3], y, m, d)) return false;
    double eur = 0.0;
    if (!SheetSerde::parseDecimal(f[4], eur)) return false;
    out = BankBalance();
    out.id = outId;
    out.account = f[2];
    out.day = f[3];
    out.eur = eur;
    return true;
}

std::string BalanceSheet::bankBalanceLine(const BankBalance &b) {
    return "BK;" + b.id + ";" + SheetSerde::escapeField(b.account) + ";" + b.day + ";" +
           SheetSerde::formatDecimalSigned(b.eur);
}

bool BalanceSheet::parseFlowMarkLine(const std::string &line, std::string &outId, FlowMark &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 5 || f[0] != "FL") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    if (!validLabel(f[2]) || !validLabel(f[3])) return false;
    Flow::Kind kind;
    const bool rejected = f[4] == "NONE";
    if (!rejected && !Flow::kindFromToken(f[4], kind)) return false;
    if (rejected && f[3] != "-") return false;
    out = FlowMark();
    out.id = outId;
    out.bankKey = f[2];
    out.otherKey = f[3] == "-" ? "" : f[3];
    out.kind = f[4];
    return true;
}

std::string BalanceSheet::flowMarkLine(const FlowMark &m) {
    return "FL;" + m.id + ";" + SheetSerde::escapeField(m.bankKey) + ";" +
           (m.otherKey.empty() ? std::string("-") : SheetSerde::escapeField(m.otherKey)) + ";" + m.kind;
}

bool BalanceSheet::parseOwnAccountLine(const std::string &line, std::string &outId, OwnAccount &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if ((f.size() != 4 && f.size() != 5) || f[0] != "OA") return false;
    if (f.size() == 5 && f[4] != "OWN" && f[4] != "INVEST" && f[4] != "CARD" && f[4] != "NONE") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    std::string iban;
    for (char c: f[2]) {
        if (c == ' ') continue;
        if (!std::isalnum(static_cast<unsigned char>(c))) return false;
        iban += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    if (iban.size() < 15 || iban.size() > 34 || !std::isalpha(static_cast<unsigned char>(iban[0])) ||
        !std::isalpha(static_cast<unsigned char>(iban[1])))
        return false;
    if (f[3] != "-" && !validLabel(f[3])) return false;
    out = OwnAccount();
    out.id = outId;
    out.iban = iban;
    out.label = f[3] == "-" ? "" : f[3];
    if (f.size() == 5 && f[4] != "OWN") out.use = f[4];
    return true;
}

//! A plain own account keeps the four fields an older build reads.
std::string BalanceSheet::ownAccountLine(const OwnAccount &a) {
    return "OA;" + a.id + ";" + a.iban + ";" + (a.label.empty() ? std::string("-") : SheetSerde::escapeField(a.label)) +
           (a.use.empty() ? "" : ";" + a.use);
}

bool BalanceSheet::parseDepotNameLine(const std::string &line, std::string &outId, DepotName &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "DP") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId) || !validLabel(f[2]) || !validLabel(f[3]) || f[2] == f[3]) return false;
    if (f[3].find_first_not_of(' ') == std::string::npos) return false;
    out = {outId, f[2], f[3]};
    return true;
}

std::string BalanceSheet::depotNameLine(const DepotName &n) {
    return "DP;" + n.id + ";" + SheetSerde::escapeField(n.depot) + ";" + SheetSerde::escapeField(n.name);
}

bool BalanceSheet::parseReceivedLine(const std::string &line, std::string &outId, ReceivedMark &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 8 || f[0] != "GI") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    if (!validCoinCode(f[2])) return false;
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
    return "GI;" + r.id + ";" + r.coin + ";" + r.minute + ";" + SheetSerde::formatEntry(r.amount) + ";" +
           (r.gift ? "GIFT" : "INCOME") + ";" + (r.basisEur >= 0 ? SheetSerde::formatEntry(r.basisEur) : "-") +
           ";" + (r.acqDay.empty() ? "-" : r.acqDay);
}

bool BalanceSheet::parseTaxOptionLine(const std::string &line, std::string &outId, TaxOption &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if ((f.size() != 3 && f.size() != 4) || f[0] != "TO") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    int year = 0;
    if (!SheetSerde::parseIntIn(f[2], 1900, 2100, year)) return false;
    if (f.size() == 4 && f[3] != "NEUFIRST") return false;
    out = TaxOption();
    out.id = outId;
    out.year = year;
    if (f.size() == 4) out.kind = f[3];
    return true;
}

bool BalanceSheet::parseFundSplitLine(const std::string &line, std::string &outId, FundSplit &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 5 || f[0] != "FS") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
    if (!IdUtil::isIsin(f[2])) return false;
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
        list += key + "=" + SheetSerde::formatEntry(pct);
    }
    return "FS;" + s.id + ";" + s.isin + ";" + s.dimension + ";" + SheetSerde::escapeField(list);
}

std::string BalanceSheet::foreignTaxLine(const ForeignTax &t) {
    return "QW;" + t.id + ";" + std::to_string(t.year) + ";" + SheetSerde::formatEntry(t.eur);
}

std::string BalanceSheet::taxOptionLine(const TaxOption &t) {
    return "TO;" + t.id + ";" + std::to_string(t.year) + (t.kind.empty() ? "" : ";" + t.kind);
}

std::string BalanceSheet::deemedLine(const DeemedDistribution &d) {
    return "DD;" + d.id + ";" + std::to_string(d.year) + ";" + d.isin + ";" + SheetSerde::formatEntry(d.eur) +
           (d.day.empty() ? "" : ";" + d.day);
}

bool BalanceSheet::parseTaxAssetKindLine(const std::string &line, std::string &outId, TaxAssetKind &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "AK") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId) || !IdUtil::isIsin(f[2])) return false;
    if (f[3] != "SHARE" && f[3] != "FUND" && f[3] != "DERIVATIVE") return false;
    out = {outId, f[2], f[3]};
    return true;
}

std::string BalanceSheet::taxAssetKindLine(const TaxAssetKind &k) { return "AK;" + k.id + ";" + k.isin + ";" + k.kind; }

std::string BalanceSheet::watchLine(const WatchItem &w) {
    return "W;" + w.id + ";" + w.symbol + ";" + w.added +
           (w.kind.empty() ? "" : ";" + w.kind + ";" + SheetSerde::escapeField(w.name));
}

std::string BalanceSheet::budgetLine(const Budget &b) {
    return "BG;" + b.id + ";" + spendCategoryToken(b.category) + ";" +
           SheetSerde::formatEntry(b.limitEur);
}

bool BalanceSheet::parseGoalLine(const std::string &line, std::string &outId,
                                 Goal &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 5 fields (no trailer exists for goals - the
    // progress lives in the snapshot, not the line).
    if (f.size() != 6) return false;
    if (f[0] != "G") return false;
    outId = f[1];
    if (!IdUtil::isValidId(outId)) return false;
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
    if (!IdUtil::isValidId(outId)) return false;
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
    if (!IdUtil::isValidId(outGoalId)) return false;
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
    if (!IdUtil::isValidId(outId)) return false;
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

std::string BalanceSheet::liabilityLine(const Liability &l) {
    std::string line = "L;";
    line += l.id;
    line += ';';
    line += SheetSerde::escapeField(l.label);
    line += ';';
    line += SheetSerde::formatEntry(l.principalEur);
    line += ';';
    line += SheetSerde::formatEntry(l.annualRatePct);
    line += ';';
    line += SheetSerde::formatDate(l.startYear, l.startMonth, l.startDay);
    line += ';';
    line += l.hasEndDate
            ? SheetSerde::formatDate(l.endYear, l.endMonth, l.endDay)
            : std::string("-");
    line += ';';
    line += l.monthlyPaymentEur > 0.0
            ? SheetSerde::formatEntry(l.monthlyPaymentEur)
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
    line += SheetSerde::formatEntry(a.valueEur);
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
    line += SheetSerde::formatEntry(a.thresholdEur);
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
    line += SheetSerde::formatEntry(g.targetEur);
    line += ';';
    line += g.hasTargetDate ? g.targetDate : std::string("-");
    line += ';';
    line += metricToken(g.metric);
    return line;
}

std::string BalanceSheet::lineOf(const Goal &g) {
    return goalLine(g);
}
