// TransactionManager: set and append rows, the append-key dedup, the BlockPit
// overlap check and the row removal.

#include <set>
#include <stdexcept>
#include <algorithm>
#include <functional>
#include <ctime>
#include "TransactionManager.h"
#include "RowSource.h"
#include "FileLog.h"
#include "ParseBudget.h"
#include <cmath>
#include <regex>
#include <cstdlib>
#include <cstdio>

void TransactionManager::setTransactions(std::vector<BaseTransaction> &transactions_, Mode mode) {
    std::lock_guard<std::mutex> lock(mutex);
    if (transactions_.empty()) throw std::invalid_argument("Transactions is empty");

    currentMode = mode;
    switch (mode) {
        case CDC:
        case Kraken:
        case BlockPit:
        case Default:
            transactions = transactions_;
            hasTxData = true;
            break;
        case Card:
        case CurveCard:
            cardTransactions = transactions_;
            hasCardTxData = true;
            break;
        case Custom:
            throw std::invalid_argument("Custom mode not implemented");
        case OwnExport:
        case TradeRepublic:
        case Flatex:
            // Imported through their own restore / statement paths, never set here.
            break;
    }

    // The append contract's bookkeeping mirrors the bucket content: a
    // REPLACE rebuilds exactly this bucket's key set (the other bucket's
    // bookkeeping stays), so a later append dedups against what the manager
    // actually holds - and the single-file import path (a fresh manager) is
    // untouched, its rows are never filtered.
    if (mode == Mode::Card || mode == Mode::CurveCard) {
        appendCardKeys_.clear();
        registerAppendKeys(true, transactions_);
    } else {
        appendCryptoKeys_.clear();
        registerAppendKeys(false, transactions_);
    }
}

std::string TransactionManager::withoutTrailingIsin(const std::string &text) {
    static const std::regex isin("(^| )[A-Z]{2}[A-Z0-9]{9}[0-9]$");
    std::smatch m;
    if (!std::regex_search(text, m, isin)) return text;
    return text.substr(0, static_cast<size_t>(m.position(0)));
}

TransactionManager::AppendKey TransactionManager::appendKeyOf(const BaseTransaction &tx, bool exportPrecision) {
    const TransactionData d = tx.getTransactionData();
    AppendKey k;
    const std::tm &t = d.transactionDate;
    k.time = (((((static_cast<long long>(t.tm_year) * 12) + t.tm_mon) * 31 + t.tm_mday) * 24
               + t.tm_hour) * 60 + t.tm_min) * 60 + (exportPrecision ? 0 : t.tm_sec);
    k.description = d.description;
    // A mapped row's text may carry the ISIN the import appends to income
    // rows (older imports did not): the key reads the text without it, so
    // both match.
    const std::string &hash = tx.getTransactionHash();
    if (RowHash::isMapped(hash)) k.description = withoutTrailingIsin(k.description);
    const long double amount = tx.getAmount();
    k.amount = (amount != amount) ? 0.0L : amount;   // NaN guard: total ordering
    if (exportPrecision) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.10g", static_cast<double>(k.amount));
        k.amount = std::strtold(buf, nullptr);
    }
    k.currency = tx.getCurrencyType();
    return k;
}

bool TransactionManager::hasAppendKey(bool isCard, const BaseTransaction &tx) const {
    const auto &keys = isCard ? appendCardKeys_ : appendCryptoKeys_;
    return keys.count(appendKeyOf(tx, restoredBase_)) > 0;
}

void TransactionManager::registerAppendKeys(bool isCard, const std::vector<BaseTransaction> &txs) {
    auto &keys = isCard ? appendCardKeys_ : appendCryptoKeys_;
    for (const auto &tx: txs) keys.insert(appendKeyOf(tx, restoredBase_));
}

size_t TransactionManager::appendTransactions(std::vector<BaseTransaction> &txs, Mode mode, bool dedup) {
    std::lock_guard<std::mutex> lock(mutex);
    if (txs.empty()) return 0;
    if (mode == Mode::Custom) throw std::invalid_argument("Custom mode not implemented");
    // Checked before the bucket changes: rows added but never booked would
    // still count as duplicates on the next import of the same file.
    if (ParseBudget::exceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: append not booked");
        ParseBudget::markCut(ParseBudget::unprocessedRows() + static_cast<int>(txs.size()));
        return 0;
    }
    const bool card = (mode == Mode::Card || mode == Mode::CurveCard);
    auto &bucket = card ? cardTransactions : transactions;

    // Exact-tuple dedup at append time: a row identical to one already in
    // this bucket is a counted skip - never an invisible double account
    // (overlapping selections stay honest; exact only, never fuzzy).
    std::vector<BaseTransaction> fresh;
    size_t duplicates = 0;
    for (auto &tx: txs) {
        if (dedup && hasAppendKey(card, tx)) {
            ++duplicates;
            continue;
        }
        fresh.push_back(tx);
    }
    if (dedup && !card) duplicates += dropBlockPitOverlaps(fresh, mode == Mode::BlockPit);
    appendedDuplicateSkips_ += duplicates;
    if (fresh.empty()) {
        FileLog::i("TransactionManager",
                   "Append: all " + std::to_string(duplicates) +
                   " row(s) are duplicates of existing rows, nothing added");
        return 0;
    }

    const size_t begin = bucket.size();
    bucket.insert(bucket.end(), fresh.begin(), fresh.end());
    if (card) {
        hasCardTxData = true;
    } else {
        hasTxData = true;
    }
    registerAppendKeys(card, fresh);

    // Incremental wallet build over the NEW rows only (see the range
    // comment on addCardTransactionsToWallets): getCurrenciesFromTxs and
    // createWallets are additive/idempotent, removeEmptyWallets only removes
    // wallets that are still empty and unreferenced.
    getCurrenciesFromTxs();
    createWallets();
    if (card) {
        addCardTransactionsToWallets(begin, fresh.size());
    } else if (mode == Mode::BlockPit) {
        addBlockPitTransactionsToWallets(begin, fresh.size());
    } else {
        addCDCTransactionsToWallets(begin, fresh.size());
    }
    removeEmptyWallets();
    FileLog::i("TransactionManager", "Append: added " + std::to_string(fresh.size()) +
             " row(s), skipped " + std::to_string(duplicates) + " duplicate(s)");
    return fresh.size();
}

namespace {

// A BlockPit row: its parser keeps the source in the notes (after a
// currency code when the row was in another fiat). The row-source guess
// owns that rule.
bool isBlockPitRow(const BaseTransaction &tx) {
    return guessRowSource(tx.getTransactionHash(), tx.getNotes(), tx.getTransactionTypeString(), false) ==
           RowSourceTag::kBlockPit;
}

struct Leg {
    std::string coin;
    long double amount;
    long long time;
};

// Terra's tickers moved on 2022-05-28: the old coin went from LUNA to LUNC,
// the new one took LUNA (Crypto.com: LUNA2). BlockPit names old rows by the
// later tickers, an exchange export by those of the day.
std::string laterTicker(const std::string &coin, long long time) {
    constexpr long long kTerraRename = 1653696000;   // 2022-05-28 00:00 UTC
    if (coin != "LUNA") return coin;
    return time < kTerraRename ? "LUNC" : "LUNA2";
}

// The coin movements of a row (fiat sides left out): the row's own coin,
// and the to-side of a swap (out) or a fiat purchase into a coin (in).
std::vector<Leg> coinLegs(const BaseTransaction &tx) {
    std::tm date = tx.getTransactionData().transactionDate;
    const long long time = static_cast<long long>(timegm(&date));
    std::vector<Leg> legs;
    if (!BaseTransaction::isFiatCurrency(tx.getCurrencyType()) && tx.getAmount() != 0.0L)
        legs.push_back({laterTicker(tx.getCurrencyType(), time), tx.getAmount(), time});
    const std::string &to = tx.getToCurrencyType();
    if (!to.empty() && !BaseTransaction::isFiatCurrency(to) && tx.getToAmount() > 0.0L) {
        if (tx.getTransactionType() == STRING) legs.push_back({laterTicker(to, time), -tx.getToAmount(), time});
        else if (tx.getTransactionType() == viban_purchase) legs.push_back({laterTicker(to, time), tx.getToAmount(), time});
    }
    return legs;
}

bool sameLeg(const Leg &a, const Leg &b) {
    const long double tolerance = std::max(1e-8L, std::fabs(a.amount) * 1e-6L);
    return a.coin == b.coin && std::llabs(a.time - b.time) <= 60 && std::fabs(a.amount - b.amount) <= tolerance;
}

} // namespace

size_t TransactionManager::dropBlockPitOverlaps(std::vector<BaseTransaction> &fresh, bool freshIsBlockPit) {
    // BlockPit gathers the exchanges' rows: next to an exchange's own
    // export every trade would count twice. An exchange row goes when
    // every coin leg of it has a BlockPit leg of the same coin and signed
    // amount within a minute (each BlockPit leg matches once); a row only
    // partly matched stays whole.
    std::vector<Leg> blockPit;
    for (const auto &tx: freshIsBlockPit ? fresh : transactions)
        if (freshIsBlockPit || isBlockPitRow(tx))
            for (const auto &leg: coinLegs(tx)) blockPit.push_back(leg);
    if (blockPit.empty()) return 0;
    std::vector<bool> used(blockPit.size(), false);
    auto covered = [&](const BaseTransaction &tx) {
        const auto legs = coinLegs(tx);
        if (legs.empty()) return false;
        std::vector<size_t> taken;
        for (const auto &leg: legs) {
            size_t hit = blockPit.size();
            for (size_t i = 0; i < blockPit.size(); ++i) {
                if (used[i] || std::find(taken.begin(), taken.end(), i) != taken.end()) continue;
                if (sameLeg(leg, blockPit[i])) {
                    hit = i;
                    break;
                }
            }
            if (hit == blockPit.size()) return false;
            taken.push_back(hit);
        }
        for (size_t i: taken) used[i] = true;
        return true;
    };
    size_t dropped = 0;
    if (freshIsBlockPit) {
        std::set<int> ids;
        for (const auto &tx: transactions)
            if (!isBlockPitRow(tx) && covered(tx)) ids.insert(tx.getTransactionId());
        if (!ids.empty()) {
            dropped = removeTransactionsWhere(
                    [&](const BaseTransaction &tx) { return ids.count(tx.getTransactionId()) > 0; },
                    "already in the BlockPit export");
        }
    } else {
        const auto before = fresh.size();
        fresh.erase(std::remove_if(fresh.begin(), fresh.end(), covered), fresh.end());
        dropped = before - fresh.size();
    }
    if (dropped > 0) {
        FileLog::i("TransactionManager", std::to_string(dropped) +
                                                 " exchange row(s) left out: the BlockPit export holds them");
    }
    return dropped;
}

size_t TransactionManager::removeTransactionsByHashPrefix(const std::string &prefix) {
    std::lock_guard<std::mutex> lock(mutex);
    return removeTransactionsWhere(
            [&](const BaseTransaction &tx) { return tx.getTransactionHash().compare(0, prefix.size(), prefix) == 0; },
            "with hash prefix " + prefix);
}

size_t TransactionManager::removeTransactionsWhere(const std::function<bool(const BaseTransaction &)> &matches,
                                                   const std::string &what) {
    std::vector<int> ids;
    size_t removed = 0;
    for (auto *bucket: {&transactions, &cardTransactions}) {
        for (const auto &tx: *bucket) {
            if (matches(tx)) ids.push_back(tx.getTransactionId());
        }
        const auto before = bucket->size();
        bucket->erase(std::remove_if(bucket->begin(), bucket->end(), matches), bucket->end());
        removed += before - bucket->size();
    }
    if (removed == 0) return 0;

    // A row can sit in more than one wallet (the outside wallet of a
    // transfer, the EUR side of an exchange): undo it in every map.
    for (auto *map: {&wallets, &outWallets, &cardWallets}) {
        for (auto &[name, wallet]: *map) {
            for (int id: ids) {
                BaseTransaction probe;
                TransactionStruct s;
                s.transactionId = id;
                probe.setTransactionData(s);
                wallet.removeTransaction(probe);
            }
        }
    }

    // The append bookkeeping mirrors the buckets again.
    appendCryptoKeys_.clear();
    appendCardKeys_.clear();
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);

    std::set<std::string> used;
    for (const auto &tx: transactions) used.insert(tx.getCurrencyType());
    for (const auto &[name, wallet]: wallets) {
        if (!wallet.getTransactions().empty()) used.insert(name);
    }
    currencies.erase(std::remove_if(currencies.begin(), currencies.end(),
                                    [&](const std::string &c) { return !used.count(c); }),
                     currencies.end());
    removeEmptyWallets();
    if (transactions.empty()) hasTxData = false;
    if (cardTransactions.empty()) hasCardTxData = false;
    FileLog::i("TransactionManager", "Removed " + std::to_string(removed) + " row(s) " + what);
    return removed;
}
