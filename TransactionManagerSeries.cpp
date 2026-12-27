// TransactionManager: the money-spent, daily and sub-daily series.

#include <cstdlib>
#include <cstdio>
#include <set>
#include <cmath>
#include <algorithm>
#include <functional>
#include <iomanip>
#include <sstream>
#include <ctime>
#include "TransactionManager.h"
#include "Transaction/Bitpanda.h"
#include "RowSource.h"
#include "FileLog.h"
#include "Util/Util.h"
#include <map>

std::vector<std::string> TransactionManager::getMoneySpentSeries() const {
    std::map<std::string, long double> months;
    for (const auto &entry: wallets) {
        // Same rule as WalletsBalance::fillFromWalletBalanceMap: the fiat
        // cash wallets balance the fiat side of trades but are not part of
        // the "money spent" card total.
        if (BaseTransaction::isFiatCurrency(entry.first)) continue;
        for (const auto &tx: entry.second.getTransactions()) {
            const auto &date = tx.getTransactionData().transactionDate;
            if (date.tm_year <= 0) continue;
            std::ostringstream key;
            key << (date.tm_year + 1900) << '-'
                << std::setw(2) << std::setfill('0') << (date.tm_mon + 1);
            months[key.str()] += tx.getNativeAmount();
        }
    }
    std::vector<std::string> out;
    out.reserve(months.size());
    for (const auto &month: months) {
        out.push_back(month.first + ";" + std::to_string(static_cast<double>(month.second)));
    }
    return out;
}

namespace {
//! Date key "YYYY-MM-DD", lexicographically chronological.
std::string dayKey(const std::tm &date) {
    std::ostringstream key;
    key << (date.tm_year + 1900) << '-'
        << std::setw(2) << std::setfill('0') << (date.tm_mon + 1) << '-'
        << std::setw(2) << (date.tm_mday);
    return key.str();
}

bool tmBefore(const std::tm &a, const std::tm &b) {
    if (a.tm_year != b.tm_year) return a.tm_year < b.tm_year;
    if (a.tm_mon != b.tm_mon) return a.tm_mon < b.tm_mon;
    if (a.tm_mday != b.tm_mday) return a.tm_mday < b.tm_mday;
    if (a.tm_hour != b.tm_hour) return a.tm_hour < b.tm_hour;
    if (a.tm_min != b.tm_min) return a.tm_min < b.tm_min;
    return a.tm_sec < b.tm_sec;
}

std::string dailyValue(double v) {
    // A sale of the whole position leaves a float residue whose sign
    // depends on the summation order: below the printed precision it is 0.
    if (std::fabs(v) < 5e-7) v = 0.0;
    return std::to_string(v);
}

//! An amount of coins: six decimals like the EUR values, up to ten where it
//! has them (a satoshi is the eighth). [largest] = the most the wallet moved
//! or held: what is left of it after a sale is a float residue, 0.
std::string coinValue(long double v, long double largest) {
    if (std::fabs(v) < std::max(5e-10L, std::fabs(largest) * 1e-13L)) v = 0.0L;
    // 14 digits first: a loaded save (8-byte doubles) prints what the import did.
    char digits[48];
    std::snprintf(digits, sizeof digits, "%.13Le", v);
    char buf[400];
    std::snprintf(buf, sizeof buf, "%.10f", std::strtod(digits, nullptr));
    std::string out = buf;
    const size_t least = out.find('.') + 7;
    while (out.size() > least && out.back() == '0') out.pop_back();
    return out == "-0.000000" ? "0.000000" : out;
}

//! The coins held while a series walks through the days.
struct Running {
    std::map<std::string, long double> balance, bonus, largest;

    void add(const std::string &currency, long double balanceDelta, long double bonusDelta) {
        const long double now = balance[currency] += balanceDelta;
        bonus[currency] += bonusDelta;
        long double &most = largest[currency];
        most = std::max({most, std::fabs(now), std::fabs(balanceDelta), std::fabs(bonusDelta)});
    }

    //! "<balance>;<bonus>" of [currency].
    std::string amounts(const std::string &currency) const {
        const auto at = [&](const std::map<std::string, long double> &m) {
            const auto it = m.find(currency);
            return it == m.end() ? 0.0L : it->second;
        };
        if (BaseTransaction::isFiatCurrency(currency))
            return dailyValue(static_cast<double>(at(balance))) + ";" + dailyValue(static_cast<double>(at(bonus)));
        return coinValue(at(balance), at(largest)) + ";" + coinValue(at(bonus), at(largest));
    }
};

//! One active day of the inner-wallet replay: the spent flow and the
//! per-currency balance/bonus deltas applied on that calendar day.
struct DayState {
    long double spentFlow = 0.0L;
    std::map<std::string, long double> balanceDelta;
    std::map<std::string, long double> bonusDelta;
};

//! Fixed-slot key for sub-daily series: "YYYY-MM-DD HH:MM" (UTC) of the
//! slot START, the epoch of the transaction floored to [windowSeconds].
//! The fields of [date] are UTC wall-clock parts (the CSV timestamps are
//! UTC; stringToTm fills them verbatim), so timegm is the exact inverse
//! of those parts - no local-timezone conversion anywhere.
//! "YYYY-MM-DD HH:MM" (UTC) of the window STARTING at [startEpoch].
//! Both key producers share this writer (the tx-time path floors the
//! transaction epoch, the fromEpoch path is grid-aligned by contract).
std::string windowKeyFromEpoch(long long startEpoch) {
    const time_t startSec = static_cast<time_t>(startEpoch);
    const struct tm startUtc = *gmtime(&startSec);
    std::ostringstream key;
    key << (startUtc.tm_year + 1900) << '-'
        << std::setw(2) << std::setfill('0') << (startUtc.tm_mon + 1) << '-'
        << std::setw(2) << (startUtc.tm_mday) << ' '
        << std::setw(2) << startUtc.tm_hour << ':'
        << std::setw(2) << startUtc.tm_min;
    return key.str();
}

std::string windowKey(const std::tm &date, int windowSeconds) {
    std::tm utc = date; // timegm must not mutate the caller's struct
    const time_t epoch = timegm(&utc);
    if (epoch < 0) return dayKey(date); // no usable time - fall back to the day
    const long long start = (static_cast<long long>(epoch) / windowSeconds) * windowSeconds;
    return windowKeyFromEpoch(start);
}

//! Replay the per-wallet ledgers of the INNER wallets chronologically
//! into one state per key (day or fixed slot). A std::map over the keys
//! iterates chronologically (both key formats sort time-ordered).
//! Scope split (both sides documented on the header): by default every
//! inner fiat cash wallet (EUR, USD, ...) is EXCLUDED - the same scope as
//! WalletsBalance::fillFromWalletBalanceMap, the money-spent / asset-card
//! / 4-line total family. [includeEur] = true makes the cash wallets
//! first-class lines (the per-wallet series family) so their daily state
//! can reach consumers that track the buffer-inclusive asset basis.
std::map<std::string, DayState> buildWindowState(
        const std::map<std::string, Wallet> &wallets,
        const std::function<std::string(const std::tm &)> &keyFn,
        bool includeEur = false, const std::set<std::string> *only = nullptr) {
    std::map<std::string, DayState> days;
    for (const auto &entry: wallets) {
        if (only && only->count(entry.first) == 0) continue;
        // The default keeps the pinned inner-wallet scope (the fiat cash
        // excluded); only the per-wallet family opts the cash in.
        if (!includeEur && BaseTransaction::isFiatCurrency(entry.first)) continue;
        const std::vector<LedgerDelta> ledger = entry.second.getLedger();
        const auto &txs = entry.second.getTransactions();
        if (ledger.size() != txs.size()) {
            FileLog::w("TransactionManager:buildWindowState",
                       "Ledger out of sync for wallet " + entry.first +
                       " (" + std::to_string(ledger.size()) + " vs " +
                       std::to_string(txs.size()) + ")");
            continue;
        }
        // Stable sort by transaction date: the file order must not decide
        // the running balance within a bucket.
        std::vector<size_t> order(txs.size());
        for (size_t i = 0; i < order.size(); i++) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return tmBefore(txs[a].getTransactionData().transactionDate,
                            txs[b].getTransactionData().transactionDate);
        });
        for (size_t index: order) {
            const auto &date = txs[index].getTransactionData().transactionDate;
            if (date.tm_year <= 0) continue; // no usable date
            const auto &delta = ledger[index];
            DayState &day = days[keyFn(date)];
            day.spentFlow += delta.spent;
            day.balanceDelta[entry.first] += delta.balance;
            day.bonusDelta[entry.first] += delta.bonus;
        }
    }
    return days;
}

std::map<std::string, DayState> buildDailyState(
        const std::map<std::string, Wallet> &wallets, bool includeEur = false,
        const std::set<std::string> *only = nullptr) {
    return buildWindowState(wallets, &dayKey, includeEur, only);
}

std::map<std::string, DayState> buildWindowState(
        const std::map<std::string, Wallet> &wallets, int windowSeconds,
        bool includeEur = false, const std::set<std::string> *only = nullptr) {
    return buildWindowState(wallets,
                            [windowSeconds](const std::tm &d) { return windowKey(d, windowSeconds); },
                            includeEur, only);
}

//! Epoch seconds of a "YYYY-MM-DD HH:MM" window key (UTC parts).
long long epochOfWindowKey(const std::string &key) {
    std::tm parts = {};
    std::istringstream ss(key);
    ss >> std::get_time(&parts, "%Y-%m-%d %H:%M");
    if (ss.fail()) return -1;
    return static_cast<long long>(timegm(&parts));
}
} // namespace

std::vector<std::string> TransactionManager::getDailySeries() const {
    const std::map<std::string, DayState> days = buildDailyState(wallets);

    // Carry the running totals over the days and emit the four series.
    std::vector<std::string> rows;
    std::map<std::string, long double> runningBalance;
    std::map<std::string, long double> runningBonus;
    long double spentSoFar = 0.0L;
    for (const auto &pair: days) {
        const std::string &key = pair.first;
        const DayState &day = pair.second;
        for (const auto &delta: day.balanceDelta) runningBalance[delta.first] += delta.second;
        for (const auto &delta: day.bonusDelta) runningBonus[delta.first] += delta.second;
        spentSoFar += day.spentFlow;

        double value = 0.0; // current prices, same source as the asset card
        for (const auto &bal: runningBalance)
            value += static_cast<double>(bal.second) * assetValue.getPrice(bal.first);
        double bonusValue = 0.0;
        for (const auto &bal: runningBonus)
            bonusValue += static_cast<double>(bal.second) * assetValue.getPrice(bal.first);

        rows.push_back("spent;" + key + ";" + dailyValue(static_cast<double>(day.spentFlow)));
        rows.push_back("value;" + key + ";" + dailyValue(value));
        rows.push_back("pl;" + key + ";"
                       + dailyValue(value - static_cast<double>(spentSoFar)));
        rows.push_back("bonus;" + key + ";" + dailyValue(bonusValue));
    }
    return rows;
}

std::vector<std::string> TransactionManager::getDailyWalletSeries() const {
    // Buffer-inclusive scope: the EUR wallet's daily state is a first-
    // class line here (the 4-line total above keeps the crypto-only scope).
    const std::map<std::string, DayState> days = buildDailyState(wallets, /*includeEur=*/true);
    std::vector<std::string> rows;
    Running running;
    for (const auto &pair: days) {
        const DayState &day = pair.second;
        // Currencies touched on this day (std::set: stable per-day order)
        std::set<std::string> touched;
        for (const auto &d: day.balanceDelta) touched.insert(d.first);
        for (const auto &d: day.bonusDelta) touched.insert(d.first);
        for (const auto &cur: touched) {
            const long double balDelta = day.balanceDelta.count(cur)
                    ? day.balanceDelta.at(cur) : 0.0L;
            const long double bonusDelta = day.bonusDelta.count(cur)
                    ? day.bonusDelta.at(cur) : 0.0L;
            if (balDelta == 0.0L && bonusDelta == 0.0L) continue; // no change
            running.add(cur, balDelta, bonusDelta);
            // Running TOKEN amounts (unpriced): the consumer values each
            // point with the prices valid at its time (the daily series
            // above is priced with the current prices only).
            rows.push_back(cur + ";" + pair.first + ";" + running.amounts(cur));
        }
    }
    return rows;
}

std::vector<std::string> TransactionManager::getUnclearSplits() const {
    std::vector<std::string> out;
    for (const auto &tx: transactions)
        if (tx.getSource() == RowSourceTag::kBitpanda && tx.getNotes().find(Bitpanda::kUnclearSplit) != std::string::npos)
            out.push_back("SU;" + std::to_string(tx.getTransactionId()) + ";" + tx.getCurrencyType() + ";" +
                          dayKey(tx.getTransactionData().transactionDate));
    return out;
}

std::vector<std::string> TransactionManager::getSwappedIn() const {
    std::vector<std::string> out;
    for (const auto &[currency, wallet]: wallets) {
        if (!wallet.hasLedger()) continue;
        const auto &rows = wallet.transactionsView();
        long double eur = 0.0L;
        for (size_t i = 0; i < rows.size(); ++i) {
            const bool swap = rows[i].getTransactionType() == crypto_wallet_swap_credited ||
                              (rows[i].getTransactionType() == STRING && rows[i].getToAmount() > 0.0L &&
                               !rows[i].getToCurrencyType().empty());
            if (swap && wallet.deltaAt(i).spent > 0.0L) eur += wallet.deltaAt(i).spent;
        }
        if (eur > 0.0L) {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "%.8f", static_cast<double>(eur));
            out.push_back("SI;" + std::to_string(wallet.getWalletId()) + ";" + buf);
        }
    }
    return out;
}

std::vector<std::string> TransactionManager::getUncostedLegs() const {
    // The wallet keeps a deposit / withdrawal with its native zeroed (it is
    // not money spent); the parsed row still has the export's EUR value.
    std::map<std::pair<int, std::string>, long double> exportEur;
    for (const auto &tx: transactions) {
        exportEur.emplace(std::make_pair(tx.getTransactionId(), tx.getCurrencyType()),
                          std::fabs(tx.getNativeAmount()));
    }
    struct Leg { long double unvalued = 0.0L; long double eur = 0.0L; };
    std::map<std::string, std::map<std::string, Leg>> byDay; // day -> currency -> leg
    for (const auto &entry: wallets) {
        if (BaseTransaction::isFiatCurrency(entry.first)) continue; // cash is not invested
        const std::vector<LedgerDelta> ledger = entry.second.getLedger();
        const auto &txs = entry.second.getTransactions();
        if (ledger.size() != txs.size()) continue; // buildWindowState logs this case
        for (size_t i = 0; i < txs.size(); ++i) {
            const auto &date = txs[i].getTransactionData().transactionDate;
            if (date.tm_year <= 0) continue;
            const LedgerDelta &delta = ledger[i];
            if (delta.spent != 0.0L) continue;
            if (txs[i].getTransactionType() == stock_split) continue; // more shares of the same money
            // Lost coins and coins paid as a fee are gone: a loss, no money taken out.
            const std::string kind = txs[i].getTransactionTypeString();
            if (delta.balance < 0.0L && txs[i].getTransactionType() == STRING && (kind == "Fee" || kind == "Lost")) continue;
            // A fee only goes out: a mapped deposit has the same empty fields and is money put in.
            if (delta.balance < 0.0L && isThirdTokenFeeCopy(txs[i])) continue;
            const long double qty = delta.balance - delta.bonus; // a reward is income, not a move
            const long double moved = std::fabs(delta.balance);
            if (std::fabs(qty) <= 1e-12L * std::max(moved, std::fabs(delta.bonus))) continue;
            Leg &leg = byDay[dayKey(date)][entry.first];
            const auto value = exportEur.find(std::make_pair(txs[i].getTransactionId(), entry.first));
            if (value != exportEur.end() && value->second > 0.0L) {
                // The row's value is for all its coins, the reward part moves none of it.
                const long double eur = value->second * (moved > 0.0L ? std::min(1.0L, std::fabs(qty) / moved) : 1.0L);
                leg.eur += qty < 0 ? -eur : eur;
            } else {
                leg.unvalued += qty;
            }
        }
    }
    std::vector<std::string> rows;
    for (const auto &day: byDay) {
        for (const auto &[currency, leg]: day.second) {
            if (std::fabs(static_cast<double>(leg.unvalued)) < 1e-12 &&
                std::fabs(static_cast<double>(leg.eur)) < 1e-9) continue; // netted out
            rows.push_back(currency + ";" + day.first + ";"
                           + coinValue(leg.unvalued, 0.0L) + ";"
                           + dailyValue(static_cast<double>(leg.eur)));
        }
    }
    return rows;
}

std::vector<std::string> TransactionManager::getSpentSeriesOf(
        const std::set<std::string> &currencies, int windowSeconds) const {
    if (windowSeconds < 0) return {};
    const auto keys = windowSeconds == 0 ? buildDailyState(wallets, false, &currencies)
                                         : buildWindowState(wallets, windowSeconds, false, &currencies);
    std::vector<std::string> rows;
    for (const auto &pair: keys) {
        if (pair.second.spentFlow == 0.0L) continue; // no change
        rows.push_back(pair.first + ";" + dailyValue(static_cast<double>(pair.second.spentFlow)));
    }
    return rows;
}

std::vector<std::string> TransactionManager::getPaidIn(const std::set<std::string> &currencies) const {
    std::map<std::string, long double> byDay;
    for (const auto &[currency, wallet]: wallets) {
        if (currencies.count(currency) == 0) continue;
        const std::vector<LedgerDelta> ledger = wallet.getLedger();
        const auto &txs = wallet.getTransactions();
        if (ledger.size() != txs.size()) continue; // buildWindowState logs this case
        for (size_t i = 0; i < txs.size(); ++i) {
            // A swap or migration hands on a cost: no money came in.
            const auto type = txs[i].getTransactionType();
            const bool carried = (type == STRING && !txs[i].getToCurrencyType().empty()) ||
                                 type == crypto_wallet_swap_credited || type == crypto_wallet_swap_debited;
            const auto &date = txs[i].getTransactionData().transactionDate;
            if (!carried && ledger[i].spent > 0.0L && date.tm_year > 0) byDay[dayKey(date)] += ledger[i].spent;
        }
    }
    std::vector<std::string> rows;
    for (const auto &[day, eur]: byDay) rows.push_back(day + ";" + dailyValue(static_cast<double>(eur)));
    return rows;
}

std::vector<std::string> TransactionManager::getSubDailySpentSeries(
        int windowSeconds, long long fromEpoch) const {
    if (windowSeconds <= 0) return {};
    const auto windows = buildWindowState(wallets, windowSeconds);
    std::vector<std::string> rows;
    for (const auto &pair: windows) {
        if (pair.second.spentFlow == 0.0L) continue; // no change
        if (fromEpoch > 0 && epochOfWindowKey(pair.first) < fromEpoch) continue;
        rows.push_back(pair.first + ";" + dailyValue(static_cast<double>(pair.second.spentFlow)));
    }
    return rows;
}

//! One line per currency with a non-zero running position: the state
//! BEFORE the cut slot's own deltas, at the fromEpoch slot key. A limited
//! window needs this opening, because the changed-slot emission carries
//! running values, not deltas - without the opening a position held before
//! the window would be unrecoverable (the chart frames end at "now" for
//! every export, fresh or stale). Zero positions are not carried.
static void emitSubDailyOpeningState(
        const Running &running,
        const std::string &key,
        std::vector<std::string> &rows) {
    std::set<std::string> held; // stable alphabetical order
    for (const auto &d: running.balance) held.insert(d.first);
    for (const auto &d: running.bonus) held.insert(d.first);
    for (const auto &cur: held) {
        const auto balance = running.balance.find(cur), bonus = running.bonus.find(cur);
        if ((balance == running.balance.end() || balance->second == 0.0L) &&
            (bonus == running.bonus.end() || bonus->second == 0.0L))
            continue;
        rows.push_back(cur + ";" + key + ";" + running.amounts(cur));
    }
}

std::vector<std::string> TransactionManager::getSubDailyWalletSeries(
        int windowSeconds, long long fromEpoch) const {
    if (windowSeconds <= 0) return {};
    // Buffer-inclusive scope (the daily sibling above), incl. the
    // opening state of a limited window (it carries the EUR position).
    const auto windows = buildWindowState(wallets, windowSeconds, /*includeEur=*/true);
    std::vector<std::string> rows;
    Running running;
    bool openingEmitted = false;
    for (const auto &pair: windows) {
        // Skip emission (NOT accumulation): earlier slots still feed the
        // running totals, so the first EMITTED row carries the full state.
        const bool emit = fromEpoch <= 0 || epochOfWindowKey(pair.first) >= fromEpoch;
        if (!emit) {
            for (const auto &d: pair.second.balanceDelta) running.add(d.first, d.second, 0.0L);
            for (const auto &d: pair.second.bonusDelta) running.add(d.first, 0.0L, d.second);
            continue;
        }
        // The limited window opens with the state inherited from before the
        // cut, at the fromEpoch slot key itself (grid-aligned by contract -
        // the caller floors it), so a position carried in from before the
        // window stays visible even when no in-window slot matches it.
        if (fromEpoch > 0 && !openingEmitted) {
            openingEmitted = true;
            emitSubDailyOpeningState(running, windowKeyFromEpoch(fromEpoch), rows);
        }
        // Currencies touched in this slot (std::set: stable per-slot order)
        std::set<std::string> touched;
        for (const auto &d: pair.second.balanceDelta) touched.insert(d.first);
        for (const auto &d: pair.second.bonusDelta) touched.insert(d.first);
        for (const auto &cur: touched) {
            const long double balDelta = pair.second.balanceDelta.count(cur)
                    ? pair.second.balanceDelta.at(cur) : 0.0L;
            const long double bonusDelta = pair.second.bonusDelta.count(cur)
                    ? pair.second.bonusDelta.at(cur) : 0.0L;
            if (balDelta == 0.0L && bonusDelta == 0.0L) continue; // no change
            running.add(cur, balDelta, bonusDelta);
            rows.push_back(cur + ";" + pair.first + ";" + running.amounts(cur));
        }
    }
    // Fully stale export: no slot at or after the cut, the opening state
    // stands alone (the caller carries it flat across the whole window).
    if (fromEpoch > 0 && !openingEmitted) {
        emitSubDailyOpeningState(running, windowKeyFromEpoch(fromEpoch), rows);
    }
    return rows;
}
