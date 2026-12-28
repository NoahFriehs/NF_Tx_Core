// The computed read views of DataHolder::query, one function per verb.
#include "DataHolder.h"
#include "BinaryUtil.h"
#include <string>
#include <algorithm>
#include <iterator>
#include <cmath>
#include <map>
#include <set>
#include "Bank.h"
#include "Fire.h"
#include "FlowAnalysis.h"
#include "Tax.h"
#include "Depot.h"
#include "E1kv.h"
#include "Income.h"
#include "LookThrough.h"
#include "TransactionParser.h"
#include "RowSource.h"
#include "Util/Util.h"
#include "Util/Date.h"
#include "Util/Text.h"

namespace {

using Lines = std::vector<std::string>;

// "BTC|ETH": the codes, empty ones left out.
std::set<std::string> currencySet(const std::string &list) {
    std::set<std::string> currencies;
    for (const auto &c: TextUtil::splitRaw(list, '|'))
        if (!c.empty()) currencies.insert(c);
    return currencies;
}

} // namespace

//! Lives for one query, under the lock query() holds.
struct DataHolder::Queries {
    DataHolder &core;

    //! Runs [verb]; empty for an unknown one, or without the live core it reads.
    Lines run(const std::string &verb, const std::string &arg);

private:
    struct Verb {
        Lines (Queries::*view)(const std::string &arg);
        bool needsCore;
    };

    Lines sheetOf(const std::string &arg);
    Lines fxSet(const std::string &arg);
    Lines fxNeeds(const std::string &arg);
    Lines open(const std::string &arg);
    Lines categories(const std::string &arg);
    Lines spentBy(const std::string &arg);
    Lines spentBySlot(const std::string &arg);
    Lines paidIn(const std::string &arg);
    Lines taxNeeds(const std::string &arg);
    Lines tax(const std::string &arg);
    Lines e1kv(const std::string &arg);
    Lines payouts(const std::string &arg);
    Lines income(const std::string &arg);
    Lines lookThrough(const std::string &arg);
    Lines bank(const std::string &arg);
    Lines depots(const std::string &arg);
    Lines depotRows(const std::string &arg);
    Lines depotNames(const std::string &arg);
    Lines flowBuys(const std::string &arg);
    Lines depotCash(const std::string &arg);
    Lines splitCheck(const std::string &arg);
    Lines swapIn(const std::string &arg);
    Lines bankSeries(const std::string &arg);
    Lines flows(const std::string &arg);
    Lines overrides(const std::string &arg);
    Lines flowCandidates(const std::string &arg);
    Lines fire(const std::string &arg);
    Lines merges(const std::string &arg);
    Lines months(const std::string &arg);
    Lines spendDays(const std::string &arg);
    Lines recurring(const std::string &arg);
    Lines history(const std::string &arg);
    Lines merchantRows(const std::string &arg);
    Lines merchants(const std::string &arg);
    Lines spend(const std::string &arg);
    Lines budgets(const std::string &arg);
    Lines wrapUp(const std::string &arg);

    std::vector<Tax::Received> receivedMarks() const;
    Tax::AssetKinds assetKinds() const;
    Tax::DeemedEntries deemed() const;
    std::map<int, double> foreignTax() const;
    //! The years with the "new shares first" option ([neuFirst]) or with the other one.
    std::set<int> taxYears(bool neuFirst) const;
    //! One "BUD;" line per budget for the month.
    void addBudgetLines(Lines &out, const std::vector<SpendRow> &rows,
                        const std::map<std::string, SpendCategory> &overrides, int y, int m) const;
};

std::vector<std::string> DataHolder::query(const std::string &q) {
    std::lock_guard<std::mutex> lock(mutexData); // Thread-safe access
    const size_t cut = q.find(';');
    return Queries{*this}.run(q.substr(0, cut), cut == std::string::npos ? "" : q.substr(cut + 1));
}

Lines DataHolder::Queries::run(const std::string &verb, const std::string &arg) {
    static const std::map<std::string, Verb> kVerbs = {
            {"SHEETOF", {&Queries::sheetOf, false}},
            {"FXSET", {&Queries::fxSet, false}},
            {"FXNEEDS", {&Queries::fxNeeds, true}},
            {"OPEN", {&Queries::open, true}},
            {"CATEGORIES", {&Queries::categories, true}},
            {"SPENTBY", {&Queries::spentBy, true}},
            {"SPENTBYSUB", {&Queries::spentBySlot, true}},
            {"PAIDIN", {&Queries::paidIn, true}},
            {"TAXNEEDS", {&Queries::taxNeeds, true}},
            {"TAX", {&Queries::tax, true}},
            {"E1KV", {&Queries::e1kv, true}},
            {"PAYOUTS", {&Queries::payouts, true}},
            {"INCOME", {&Queries::income, true}},
            {"LOOKTHROUGH", {&Queries::lookThrough, true}},
            {"BANK", {&Queries::bank, true}},
            {"DEPOTS", {&Queries::depots, true}},
            {"DEPOTROWS", {&Queries::depotRows, true}},
            {"DEPOTNAMES", {&Queries::depotNames, true}},
            {"FLOWBUYS", {&Queries::flowBuys, true}},
            {"DEPOTCASH", {&Queries::depotCash, true}},
            {"SPLITCHECK", {&Queries::splitCheck, true}},
            {"SWAPIN", {&Queries::swapIn, true}},
            {"BANKSERIES", {&Queries::bankSeries, true}},
            {"FLOWS", {&Queries::flows, true}},
            {"OVERRIDES", {&Queries::overrides, true}},
            {"FLOWCAND", {&Queries::flowCandidates, true}},
            {"FIRE", {&Queries::fire, true}},
            {"MERGES", {&Queries::merges, true}},
            {"MONTHS", {&Queries::months, true}},
            {"SPENDDAYS", {&Queries::spendDays, true}},
            {"RECURRING", {&Queries::recurring, true}},
            {"HISTORY", {&Queries::history, true}},
            {"MERCHANTROWS", {&Queries::merchantRows, true}},
            {"MERCHANTS", {&Queries::merchants, true}},
            {"SPEND", {&Queries::spend, true}},
            {"BUDGETS", {&Queries::budgets, true}},
            {"WRAPUP", {&Queries::wrapUp, true}},
    };
    const auto it = kVerbs.find(verb);
    if (it == kVerbs.end() || (it->second.needsCore && !core.transactionManager)) return {};
    return (this->*it->second.view)(arg);
}

Lines DataHolder::Queries::sheetOf(const std::string &arg) {
    // "SHEETOF;<state file>": every line of the entries in that save, "SHEETOF" = of the live one.
    // Both written for today, so a line that differs was changed (a loan's balance follows the day).
    const std::tm asOf = SheetSerde::todayWallClock();
    BalanceSheet other;
    if (!arg.empty()) {
        TransactionManagerState state;
        if (BinaryUtil::readStateFile(arg, state) == 0) return {"UNREADABLE"};
        other.parse(state.balanceSheetText);
    }
    // Behind them the merchant keys: which entries are about one merchant is this core's rule alone.
    const BalanceSheet &asked = arg.empty() ? core.sheet_ : other;
    const std::string text = asked.serialize(asOf, true);
    std::vector<std::string> lines = text.empty() ? std::vector<std::string>() : TextUtil::splitRaw(text, '\n');
    for (auto &line: asked.merchantKeyLines()) lines.push_back(std::move(line));
    return lines;
}

Lines DataHolder::Queries::fxSet(const std::string &arg) {
    // Handed before a parse, so it works without a live core.
    std::vector<std::string> lines;
    for (auto &line: TextUtil::splitRaw(arg, '|'))
        if (!line.empty()) lines.push_back(std::move(line));
    return {std::to_string(TransactionParser::setFxRates(lines))};
}

std::vector<Tax::Received> DataHolder::Queries::receivedMarks() const {
    std::vector<Tax::Received> received;
    for (const auto &r: core.sheet_.getReceivedMarks())
        received.push_back({r.coin, r.minute, r.amount, r.gift, r.basisEur, r.acqDay});
    return received;
}

Tax::AssetKinds DataHolder::Queries::assetKinds() const {
    Tax::AssetKinds kinds;
    for (const auto &k: core.sheet_.getTaxAssetKinds()) Tax::assetKindOf(k.kind, kinds[k.isin]);
    return kinds;
}

Tax::DeemedEntries DataHolder::Queries::deemed() const {
    Tax::DeemedEntries deemed;
    for (const auto &d: core.sheet_.getDeemed()) deemed[{d.year, d.isin}] = Tax::Deemed(d.eur, d.day);
    return deemed;
}

std::map<int, double> DataHolder::Queries::foreignTax() const {
    std::map<int, double> foreignWht;
    for (const auto &t: core.sheet_.getForeignTax()) foreignWht[t.year] += t.eur;
    return foreignWht;
}

std::set<int> DataHolder::Queries::taxYears(bool neuFirst) const {
    std::set<int> years;
    for (const auto &o: core.sheet_.getTaxOptions())
        if ((o.kind == "NEUFIRST") == neuFirst) years.insert(o.year);
    return years;
}

void DataHolder::Queries::addBudgetLines(Lines &out, const std::vector<SpendRow> &rows,
                                         const std::map<std::string, SpendCategory> &overrides, int y, int m) const {
    std::vector<SpendRow> bankRows;
    std::copy_if(rows.begin(), rows.end(), std::back_inserter(bankRows), [](const SpendRow &r) { return r.bank; });
    for (const auto &b: core.sheet_.getBudgets()) {
        const double spent = Spending::spentIn(rows, overrides, b.category, y, m);
        const double bank = Spending::spentIn(bankRows, overrides, b.category, y, m);
        out.push_back("BUD;" + b.id + ";" + spendCategoryToken(b.category) + ";" +
                      SheetSerde::formatDecimal(b.limitEur) + ";" + SheetSerde::formatCents(spent) + ";" +
                      SheetSerde::formatCents(spent / b.limitEur * 100.0) + ";" + SheetSerde::formatCents(bank));
    }
}

Lines DataHolder::Queries::fxNeeds(const std::string &) {
    // An unconverted row keeps its bare native currency code at the
    // head of the notes (a converted one reads "EUR (USD ...)"). A cash
    // row in that currency itself needs no rate.
    std::map<std::string, size_t> rows;
    for (const auto &tx: core.transactionManager->getTransactions()) {
        const std::string code = rowNotesCurrency(tx.getTransactionHash(), tx.getNotes());
        if (!code.empty() && code != "EUR" && tx.getCurrencyType() != code) ++rows[code];
    }
    // A bank or card row needs its rate too: the amount is no wallet of its own.
    for (const auto &tx: core.transactionManager->getCardTransactions()) {
        if (tx.getSource() != RowSourceTag::kBank && tx.getSource() != RowSourceTag::kCard &&
            tx.getSource() != RowSourceTag::kMapped) continue;
        const std::string code = leadingNotesCurrency(tx.getNotes());
        if (!code.empty() && code != "EUR") ++rows[code];
    }
    std::vector<std::string> out;
    for (const auto &[currency, n]: rows) out.push_back(currency + ";" + std::to_string(n));
    return out;
}

Lines DataHolder::Queries::open(const std::string &) {
    // The wallets still holding something: a position sold to 0 keeps
    // its wallet (and ledger) but needs no price any more. A sale of the
    // whole position can leave a float residue, hence the tolerance.
    std::vector<std::string> out;
    for (const auto &[currency, wallet]: core.transactionManager->getWallets())
        if (std::fabs(static_cast<double>(wallet.getBalance())) > 1e-9) out.push_back(currency);
    return out;
}

Lines DataHolder::Queries::categories(const std::string &) {
    std::vector<std::string> out;
    for (SpendCategory c: allSpendCategories()) out.emplace_back(spendCategoryToken(c));
    return out;
}

//! "SPENTBY;<cur|cur>": daily.
Lines DataHolder::Queries::spentBy(const std::string &arg) {
    return core.transactionManager->getSpentSeriesOf(currencySet(arg), 0);
}

//! "SPENTBYSUB;<windowSeconds>;<cur|cur>": per slot.
Lines DataHolder::Queries::spentBySlot(const std::string &arg) {
    const size_t cut = arg.find(';');
    if (cut == std::string::npos) return {};
    int window = 0;
    try {
        window = std::stoi(arg.substr(0, cut));
    } catch (...) {
        return {};
    }
    if (window <= 0) return {};
    return core.transactionManager->getSpentSeriesOf(currencySet(arg.substr(cut + 1)), window);
}

//! "PAIDIN;<cur|cur>": the payments of SPENTBY without the sales.
Lines DataHolder::Queries::paidIn(const std::string &arg) {
    return core.transactionManager->getPaidIn(currencySet(arg));
}

Lines DataHolder::Queries::taxNeeds(const std::string &) {
    return Tax::needs(core.transactionManager->getTaxRows(), SheetSerde::todayWallClock().tm_year + 1900,
                      receivedMarks(), assetKinds());
}

Lines DataHolder::Queries::tax(const std::string &arg) {
    return Tax::compute(core.transactionManager->getTaxRows(), arg, deemed(), taxYears(false), receivedMarks(),
                        SheetSerde::todayWallClock().tm_year + 1900, taxYears(true), assetKinds(), foreignTax());
}

Lines DataHolder::Queries::e1kv(const std::string &arg) {
    return E1kv::compute(tax(arg), foreignTax());
}

//! "PAYOUTS": what each security paid, gross: "<day>;<ISIN>;<eur>".
Lines DataHolder::Queries::payouts(const std::string &) {
    std::vector<std::string> out;
    for (const auto &r: Tax::income(core.transactionManager->getTaxRows(), "").rows) {
        if (r.tax || r.isin.empty() || r.gross == 0.0) continue;
        out.push_back(DateUtil::isoDay(DateUtil::epochDay(r.date)) + ";" + r.isin + ";" + SheetSerde::formatDecimalSigned(r.gross));
    }
    return out;
}

//! "INCOME;<prices>": the TAXNEEDS lines with their values, '|'-joined.
Lines DataHolder::Queries::income(const std::string &arg) {
    const std::tm today = SheetSerde::todayWallClock();
    return Income::compute(Tax::income(core.transactionManager->getTaxRows(), arg),
                           DateUtil::epochDay(today));
}

//! "LOOKTHROUGH;<dimension>;<FC lines, '|'-joined>": the priced wallets spread over the compositions,
//! the manual splits first.
Lines DataHolder::Queries::lookThrough(const std::string &arg) {
    const size_t cut = arg.find(';');
    const std::string dimension = arg.substr(0, cut);
    const std::string fetched = cut == std::string::npos ? std::string() : arg.substr(cut + 1);
    LookThrough::Compositions manual;
    for (const auto &s: core.sheet_.getFundSplits())
        for (const auto &[key, pct]: s.weights) manual[s.isin][s.dimension][key] += pct;
    return LookThrough::compute(dimension, core.transactionManager->getWalletValues(),
                                LookThrough::parseFetched(fetched), manual, core.transactionManager->getUnpricedHeld());
}

Lines DataHolder::Queries::bank(const std::string &) {
    const auto &card = core.transactionManager->getCardTransactions();
    auto lines = Bank::lines(Bank::accounts(card, core.bankAnchorsLocked(), Flow::spentByAccount(core.flowInputLocked("")),
                                            core.countedDepotCashLocked()));
    // The card rows that are no bank rows: whether a card scope exists.
    const auto cardRows = std::count_if(card.begin(), card.end(), [](const BaseTransaction &tx) {
        return tx.getSource() != RowSourceTag::kBank;
    });
    lines.push_back("CARDROWS;" + std::to_string(cardRows));
    return lines;
}

//! "DEPOTS": what each place holds, per coin.
Lines DataHolder::Queries::depots(const std::string &) {
    return Depot::lines(core.transactionManager->getWallets(), core.sheet_.depotNameMap());
}

//! "DEPOTROWS;<coin>;<depot>": the rows of a coin at one place, with their balance and money.
Lines DataHolder::Queries::depotRows(const std::string &arg) {
    const auto f = SheetSerde::splitLine(arg);
    if (f.size() != 2) return {};
    return Depot::rowsAt(core.transactionManager->getWallets(), f[0], f[1], core.sheet_.depotNameMap());
}

//! "DEPOTNAMES": every depot with the name it shows under.
Lines DataHolder::Queries::depotNames(const std::string &) {
    return Depot::nameLines(core.transactionManager->getWallets(), core.sheet_.depotNameMap());
}

//! "FLOWBUYS;<YYYY-MM>;<YYYY-MM>;<depot>": what the period bought at a depot.
Lines DataHolder::Queries::flowBuys(const std::string &arg) {
    const auto f = SheetSerde::splitLine(arg);
    int y1 = 0, m1 = 0, y2 = 0, m2 = 0;
    if (f.size() != 3 || !Spending::parseMonth(f[0], y1, m1) || !Spending::parseMonth(f[1], y2, m2)) return {};
    return Depot::buys(core.transactionManager->getTransactions(), f[2], y1 * 12 + m1 - 1, y2 * 12 + m2 - 1,
                       core.sheet_.depotNameMap());
}

//! "DEPOTCASH;<YYYY-MM>;<depot>": the entered balance of a depot and what is there at the month's end ("-" = before
//! its day), "DC;<id>;<account>;<day>;<eur>;<eur then|->;<counted in the net worth 0|1>"; one line per entry of a joined depot.
Lines DataHolder::Queries::depotCash(const std::string &arg) {
    const auto f = SheetSerde::splitLine(arg);
    int y = 0, m = 0;
    if (f.size() != 2 || !Spending::parseMonth(f[0], y, m)) return {};
    std::vector<std::string> out;
    for (const auto &entry: core.sheet_.getBankBalances()) {
        const std::string key = Bank::depotOf(entry.account);
        if (key.empty() || Depot::named(key, core.sheet_.depotNameMap()) != f[1]) continue;
        bool booked = false;
        const auto cash = core.depotCashLocked(entry, booked);
        const auto then = Bank::cashAt(cash, f[0] + "-31");
        out.push_back("DC;" + entry.id + ";" + SheetSerde::escapeField(entry.account) + ";" + entry.day + ";" +
                SheetSerde::formatCents(entry.eur) + ";" + (then ? SheetSerde::formatCents(*then) : "-") + ";" +
                (!booked && !cash.moves.empty() ? "1" : "0"));
    }
    return out;
}

Lines DataHolder::Queries::splitCheck(const std::string &) {
    return core.transactionManager->getUnclearSplits();
}

Lines DataHolder::Queries::swapIn(const std::string &) {
    return core.transactionManager->getSwappedIn();
}

Lines DataHolder::Queries::bankSeries(const std::string &) {
    return Bank::series(core.transactionManager->getCardTransactions(), core.bankAnchorsLocked(), core.countedDepotCashLocked());
}

//! "FLOWS[;<iban|iban>]": the cash flows (the IBANs join the own accounts).
Lines DataHolder::Queries::flows(const std::string &arg) {
    return Flow::lines(core.flowInputLocked(arg));
}

//! "OVERRIDES;<merchant>": the category entries of the merchant's group, "OVR;<id>".
Lines DataHolder::Queries::overrides(const std::string &arg) {
    const auto merchant = SheetSerde::splitLine(arg);
    std::vector<std::string> out;
    if (merchant.empty() || merchant.front().empty()) return out;
    for (const auto &id: core.sheet_.overrideIdsOf(merchant.front())) out.push_back("OVR;" + id);
    return out;
}

//! "FLOWCAND;<bankKey>": the rows that bank row may link to.
Lines DataHolder::Queries::flowCandidates(const std::string &arg) {
    const auto key = SheetSerde::splitLine(arg);
    return key.empty() ? std::vector<std::string>{} : Flow::candidates(core.flowInputLocked(""), key.front());
}

Lines DataHolder::Queries::fire(const std::string &arg) {
    const std::tm today = SheetSerde::todayWallClock();
    return Fire::compute(core.sheet_.fireSettings(),
                         core.sheet_.investableNetWorth(core.trackedAssetsLocked(), today),
                         core.spendRowsLocked(), arg, today, Flow::measured(core.flowInputLocked("")));
}

Lines DataHolder::Queries::merges(const std::string &) {
    const auto aliases = core.sheet_.aliasMap();
    const auto rows = core.spendRowsLocked();
    // The group's shown name: the display text of any of its rows (a
    // merged group's rows all carry its newest text).
    std::map<std::string, std::string> names;
    for (const auto &r: rows) names.emplace(r.key, Spending::displayMerchant(r.merchant));
    std::vector<std::string> out;
    for (const auto &a: core.sheet_.getMerchantAliases()) {
        const std::string key = Spending::merchantKey(a.from);
        const auto group = aliases.find(key);
        const auto name = names.find(group == aliases.end() ? key : group->second);
        const std::string shown = name == names.end() ? a.to : name->second;
        // The side that joined: the group can bear the merged text's own name.
        const std::string &joined = Spending::displayMerchant(a.from) == shown ? a.to : a.from;
        out.push_back("MRG;" + a.id + ";" + SheetSerde::escapeField(joined) + ";" + SheetSerde::escapeField(shown));
    }
    return out;
}

Lines DataHolder::Queries::months(const std::string &) {
    const auto rows = core.spendRowsLocked();
    std::set<std::string> months;
    for (const auto &r: rows) months.insert(DateUtil::isoMonth(r.year, r.month));
    return {months.rbegin(), months.rend()};
}

Lines DataHolder::Queries::spendDays(const std::string &) {
    return Spending::daily(core.spendRowsLocked());
}

Lines DataHolder::Queries::recurring(const std::string &) {
    return Spending::recurring(core.spendRowsLocked(), core.sheet_.overrideMap(), DateUtil::epochDay(SheetSerde::todayWallClock()));
}

Lines DataHolder::Queries::history(const std::string &arg) {
    SpendCategory category = SpendCategory::Other;
    const bool all = arg == "ALL";
    if (!all && !spendCategoryFromToken(arg, category)) return {};
    auto out = Spending::history(core.spendRowsLocked(), core.sheet_.overrideMap(), all, category);
    // The category's monthly budget, for the chart's limit line.
    for (const auto &b: core.sheet_.getBudgets()) {
        if (!all && b.category == category) out.push_back("LIM;" + SheetSerde::formatDecimal(b.limitEur));
    }
    return out;
}

Lines DataHolder::Queries::merchantRows(const std::string &arg) {
    const auto merchant = SheetSerde::splitLine(arg);
    return merchant.empty() ? std::vector<std::string>{} : Spending::merchantRows(core.spendRowsLocked(), merchant.front());
}

//! "MERCHANTS;<YYYY-MM>" or "MERCHANTS;ALL" (month 0 of year 0 = every month).
Lines DataHolder::Queries::merchants(const std::string &arg) {
    int y = 0, m = 0;
    if (arg != "ALL" && !Spending::parseMonth(arg, y, m)) return {};
    return Spending::merchants(core.spendRowsLocked(), core.sheet_.overrideMap(), y, m);
}

//! "SPEND;<YYYY-MM>" or "SPEND;ALL" (month 0 of year 0 = every month).
Lines DataHolder::Queries::spend(const std::string &arg) {
    int y = 0, m = 0;
    if (arg != "ALL" && !Spending::parseMonth(arg, y, m)) return {};
    return Spending::byCategory(core.spendRowsLocked(), core.sheet_.overrideMap(), y, m);
}

Lines DataHolder::Queries::budgets(const std::string &arg) {
    int y = 0, m = 0;
    if (!Spending::parseMonth(arg, y, m)) return {};
    Lines out;
    addBudgetLines(out, core.spendRowsLocked(), core.sheet_.overrideMap(), y, m);
    return out;
}

Lines DataHolder::Queries::wrapUp(const std::string &arg) {
    int y = 0, m = 0;
    if (!Spending::parseMonth(arg, y, m)) return {};
    const auto rows = core.spendRowsLocked();
    const auto overrides = core.sheet_.overrideMap();
    return core.wrapUpLocked(rows, overrides, y, m,
                             [&](Lines &out) { addBudgetLines(out, rows, overrides, y, m); });
}
