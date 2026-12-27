// See Bank.h for the contract.

#include "Bank.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "FileLog.h"
#include "RowSource.h"
#include "SheetSerde.h"
#include "Util/Util.h"

namespace Bank {
namespace {

std::string dayOf(const std::tm &t) {
    return SheetSerde::formatDate(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

struct Flows {
    //! day -> the day's net flow
    std::map<std::string, long double> byDay;
    long double in = 0.0L;
    long double out = 0.0L;
};

//! The bank rows' EUR per account; rows without a rate are left out (named in the log).
std::map<std::string, Flows> flowsOf(const std::vector<BaseTransaction> &cardTransactions) {
    std::map<std::string, Flows> out;
    size_t unrated = 0;
    for (const auto &tx: cardTransactions) {
        if (tx.getSource() != RowSourceTag::kBank) continue;
        const TransactionData d = tx.getTransactionData();
        const auto eur = eurOf(d);
        if (!eur) {
            ++unrated;
            continue;
        }
        Flows &f = out[d.transactionTypeString];
        f.byDay[dayOf(d.transactionDate)] += *eur;
        if (*eur > 0) f.in += *eur;
        else f.out -= *eur;
    }
    if (unrated > 0)
        FileLog::w("Bank", std::to_string(unrated) + " bank row(s) without an EUR rate left out of the balances");
    return out;
}

//! The account's balance before its first row: 0, or from its anchor.
long double openingOf(const Flows &f, const Anchor *anchor) {
    if (anchor == nullptr) return 0.0L;
    long double upTo = 0.0L;
    for (const auto &[day, flow]: f.byDay)
        if (day <= anchor->day) upTo += flow;
    return static_cast<long double>(anchor->eur) - upTo;
}

//! The last anchor per account (the sheet upserts by id; a later one wins).
std::map<std::string, const Anchor *> anchorsByAccount(const std::vector<Anchor> &anchors) {
    std::map<std::string, const Anchor *> out;
    for (const auto &a: anchors) out[a.account] = &a;
    return out;
}

//! The prefix of an entry that means a depot's cash, not a bank account.
const std::string kDepotPrefix = "depot:";

} // namespace

std::string depotOf(const std::string &account) {
    return account.rfind(kDepotPrefix, 0) == 0 ? account.substr(kDepotPrefix.size()) : std::string{};
}

std::optional<double> cashAt(const DepotCash &cash, const std::string &day) {
    if (!day.empty() && day < cash.day) return std::nullopt;
    long double eur = cash.eur;
    for (auto it = cash.moves.upper_bound(cash.day); it != cash.moves.end() && (day.empty() || it->first <= day); ++it)
        eur += it->second;
    return std::max(static_cast<double>(eur), std::min(cash.eur, 0.0));
}

std::optional<long double> eurOf(const TransactionData &d) {
    if (d.currencyType == "EUR") return d.amount;
    // A converted row's notes read "EUR (USD -20)", an unrated one's "USD".
    if (notesConvertedToEur(d.notes)) return d.nativeAmount;
    return std::nullopt;
}

std::vector<Account> accounts(const std::vector<BaseTransaction> &cardTransactions,
                              const std::vector<Anchor> &anchors,
                              const std::map<std::string, double> &spentByAccount,
                              const std::vector<DepotCash> &depots) {
    const auto flows = flowsOf(cardTransactions);
    const auto anchorOf = anchorsByAccount(anchors);
    std::vector<Account> out;
    for (const auto &[name, f]: flows) {
        Account a;
        a.name = name;
        const auto it = anchorOf.find(name);
        const Anchor *anchor = it == anchorOf.end() ? nullptr : it->second;
        a.anchored = anchor != nullptr;
        long double balance = openingOf(f, anchor);
        for (const auto &[day, flow]: f.byDay) balance += flow;
        a.balance = static_cast<double>(balance);
        a.in = static_cast<double>(f.in);
        a.out = static_cast<double>(f.out);
        const auto spent = spentByAccount.find(name);
        a.spent = spent == spentByAccount.end() ? 0.0 : spent->second;
        a.firstDay = f.byDay.empty() ? "" : f.byDay.begin()->first;
        out.push_back(a);
    }
    for (const auto &cash: depots) {
        Account a;
        a.name = cash.account;
        a.balance = cashAt(cash).value_or(0.0);
        a.anchored = true;
        a.firstDay = cash.day;
        for (auto it = cash.moves.upper_bound(cash.day); it != cash.moves.end(); ++it)
            (it->second > 0 ? a.in : a.out) += std::fabs(static_cast<double>(it->second));
        out.push_back(a);
    }
    return out;
}

double total(const std::vector<Account> &accounts) {
    long double sum = 0.0L;
    for (const auto &a: accounts) sum += a.balance;
    return static_cast<double>(sum);
}

std::vector<std::string> lines(const std::vector<Account> &accounts) {
    std::vector<std::string> out;
    for (const auto &a: accounts) {
        out.push_back("BANK;" + SheetSerde::escapeField(a.name) + ";" + SheetSerde::formatCents(a.balance) + ";" +
                      SheetSerde::formatCents(a.spent) + ";" + SheetSerde::formatCents(a.in) + ";" +
                      SheetSerde::formatCents(a.out) + ";" + (a.anchored ? "1" : "0") + ";" + a.firstDay);
    }
    return out;
}

std::vector<std::string> series(const std::vector<BaseTransaction> &cardTransactions,
                                const std::vector<Anchor> &anchors,
                                const std::vector<DepotCash> &depots) {
    const auto flows = flowsOf(cardTransactions);
    const auto anchorOf = anchorsByAccount(anchors);
    long double running = 0.0L;
    std::map<std::string, long double> byDay;
    std::string openingDay;   // the earliest anchor day of the series' accounts
    for (const auto &[name, f]: flows) {
        const auto it = anchorOf.find(name);
        const Anchor *anchor = it == anchorOf.end() ? nullptr : it->second;
        running += openingOf(f, anchor);
        if (anchor != nullptr && (openingDay.empty() || anchor->day < openingDay)) openingDay = anchor->day;
        for (const auto &[day, flow]: f.byDay) byDay[day] += flow;
    }
    for (const auto &cash: depots) {
        long double last = 0.0L;
        const auto to = [&](const std::string &day) {
            const long double now = cashAt(cash, day).value_or(0.0);
            byDay[day] += now - last;
            last = now;
        };
        to(cash.day);
        for (auto it = cash.moves.upper_bound(cash.day); it != cash.moves.end(); ++it) to(it->first);
    }
    std::vector<std::string> out;
    // An anchor before the first movement is a known balance on that day:
    // without its point, a reader asking for an earlier day sees no balance.
    if (!openingDay.empty() && (byDay.empty() || openingDay < byDay.begin()->first))
        out.push_back("BD;" + openingDay + ";" + SheetSerde::formatCents(static_cast<double>(running)));
    for (const auto &[day, flow]: byDay) {
        running += flow;
        out.push_back("BD;" + day + ";" + SheetSerde::formatCents(static_cast<double>(running)));
    }
    return out;
}

} // namespace Bank
