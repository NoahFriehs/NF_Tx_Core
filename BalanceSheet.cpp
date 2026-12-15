// See BalanceSheet.h for the contract.

#include "BalanceSheet.h"
#include "MappedCsv.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "FileLog.h"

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

