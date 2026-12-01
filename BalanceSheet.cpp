// See BalanceSheet.h for the contract.

#include "BalanceSheet.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "FileLog.h"

// ----------------------------------------------------------------------------
// serde helpers
// ----------------------------------------------------------------------------

namespace SheetSerde {

std::string escapeField(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c: s) {
        if (c == ';') out += ';';
        out += c;
    }
    return out;
}

std::vector<std::string> splitLine(const std::string &line) {
    std::vector<std::string> fields;
    std::string current;
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == ';') {
            if (i + 1 < line.size() && line[i + 1] == ';') {
                current += ';';   // the escape: a literal ';' inside the field
                i++;
                continue;
            }
            fields.push_back(std::move(current));
            current.clear();
        } else {
            current += line[i];
        }
    }
    fields.push_back(std::move(current));
    return fields;
}

bool parseDecimal(const std::string &s, double &out) {
    if (s.empty()) return false;
    std::size_t pos = 0;
    try {
        out = std::stod(s, &pos);
    } catch (...) {
        return false;
    }
    if (pos != s.size() || !std::isfinite(out)) return false;
    return true;
}

namespace {

int daysInMonth(int year, int month) {
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    int d = days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) d = 29;
    return d;
}

} // namespace

bool parseDate(const std::string &s, int &year, int &month, int &day) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    for (int i: {0, 1, 2, 3, 5, 6, 8, 9}) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    year = std::atoi(s.substr(0, 4).c_str());
    month = std::atoi(s.substr(5, 2).c_str());
    day = std::atoi(s.substr(8, 2).c_str());
    if (year < 1000 || year > 9999) return false;
    if (month < 1 || month > 12) return false;
    if (day < 1 || day > daysInMonth(year, month)) return false;
    return true;
}

std::string formatDate(int year, int month, int day) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
    return std::string(buf);
}

std::string formatDecimal(double v) {
    if (!std::isfinite(v) || v < 0.0) v = 0.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return std::string(buf);
}

std::string formatDecimalSigned(double v) {
    if (!std::isfinite(v)) v = 0.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return std::string(buf);
}

bool parseTimestamp(const std::string &s, int &year, int &month, int &day,
                    int &hour, int &minute, int &second) {
    if (s.size() != 19 || s[4] != '-' || s[7] != '-' || s[10] != 'T' ||
        s[13] != ':' || s[16] != ':')
        return false;
    int y, m, d;
    if (!parseDate(s.substr(0, 10), y, m, d)) return false;
    // The lambda result is a BOOL (not the value: "00" is a valid part).
    auto part = [](const std::string &t, int &out) -> bool {
        if (t[0] < '0' || t[0] > '9' || t[1] < '0' || t[1] > '9') return false;
        out = (t[0] - '0') * 10 + (t[1] - '0');
        return true;
    };
    if (!part(s.substr(11, 2), hour)) return false;
    if (!part(s.substr(14, 2), minute)) return false;
    if (!part(s.substr(17, 2), second)) return false;
    if (hour > 23 || minute > 59 || second > 59) return false;
    year = y;
    month = m;
    day = d;
    return true;
}

std::string formatTimestamp(int year, int month, int day, int hour,
                            int minute, int second) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d", year, month,
                  day, hour, minute, second);
    return std::string(buf);
}

std::tm todayWallClock() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    return tm;
}

} // namespace SheetSerde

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
    if (label.empty()) return false;
    return label.size() <= kMaxLabelLength;
}

//! A market ticker: 1..16 chars of [A-Z0-9.^=-] (Yahoo's vocabulary:
//! "VWCE.DE", "^GSPC", "EURUSD=X", "BRK-B").
bool validStockSymbol(const std::string &symbol) {
    if (symbol.empty() || symbol.size() > kMaxSymbolLength) return false;
    for (char c: symbol) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '^' || c == '=' || c == '-';
        if (!ok) return false;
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

bool BalanceSheet::parseStockLine(const std::string &line, std::string &outId,
                                  StockHolding &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    // Set form: kind + 6 fields; the list form appends ;val;<value|->
    // (core-computed, ignored here so a list line round-trips).
    if (f.size() != 7 && !(f.size() == 9 && f[7] == "val")) return false;
    if (f[0] != "S") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (!validStockSymbol(f[2])) return false;
    const std::string label = f[3] == "-" ? std::string() : f[3];
    if (label.size() > kMaxLabelLength) return false;
    double quantity = 0.0;
    if (!SheetSerde::parseDecimal(f[4], quantity) || quantity <= 0.0) return false;

    out = StockHolding();
    out.id = outId;
    out.symbol = f[2];
    out.label = label;
    out.quantity = quantity;
    if (f[5] != "-") {
        double cost = 0.0;
        if (!SheetSerde::parseDecimal(f[5], cost) || cost < 0.0) return false;
        out.hasCost = true;
        out.costEur = cost;
    }
    if (f[6] != "-") {
        int y, m, d;
        if (!SheetSerde::parseDate(f[6], y, m, d)) return false;
        out.hasSince = true;
        out.since = f[6];   // the validated form, stored verbatim
    }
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

bool BalanceSheet::parseWatchLine(const std::string &line, std::string &outId, WatchItem &out) {
    const std::vector<std::string> f = SheetSerde::splitLine(line);
    if (f.size() != 4 || f[0] != "W") return false;
    outId = f[1];
    if (!validId(outId)) return false;
    if (!validStockSymbol(f[2])) return false;
    int y, m, d;
    if (!SheetSerde::parseDate(f[3], y, m, d)) return false;
    out = WatchItem();
    out.id = outId;
    out.symbol = f[2];
    out.added = f[3];
    return true;
}

std::string BalanceSheet::watchLine(const WatchItem &w) {
    return "W;" + w.id + ";" + w.symbol + ";" + w.added;
}

std::string BalanceSheet::budgetLine(const Budget &b) {
    return "BG;" + b.id + ";" + spendCategoryToken(b.category) + ";" +
           SheetSerde::formatDecimal(b.limitEur);
}

std::map<std::string, SpendCategory> BalanceSheet::overrideMap() const {
    std::map<std::string, SpendCategory> map;
    for (const auto &o: overrides_) map[Spending::merchantKey(o.merchant)] = o.category;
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
    if (kind == "S") {
        std::string id;
        StockHolding holding;
        if (!parseStockLine(line, id, holding)) {
            FileLog::w("BalanceSheet", "setLine rejected a stock line (shape/fields failed validation)");
            return false;
        }
        auto it = std::find_if(stockHoldings_.begin(), stockHoldings_.end(),
                               [&](const StockHolding &h) { return h.id == id; });
        if (it != stockHoldings_.end()) {
            *it = std::move(holding);   // upsert: replace in place, keep the position
        } else {
            stockHoldings_.push_back(std::move(holding));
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
    // The two-char kinds first ("CM", "BG"); no single-char kind starts
    // with 'C' or 'B'.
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
    if (kindId[0] == 'S') {
        auto it = std::find_if(stockHoldings_.begin(), stockHoldings_.end(),
                               [&](const StockHolding &h) { return h.id == id; });
        if (it == stockHoldings_.end()) return false;
        stockHoldings_.erase(it);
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

std::string BalanceSheet::liabilityLine(const Liability &l, const std::tm &asOf) {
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
    std::string line = liabilityLine(l, asOf);
    line += ";bal;";
    line += SheetSerde::formatDecimal(l.balanceAsOf(asOf));
    return line;
}

std::string BalanceSheet::lineOf(const Liability &l) {
    return liabilityLine(l, SheetSerde::todayWallClock());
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

std::string BalanceSheet::stockLine(const StockHolding &h, bool withValue) const {
    std::string line = "S;";
    line += h.id;
    line += ';';
    line += h.symbol;
    line += ';';
    line += h.label.empty() ? std::string("-") : SheetSerde::escapeField(h.label);
    line += ';';
    line += SheetSerde::formatDecimal(h.quantity);
    line += ';';
    line += h.hasCost ? SheetSerde::formatDecimal(h.costEur) : std::string("-");
    line += ';';
    line += h.hasSince ? h.since : std::string("-");
    if (withValue) {
        double price;
        line += ";val;";
        line += stockPrice(h.symbol, price)
                ? SheetSerde::formatDecimal(h.quantity * price)
                : std::string("-");
    }
    return line;
}

std::string BalanceSheet::lineOf(const StockHolding &h) {
    return BalanceSheet().stockLine(h, false);
}

void BalanceSheet::setStockPrices(const std::map<std::string, double> &prices) {
    stockPrices_.clear();
    for (const auto &entry: prices) {
        if (std::isfinite(entry.second) && entry.second > 0.0) {
            stockPrices_.emplace(entry.first, entry.second);
        }
    }
}

bool BalanceSheet::stockPrice(const std::string &symbol, double &out) const {
    auto it = stockPrices_.find(symbol);
    if (it == stockPrices_.end()) return false;
    out = it->second;
    return true;
}

double BalanceSheet::stocksTotal(size_t &unpricedOut) const {
    unpricedOut = 0;
    double total = 0.0;
    for (const auto &h: stockHoldings_) {
        double price;
        if (stockPrice(h.symbol, price)) {
            total += h.quantity * price;
        } else {
            ++unpricedOut;
        }
    }
    return total;
}

double BalanceSheet::netWorth(double trackedAssetsEur, const std::tm &asOf) const {
    double liabilities = 0.0;
    for (const auto &l: liabilities_) liabilities += l.balanceAsOf(asOf);
    size_t unpriced = 0;
    return trackedAssetsEur + assetsTotal() + stocksTotal(unpriced) - liabilities;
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
    } else if (kind == "S") {
        lines.reserve(stockHoldings_.size());
        for (const auto &h: stockHoldings_) lines.push_back(stockLine(h, true));
    } else if (kind == "CM") {
        for (const auto &o: overrides_) lines.push_back(overrideLine(o));
    } else if (kind == "BG") {
        for (const auto &b: budgets_) lines.push_back(budgetLine(b));
    } else if (kind == "W") {
        for (const auto &w: watchlist_) lines.push_back(watchLine(w));
    } else if (kind == "T") {
        lines.reserve(manualTxs_.size());
        for (const auto &t: manualTxs_) lines.push_back(lineOf(t));
    } else if (kind == "FI") {
        if (fireSet_) lines.push_back(Fire::lineOf(fire_));
    }
    // other collections resolve empty until active
    return lines;
}

std::string BalanceSheet::serialize(const std::tm &asOf) const {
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
    for (const auto &h: stockHoldings_) {
        if (!text.empty()) text += '\n';
        text += stockLine(h, true);
    }
    for (const auto &t: manualTxs_) {
        if (!text.empty()) text += '\n';
        text += lineOf(t);
    }
    for (const auto &o: overrides_) {
        if (!text.empty()) text += '\n';
        text += overrideLine(o);
    }
    for (const auto &b: budgets_) {
        if (!text.empty()) text += '\n';
        text += budgetLine(b);
    }
    for (const auto &w: watchlist_) {
        if (!text.empty()) text += '\n';
        text += watchLine(w);
    }
    if (fireSet_) {
        if (!text.empty()) text += '\n';
        text += Fire::lineOf(fire_);
    }
    for (const auto &[key, level]: budgetLatches_) {
        if (!text.empty()) text += '\n';
        text += "BX;" + key + ";" + std::to_string(level);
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
    std::vector<StockHolding> nextStocks;
    std::vector<ManualTx> nextManual;
    std::vector<CategoryOverride> nextOverrides;
    std::vector<Budget> nextBudgets;
    std::map<std::string, int> nextBudgetLatches;
    std::vector<WatchItem> nextWatchlist;
    FireSettings nextFire;
    bool nextFireSet = false;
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
                std::string id;
                StockHolding holding;
                if (parseStockLine(line, id, holding)) {
                    nextStocks.push_back(std::move(holding));
                } else {
                    ++rejected;
                    FileLog::e("BalanceSheet",
                               "Sheet section line rejected on load (skipped): " + line);
                }
            } else if (kind == "CM" || kind == "BG" || kind == "BX") {
                std::string id;
                CategoryOverride o;
                Budget b;
                int level = 0;
                if (kind == "CM" && parseOverrideLine(line, id, o)) {
                    nextOverrides.push_back(std::move(o));
                } else if (kind == "BG" && parseBudgetLine(line, id, b)) {
                    nextBudgets.push_back(b);
                } else if (kind == "BX" && parseBudgetLatchLine(line, id, level)) {
                    nextBudgetLatches[id] = level;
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
    stockHoldings_ = std::move(nextStocks);
    manualTxs_ = std::move(nextManual);
    overrides_ = std::move(nextOverrides);
    budgets_ = std::move(nextBudgets);
    budgetLatches_ = std::move(nextBudgetLatches);
    watchlist_ = std::move(nextWatchlist);
    fire_ = nextFire;
    fireSet_ = nextFireSet;
    return rejected;
}

double BalanceSheet::assetsTotal() const {
    double total = 0.0;
    for (const auto &a: assets_) total += a.valueEur;
    return total;
}

std::vector<std::string> BalanceSheet::alertCheck(
        double trackedAssetsEur,
        const std::function<bool(const std::string &, double &)> &currentPrice,
        const std::tm &asOf, bool &stateChangedOut) {
    stateChangedOut = false;
    std::vector<std::string> fired;
    const std::string firedIso = SheetSerde::formatTimestamp(
            asOf.tm_year + 1900, asOf.tm_mon + 1, asOf.tm_mday,
            asOf.tm_hour, asOf.tm_min, asOf.tm_sec);

    // -- The price alerts: the latched crossing automaton
    for (auto &alert: priceAlerts_) {
        double price;
        // A symbol the core no longer holds has NO current price: skip
        // the alert ENTIRELY (untouched - no fire, no disarm, no
        // invented "last price"); the user deletes such an alert.
        if (!currentPrice(alert.symbol, price)) continue;
        // Strict comparisons: sitting exactly ON the threshold is
        // neither above nor below (no fire, no disarm).
        const bool cond = alert.direction == AlertDirection::Above
                                     ? price > alert.thresholdEur
                                     : price < alert.thresholdEur;
        if (!cond) {
            if (alert.fired) {
                // The disarm is STATE, too (it persists, so the next
                // re-crossing fires exactly once more).
                alert.fired = false;
                alert.firedIso.clear();
                stateChangedOut = true;
            }
        } else if (!alert.fired) {
            alert.fired = true;
            alert.firedIso = firedIso;
            stateChangedOut = true;
            std::string line = "FIRED;PRICE;";
            line += alert.id;
            line += ';';
            line += alert.symbol;
            line += ';';
            line += directionToken(alert.direction);
            line += ';';
            line += SheetSerde::formatDecimal(alert.thresholdEur);
            line += ';';
            line += SheetSerde::formatDecimal(price);
            fired.push_back(std::move(line));
        }
    }

    // -- The goal-achieved: the snapshot's GP condition over the SAME
    //    values (never a recomputation)
    const double net = netWorth(trackedAssetsEur, asOf);
    for (const auto &goal: goals_) {
        const double current =
                goal.metric == GoalMetric::NetWorth ? net : trackedAssetsEur;
        // The crossing: progress >= 1 <=> current >= target with a
        // non-degenerate target (the core never divides, and a
        // degenerate target has no crossing and no latch).
        const bool cond = goal.targetEur > 0.0 && current >= goal.targetEur;
        auto it = goalLatches_.find(goal.id);
        if (!cond) {
            // A goal can swing: dropping below the target re-arms the
            // latch automatically (no user edit needed).
            if (it != goalLatches_.end()) {
                goalLatches_.erase(it);
                stateChangedOut = true;
            }
        } else if (it == goalLatches_.end()) {
            GoalLatch latch;
            latch.fired = true;
            latch.firedIso = firedIso;
            goalLatches_.emplace(goal.id, latch);
            stateChangedOut = true;
            std::string line = "FIRED;GOAL;";
            line += goal.id;
            line += ';';
            line += SheetSerde::escapeField(goal.label);
            line += ';';
            line += metricToken(goal.metric);
            line += ';';
            line += SheetSerde::formatDecimalSigned(current);
            line += ';';
            line += SheetSerde::formatDecimal(goal.targetEur);
            fired.push_back(std::move(line));
        }
        // else: latched and still true - silent (the latch is state).
    }

    // Defensively prune latches of goals that no longer exist (an
    // orphan GA line can only come from a hand-edited store).
    for (auto lt = goalLatches_.begin(); lt != goalLatches_.end();) {
        const bool goalExists = std::any_of(
                goals_.begin(), goals_.end(),
                [&](const Goal &g) { return g.id == lt->first; });
        if (!goalExists) {
            lt = goalLatches_.erase(lt);
            stateChangedOut = true;
        } else {
            ++lt;
        }
    }
    return fired;
}

std::vector<std::string> BalanceSheet::snapshot(double trackedAssetsEur,
                                                const std::tm &asOf) const {
    const double nonFinancial = assetsTotal();
    double liabilities = 0.0;
    for (const auto &l: liabilities_) liabilities += l.balanceAsOf(asOf);
    // SIGNED fields: the TRACKED value (a negative EUR buffer or a
    // negative wallet can make it negative) and the NET (debts above
    // assets). Never clamped, unlike the non-negative line fields (the
    // asset sum and the liability sum are sums of non-negative values).
    size_t unpricedStocks = 0;
    const double stocks = stocksTotal(unpricedStocks);
    const double net = netWorth(trackedAssetsEur, asOf);
    std::string line = "NW;";
    line += SheetSerde::formatDecimalSigned(trackedAssetsEur);
    line += ';';
    line += SheetSerde::formatDecimal(nonFinancial);
    line += ';';
    line += SheetSerde::formatDecimal(liabilities);
    line += ';';
    line += SheetSerde::formatDecimalSigned(net);
    line += ';';
    line += SheetSerde::formatDecimal(stocks);
    line += ';';
    line += std::to_string(unpricedStocks);
    std::vector<std::string> lines;
    lines.push_back(line);
    // One GP line per goal, AFTER the NW line (kinds dispatch, positions
    // are owned by the caller's iteration, never the index).
    for (const auto &g: goals_) {
        // The metric's value from the SAME pass - no recomputation:
        // NET_WORTH reads the net field, ASSETS the tracked field.
        const double current =
                g.metric == GoalMetric::NetWorth ? net : trackedAssetsEur;
        std::string goalLine = "GP;";
        goalLine += g.id;
        goalLine += ';';
        goalLine += SheetSerde::formatDecimalSigned(current);
        goalLine += ';';
        goalLine += SheetSerde::formatDecimal(g.targetEur);
        goalLine += ';';
        if (g.targetEur > 0.0) {
            const double progress = current / g.targetEur;
            goalLine += SheetSerde::formatDecimalSigned(progress);
            goalLine += ';';
            // The crossing: progress >= 1. A degenerate target (<= 0)
            // never crosses - the marker stands, the core never divides.
            goalLine += progress >= 1.0 ? std::string("reached")
                                        : std::string("-");
        } else {
            // progress marker + reached marker: no crossing on a
            // degenerate target.
            goalLine += "-;-";
        }
        lines.push_back(goalLine);
    }
    return lines;
}
