// See BalanceSheet.h for the contract.

#include "BalanceSheet.h"
#include "MappedCsv.h"

#include <sstream>
#include <set>
#include <charconv>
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

std::vector<std::string> BalanceSheet::overrideIdsOf(const std::string &merchant) const {
    const auto aliases = aliasMap();
    const auto groupOf = [&](const std::string &name) {
        const std::string key = Spending::merchantKey(name);
        const auto group = aliases.find(key);
        return group == aliases.end() ? key : group->second;
    };
    const std::string wanted = groupOf(merchant);
    std::vector<std::string> ids;
    for (const auto &o: overrides_)
        if (groupOf(o.merchant) == wanted) ids.push_back(o.id);
    return ids;
}

int BalanceSheet::budgetLatch(const std::string &budgetId, const std::string &month) const {
    const auto it = budgetLatches_.find(budgetId + ";" + month);
    return it == budgetLatches_.end() ? 0 : it->second;
}

void BalanceSheet::setBudgetLatch(const std::string &budgetId, const std::string &month, int level) {
    budgetLatches_[budgetId + ";" + month] = level;
}

std::string BalanceSheet::raiseLatch(const std::string &creditor, const std::string &mandate) const {
    const auto it = raiseLatches_.find({creditor, mandate});
    return it == raiseLatches_.end() ? std::string() : it->second;
}

std::map<std::string, std::string> BalanceSheet::depotNameMap() const {
    std::map<std::string, std::string> out;
    for (const auto &n: depotNames_) out[n.depot] = n.name;
    return out;
}

bool BalanceSheet::addFoundAccount(const std::string &account, const std::string &depot) {
    // An IBAN has 15 characters or more; fewer than 11 digits could end a stranger's.
    const bool plain = std::all_of(account.begin(), account.end(), [](unsigned char c) { return std::isalnum(c); });
    if (!plain || account.size() < 11 || account.size() > 34 || depot.empty()) return false;
    return foundAccounts_.emplace(account, depot).second;
}

void BalanceSheet::setRaiseLatch(const std::string &creditor, const std::string &mandate, const std::string &day) {
    raiseLatches_[{creditor, mandate}] = day;
}

void BalanceSheet::dropBudgetLatches(const std::string &budgetId) {
    for (auto it = budgetLatches_.begin(); it != budgetLatches_.end();) {
        if (it->first.substr(0, it->first.find(';')) == budgetId) it = budgetLatches_.erase(it);
        else ++it;
    }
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


namespace {

//! Replaces the entry with [id] in place (keeping its position) or appends it.
template<typename T>
void upsertById(std::vector<T> &items, const std::string &id, T item) {
    auto it = std::find_if(items.begin(), items.end(), [&](const T &x) { return x.id == id; });
    if (it != items.end()) {
        *it = std::move(item);
    } else {
        items.push_back(std::move(item));
    }
}

//! One user edit of an id-keyed kind: parse, then upsert; [reject] is logged on a bad line.
template<typename T>
bool upsertLine(const std::string &line, std::vector<T> &items,
                bool (*parse)(const std::string &, std::string &, T &), const char *reject) {
    std::string id;
    T item;
    if (!parse(line, id, item)) {
        FileLog::w("BalanceSheet", reject);
        return false;
    }
    upsertById(items, id, std::move(item));
    return true;
}

//! One stored line of an id-keyed kind on load: parse, then append in stored order.
template<typename T>
bool appendLine(const std::string &line, std::vector<T> &items,
                bool (*parse)(const std::string &, std::string &, T &)) {
    std::string id;
    T item;
    if (!parse(line, id, item)) return false;
    items.push_back(std::move(item));
    return true;
}

} // namespace

void BalanceSheet::renameBankAccount(const std::string &from, const std::string &to) {
    for (BankBalance &b: bankBalances_) if (b.account == from) b.account = to;
}

namespace {

//! "<kind>;<id>" of an entry's line; the FIRE settings are one entry without an id.
std::string entryKey(const std::string &line) {
    const size_t kindEnd = line.find(';');
    if (kindEnd == std::string::npos) return "";
    const std::string kind = line.substr(0, kindEnd);
    return kind == "FI" ? "FI;-" : line.substr(0, line.find(';', kindEnd + 1));
}

} // namespace

int64_t BalanceSheet::changedAt(const std::string &line) const {
    const auto it = changedAt_.find(entryKey(line));
    return it == changedAt_.end() ? 0 : it->second;
}

std::vector<std::string> BalanceSheet::merchantKeyLines() const {
    const auto key = [](const std::string &merchant) { return ";" + SheetSerde::escapeField(Spending::merchantKey(merchant)); };
    std::vector<std::string> out;
    for (const auto &o: overrides_) out.push_back("MK;CM;" + o.id + key(o.merchant));
    for (const auto &a: aliases_) out.push_back("MK;MA;" + a.id + key(a.from) + key(a.to));
    return out;
}

bool BalanceSheet::noteUnwanted(const std::string &kind, const std::string &key, int64_t ms) {
    const auto word = [](const std::string &s) {
        return !s.empty() && s.size() <= 64 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '-'; });
    };
    if (!word(kind) || !word(key) || ms <= 0) return false;
    int64_t &at = unwanted_[kind + ";" + key];
    at = std::max(at, ms);
    return true;
}

void BalanceSheet::setChangedAt(const std::string &line, int64_t ms) {
    if (ms > 0) changedAt_[entryKey(line)] = ms;
    else changedAt_.erase(entryKey(line));
}

std::string BalanceSheet::storedLine(const std::string &line, const std::tm &asOf) const {
    const std::string key = entryKey(line);
    for (const auto &stored: listLines(line.substr(0, line.find(';')), asOf))
        if (entryKey(stored) == key) return stored;
    return "";
}

bool BalanceSheet::setLine(const std::string &line) {
    const std::string kind = line.substr(0, line.find(';'));
    if (kind == "L") {
        return upsertLine(line, liabilities_, &parseLiabilityLine,
                          "setLine rejected a line (shape/fields failed validation)");
    }
    if (kind == "A") {
        return upsertLine(line, assets_, &parseAssetLine,
                          "setLine rejected an asset line (shape/fields failed validation)");
    }
    if (kind == "G") {
        return upsertLine(line, goals_, &parseGoalLine,
                          "setLine rejected a goal line (shape/fields failed validation)");
    }
    // An edited alert re-arms: the UI builds it with fired = false.
    if (kind == "AL") {
        return upsertLine(line, priceAlerts_, &parseAlertLine,
                          "setLine rejected an alert line (shape/fields failed validation)");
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
        upsertById(overrides_, id, std::move(o));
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
        const std::vector<Budget> before = budgets_;
        if (!upsertLine(line, budgets_, &parseBudgetLine, "setLine rejected a budget line")) return false;
        // Another limit or category is another budget to watch: it notifies again.
        for (const auto &old: before) {
            const auto now = std::find_if(budgets_.begin(), budgets_.end(), [&](const Budget &b) { return b.id == old.id; });
            if (now != budgets_.end() && (now->limitEur != old.limitEur || now->category != old.category))
                dropBudgetLatches(old.id);
        }
        return true;
    }
    if (kind == "FS") return upsertLine(line, fundSplits_, &parseFundSplitLine, "setLine rejected a fund split line");
    if (kind == "GI") {
        return upsertLine(line, receivedMarks_, &parseReceivedLine, "setLine rejected a received-transfer line");
    }
    if (kind == "TP") return upsertLine(line, taxPrices_, &parseTaxPriceLine, "setLine rejected a tax price line");
    if (kind == "BK") {
        if (!upsertLine(line, bankBalances_, &parseBankBalanceLine, "setLine rejected a bank balance line")) return false;
        // One entry per account: a renamed one kept the id of its old name.
        std::string id;
        BankBalance entry;
        parseBankBalanceLine(line, id, entry);
        std::erase_if(bankBalances_, [&](const BankBalance &b) { return b.account == entry.account && b.id != id; });
        return true;
    }
    if (kind == "FL") {
        std::string id;
        FlowMark m;
        if (!parseFlowMarkLine(line, id, m)) {
            FileLog::w("BalanceSheet", "setLine rejected a cash-flow ruling line");
            return false;
        }
        // One ruling per bank row: a new one replaces the old whatever its id.
        flowMarks_.erase(std::remove_if(flowMarks_.begin(), flowMarks_.end(),
                                        [&](const FlowMark &x) { return x.id != id && x.bankKey == m.bankKey; }),
                         flowMarks_.end());
        upsertById(flowMarks_, id, std::move(m));
        return true;
    }
    if (kind == "DP") {
        std::string id;
        DepotName n;
        if (!parseDepotNameLine(line, id, n)) {
            FileLog::w("BalanceSheet", "setLine rejected a depot name line");
            return false;
        }
        // One name per depot, whatever its id.
        depotNames_.erase(std::remove_if(depotNames_.begin(), depotNames_.end(),
                                         [&](const DepotName &x) { return x.id != id && x.depot == n.depot; }),
                          depotNames_.end());
        upsertById(depotNames_, id, std::move(n));
        return true;
    }
    if (kind == "OA") {
        if (!upsertLine(line, ownAccounts_, &parseOwnAccountLine, "setLine rejected an own account line")) return false;
        // One answer per account: an edited one kept the id of its old IBAN.
        std::string id;
        OwnAccount entry;
        parseOwnAccountLine(line, id, entry);
        std::erase_if(ownAccounts_, [&](const OwnAccount &a) { return a.iban == entry.iban && a.id != id; });
        return true;
    }
    if (kind == "QW") return upsertLine(line, foreignTax_, &parseForeignTaxLine, "setLine rejected a foreign tax line");
    if (kind == "TO") return upsertLine(line, taxOptions_, &parseTaxOptionLine, "setLine rejected a tax option line");
    if (kind == "AK")
        return upsertLine(line, taxAssetKinds_, &parseTaxAssetKindLine, "setLine rejected a tax asset kind line");
    if (kind == "DD") {
        return upsertLine(line, deemed_, &parseDeemedLine, "setLine rejected a deemed distribution line");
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
    if (kind == "W") return upsertLine(line, watchlist_, &parseWatchLine, "setLine rejected a watchlist line");
    if (kind == "T") {
        return upsertLine(line, manualTxs_, &parseManualLine,
                          "setLine rejected a manual line (shape/fields failed validation)");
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
    if (kindId.size() > 2 && kindId.compare(0, 2, "BK") == 0) {
        const std::string bid = kindId.substr(2);
        auto it = std::find_if(bankBalances_.begin(), bankBalances_.end(),
                               [&](const BankBalance &x) { return x.id == bid; });
        if (it == bankBalances_.end()) return false;
        bankBalances_.erase(it);
        return true;
    }
    if (kindId.size() > 2 && kindId.compare(0, 2, "DP") == 0) {
        const std::string did = kindId.substr(2);
        auto it = std::find_if(depotNames_.begin(), depotNames_.end(), [&](const DepotName &x) { return x.id == did; });
        if (it == depotNames_.end()) return false;
        depotNames_.erase(it);
        return true;
    }
    // No single-char kind starts with 'O'.
    if (kindId.size() > 2 && kindId.compare(0, 2, "OA") == 0) {
        const std::string oid = kindId.substr(2);
        auto it = std::find_if(ownAccounts_.begin(), ownAccounts_.end(),
                               [&](const OwnAccount &x) { return x.id == oid; });
        if (it == ownAccounts_.end()) return false;
        ownAccounts_.erase(it);
        return true;
    }
    // "FL" (no single-char kind starts with 'F').
    if (kindId.size() > 2 && kindId.compare(0, 2, "FL") == 0) {
        const std::string fid = kindId.substr(2);
        auto it = std::find_if(flowMarks_.begin(), flowMarks_.end(),
                               [&](const FlowMark &x) { return x.id == fid; });
        if (it == flowMarks_.end()) return false;
        flowMarks_.erase(it);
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
    if (kindId.size() > 2 && kindId.compare(0, 2, "AK") == 0) {
        const std::string kid = kindId.substr(2);
        auto it = std::find_if(taxAssetKinds_.begin(), taxAssetKinds_.end(),
                               [&](const TaxAssetKind &x) { return x.id == kid; });
        if (it == taxAssetKinds_.end()) return false;
        taxAssetKinds_.erase(it);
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
        dropBudgetLatches(bid);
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
    } else if (kind == "BK") {
        for (const auto &b: bankBalances_) lines.push_back(bankBalanceLine(b));
    } else if (kind == "FL") {
        for (const auto &m: flowMarks_) lines.push_back(flowMarkLine(m));
    } else if (kind == "DP") {
        for (const auto &n: depotNames_) lines.push_back(depotNameLine(n));
    } else if (kind == "OA") {
        for (const auto &o: ownAccounts_) lines.push_back(ownAccountLine(o));
    } else if (kind == "GI") {
        for (const auto &r: receivedMarks_) lines.push_back(receivedLine(r));
    } else if (kind == "TO") {
        for (const auto &t: taxOptions_) lines.push_back(taxOptionLine(t));
    } else if (kind == "AK") {
        for (const auto &k: taxAssetKinds_) lines.push_back(taxAssetKindLine(k));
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
    for (const auto &b: bankBalances_) {
        if (!text.empty()) text += '\n';
        text += bankBalanceLine(b);
    }
    for (const auto &m: flowMarks_) {
        if (!text.empty()) text += '\n';
        text += flowMarkLine(m);
    }
    for (const auto &n: depotNames_) {
        if (!text.empty()) text += '\n';
        text += depotNameLine(n);
    }
    for (const auto &o: ownAccounts_) {
        if (!text.empty()) text += '\n';
        text += ownAccountLine(o);
    }
    for (const auto &r: receivedMarks_) {
        if (!text.empty()) text += '\n';
        text += receivedLine(r);
    }
    for (const auto &t: taxOptions_) {
        if (!text.empty()) text += '\n';
        text += taxOptionLine(t);
    }
    for (const auto &k: taxAssetKinds_) {
        if (!text.empty()) text += '\n';
        text += taxAssetKindLine(k);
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
    for (const auto &[account, depot]: foundAccounts_) {
        if (!text.empty()) text += '\n';
        text += "XA;" + account + ";" + SheetSerde::escapeField(depot);
    }
    if (withSheetValues) {
        for (const auto &[key, day]: raiseLatches_) {
            if (!text.empty()) text += '\n';
            text += "RX;" + (key.first.empty() ? "-" : SheetSerde::escapeField(key.first)) + ";" + SheetSerde::escapeField(key.second) + ";" + day;
        }
        for (const auto &[day, eur]: sheetValues_) {
            if (!text.empty()) text += '\n';
            text += "SV;" + day + ";" + SheetSerde::formatDecimalSigned(eur);
        }
    }
    if (withSheetValues && !changedAt_.empty()) {
        // Only of entries that are there: one can go with another's edit.
        std::set<std::string> there;
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);) there.insert(entryKey(line));
        for (const auto &[key, ms]: changedAt_)
            if (there.count(key) > 0) text += "\nCT;" + key + ";" + std::to_string(ms);
    }
    if (withSheetValues) {
        for (const auto &[key, ms]: unwanted_) {
            if (!text.empty()) text += '\n';
            text += "NW;" + key + ";" + std::to_string(ms);
        }
    }
    for (const auto &line: laterLines_) {
        if (!text.empty()) text += '\n';
        text += line;
    }
    // The goal latches: emitted ONLY while latched (the fired state is
    // the only non-default state; absence = disarmed).
    for (const auto &entry: goalLatches_) {
        if (!text.empty()) text += '\n';
        text += goalLatchLine(entry.first, entry.second.firedIso);
    }
    return text;
}

size_t BalanceSheet::parse(const std::string &text) {
    // Loaded into a fresh sheet and swapped in whole: the stored text
    // replaces every section, including the ones it no longer holds.
    BalanceSheet next;
    size_t rejected = 0;
    std::size_t start = 0;
    while (!text.empty() && start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        const std::string line = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        start = (nl == std::string::npos) ? text.size() + 1 : nl + 1;
        if (line.empty() || next.loadLine(line)) continue;
        ++rejected;
        FileLog::e("BalanceSheet", "Sheet section line rejected on load (skipped): " + line);
    }
    *this = std::move(next);
    return rejected;
}

bool BalanceSheet::loadLine(const std::string &line) {
    const std::string kind = line.substr(0, line.find(';'));
    if (kind == "L") return appendLine(line, liabilities_, &parseLiabilityLine);
    if (kind == "A") return appendLine(line, assets_, &parseAssetLine);
    if (kind == "G") return appendLine(line, goals_, &parseGoalLine);
    if (kind == "AL") {
        // A repeated alert id replaces the earlier line in place.
        std::string id;
        PriceAlert alert;
        if (!parseAlertLine(line, id, alert)) return false;
        upsertById(priceAlerts_, id, std::move(alert));
        return true;
    }
    if (kind == "S") {
        // The retired stock holdings: positions are ISIN wallets
        // now. The line is logged whole, the next save drops it.
        FileLog::w("BalanceSheet", "Retired stock line dropped on load: " + line);
        return true;
    }
    if (kind == "CM") return appendLine(line, overrides_, &parseOverrideLine);
    if (kind == "MA") {
        if (appendLine(line, aliases_, &parseAliasLine)) return true;
        if (!aliasOfOneKey(line)) return false;
        // The two spellings share one key by now: the merge is
        // built in, the next save drops the line.
        FileLog::i("BalanceSheet", "Merchant merge of one key dropped on load: " + line);
        return true;
    }
    if (kind == "BG") return appendLine(line, budgets_, &parseBudgetLine);
    if (kind == "BX") {
        std::string id;
        int level = 0;
        if (!parseBudgetLatchLine(line, id, level)) return false;
        budgetLatches_[id] = level;
        return true;
    }
    if (kind == "RX") {
        const std::vector<std::string> f = SheetSerde::splitLine(line);
        int y, m, d;
        if (f.size() != 4 || f[2].empty() || !SheetSerde::parseDate(f[3], y, m, d)) return false;
        raiseLatches_[{f[1] == "-" ? std::string() : f[1], f[2]}] = f[3];
        return true;
    }
    if (kind == "CT") {
        // CT;<kind>;<id>;<epoch ms>
        const size_t last = line.rfind(';');
        int64_t ms = 0;
        const char *end = line.data() + line.size();
        if (last <= 5 || std::count(line.begin(), line.end(), ';') != 3) return false;
        const auto read = std::from_chars(line.data() + last + 1, end, ms);
        if (read.ec != std::errc() || read.ptr != end || ms <= 0) return false;
        changedAt_[line.substr(3, last - 3)] = ms;
        return true;
    }
    if (kind == "NW") {
        const std::vector<std::string> f = SheetSerde::splitLine(line);
        int64_t ms = 0;
        if (f.size() != 4) return false;
        const auto read = std::from_chars(f[3].data(), f[3].data() + f[3].size(), ms);
        return read.ec == std::errc() && read.ptr == f[3].data() + f[3].size() && noteUnwanted(f[1], f[2], ms);
    }
    if (kind == "XA") {
        const std::vector<std::string> f = SheetSerde::splitLine(line);
        return f.size() == 3 && addFoundAccount(f[1], f[2]);
    }
    if (kind == "SV") {
        const std::vector<std::string> f = SheetSerde::splitLine(line);
        int y, m, d;
        double eur = 0.0;
        if (f.size() != 3 || !SheetSerde::parseDate(f[1], y, m, d) || !SheetSerde::parseDecimal(f[2], eur)) {
            return false;
        }
        sheetValues_[f[1]] = eur;
        return true;
    }
    if (kind == "DD") return appendLine(line, deemed_, &parseDeemedLine);
    if (kind == "FS") return appendLine(line, fundSplits_, &parseFundSplitLine);
    if (kind == "QW") return appendLine(line, foreignTax_, &parseForeignTaxLine);
    if (kind == "GI") return appendLine(line, receivedMarks_, &parseReceivedLine);
    if (kind == "TP") return appendLine(line, taxPrices_, &parseTaxPriceLine);
    if (kind == "BK") return appendLine(line, bankBalances_, &parseBankBalanceLine);
    if (kind == "FL") return appendLine(line, flowMarks_, &parseFlowMarkLine);
    if (kind == "DP") return appendLine(line, depotNames_, &parseDepotNameLine);
    if (kind == "OA") return appendLine(line, ownAccounts_, &parseOwnAccountLine);
    if (kind == "TO") return appendLine(line, taxOptions_, &parseTaxOptionLine);
    if (kind == "AK") return appendLine(line, taxAssetKinds_, &parseTaxAssetKindLine);
    if (kind == "MP") {
        MappedCsv::Profile profile;
        if (!MappedCsv::fromLine(line, profile)) return false;
        mappedProfiles_.emplace_back(profile.id, MappedCsv::toLine(profile));
        return true;
    }
    if (kind == "W") return appendLine(line, watchlist_, &parseWatchLine);
    if (kind == "T") return appendLine(line, manualTxs_, &parseManualLine);
    if (kind == "FI") {
        FireSettings settings;
        if (!Fire::parseLine(line, SheetSerde::todayWallClock().tm_year + 1900, settings)) return false;
        fire_ = settings;
        fireSet_ = true;
        return true;
    }
    if (kind == "GA") {
        std::string goalId;
        std::string firedIso;
        if (!parseGoalLatchLine(line, goalId, firedIso)) return false;
        GoalLatch latch;
        latch.fired = true;
        latch.firedIso = firedIso;
        goalLatches_[goalId] = latch;
        return true;
    }
    // A kind of a later build (a copy goes from device to device): kept as it is.
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    if (kind.empty() || kind.size() > 3 || kind.size() == line.size() || !std::all_of(kind.begin(), kind.end(), upper)) return false;
    FileLog::w("BalanceSheet", "Sheet line of an unknown kind kept: " + kind);
    laterLines_.push_back(line);
    return true;
}

