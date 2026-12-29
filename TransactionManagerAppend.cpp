// TransactionManager: set and append rows, the append-key dedup, the BlockPit
// overlap check and the row removal.

#include <set>
#include <stdexcept>
#include <algorithm>
#include <functional>
#include <ctime>
#include "TransactionManager.h"
#include "Depot.h"
#include "RowSource.h"
#include "TradeRepublic.h"
#include "Transaction/Bitpanda.h"
#include "FileLog.h"
#include "Util/Date.h"
#include "ParseBudget.h"
#include "Util/Cents.h"
#include "Spending.h"
#include <cmath>
#include <regex>
#include <cstdlib>
#include <cstdio>

void TransactionManager::setTransactions(std::vector<BaseTransaction> &transactions_, Mode mode) {
    std::lock_guard<std::mutex> lock(mutex);
    if (transactions_.empty()) throw std::invalid_argument("Transactions is empty");

    currentMode = mode;
    // The booked rows are replaced: none of them takes part.
    if (mode == Mode::BitpandaCsv) pairSetAsideCash(transactions_, false);
    switch (mode) {
        case CDC:
        case Kraken:
        case BlockPit:
        case BitpandaCsv:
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
        curvePaid_.clear();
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
    // As the save holds it: a row loaded and the same row parsed are one key.
    const long double amount = static_cast<double>(tx.getAmount());
    k.amount = (amount != amount) ? 0.0L : amount;   // NaN guard: total ordering
    if (exportPrecision) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.10g", static_cast<double>(k.amount));
        k.amount = std::strtold(buf, nullptr);
    }
    k.currency = tx.getCurrencyType();
    k.reference = RowHash::chainReference(hash);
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
    const auto givenBefore = mode == Mode::BitpandaCsv ? Bitpanda::splitsIn(transactions) : std::map<std::string, Bitpanda::GivenShares>{};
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
    if (dedup && card) duplicates += dropCurveOverlaps(fresh);
    if (dedup && !card) duplicates += dropBlockPitOverlaps(fresh, mode == Mode::BlockPit);
    appendedDuplicateSkips_ += duplicates;
    if (fresh.empty()) {
        FileLog::i("TransactionManager",
                   "Append: all " + std::to_string(duplicates) +
                   " row(s) are duplicates of existing rows, nothing added");
        if (mode == Mode::BitpandaCsv) settleGivenShares(givenBefore, txs);
        return 0;
    }

    if (mode == Mode::BitpandaCsv) pairSetAsideCash(fresh, true);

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
    } else if (mode == Mode::BlockPit || mode == Mode::BitpandaCsv) {
        addBlockPitTransactionsToWallets(begin, fresh.size());
    } else {
        addCDCTransactionsToWallets(begin, fresh.size());
    }
    if (mode == Mode::BitpandaCsv) settleGivenShares(givenBefore, txs);
    if (!card) redrawSwapCosts();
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

// The exchange an own export and BlockPit's copy of it can both hold rows
// of beyond the coins they trade; "" = none.
std::string sharedExchange(const BaseTransaction &tx) {
    return Bitpanda::holdsRow(tx.getTransactionData()) ? "bitpanda" : "";
}

// The movements of a row: its own coin, and the to-side of a swap (out) or
// a fiat purchase into a coin (in). The cash side of a trade is left out; a
// row that moves nothing but cash is a leg of its exchange.
std::vector<Leg> legsOf(const BaseTransaction &tx) {
    std::tm date = tx.getTransactionData().transactionDate;
    const long long time = DateUtil::utcSeconds(date);
    std::vector<Leg> legs;
    if (!BaseTransaction::isFiatCurrency(tx.getCurrencyType()) && tx.getAmount() != 0.0L)
        legs.push_back({laterTicker(tx.getCurrencyType(), time), tx.getAmount(), time});
    const std::string &to = tx.getToCurrencyType();
    if (!to.empty() && !BaseTransaction::isFiatCurrency(to) && tx.getToAmount() > 0.0L) {
        if (tx.getTransactionType() == STRING) legs.push_back({laterTicker(to, time), -tx.getToAmount(), time});
        else if (tx.getTransactionType() == viban_purchase) legs.push_back({laterTicker(to, time), tx.getToAmount(), time});
    }
    if (legs.empty() && to.empty() && tx.getAmount() != 0.0L) {
        const std::string exchange = sharedExchange(tx);
        if (!exchange.empty()) legs.push_back({tx.getCurrencyType() + "@" + exchange, tx.getAmount(), time});
    }
    return legs;
}

bool sameAmount(long double a, long double b) {
    return std::fabs(a - b) <= std::max(1e-8L, std::fabs(a) * 1e-6L);
}

// The amounts differ by exactly [fee]: one file counts it in, the other does not.
bool apartBy(long double a, long double b, long double fee) {
    return fee > 0.0L && sameAmount(std::fabs(a - b), fee);
}

// The fee [tx] paid in [coin]; 0 = none. A loaded or restored row has it in its notes only.
long double feeIn(const BaseTransaction &tx, const std::string &coin) {
    return tx.getFeeAsset() == coin ? tx.getFeeAmount() : notesOwnFee(tx.getNotes(), coin);
}

bool sameLeg(const Leg &a, const Leg &b) {
    return a.coin == b.coin && std::llabs(a.time - b.time) <= 60 && sameAmount(a.amount, b.amount);
}

// The exchange's own id of a row, which BlockPit copies; "" = none kept.
std::string exchangeId(const BaseTransaction &tx) {
    const std::string &hash = tx.getTransactionHash();
    const std::string prefix = Bitpanda::kHashPrefix;
    return hash.rfind(prefix, 0) == 0 ? hash.substr(prefix.size()) : "";
}

// The movements BlockPit holds, each to be matched once.
class BlockPitLegs {
public:
    void add(const BaseTransaction &tx) {
        const std::string &id = tx.getTransactionHash();
        const std::string place = Depot::exchangeOf(Depot::keyOf(tx.getTransactionData()));
        for (const auto &leg: legsOf(tx)) {
            if (!id.empty()) byId[id].push_back(legs.size());
            byMinute[{leg.coin, minuteOf(leg.time)}].push_back(legs.size());
            legs.push_back({leg, sharedExchange(tx), place, feeIn(tx, leg.coin), tx.getTransactionType()});
        }
    }

    [[nodiscard]] bool empty() const { return legs.empty(); }

    //! The row BlockPit copied under the exchange's own id: the ticker may
    //! differ (BlockPit renames coins), so its amounts tell the legs.
    bool takeById(const BaseTransaction &tx) {
        const auto hit = byId.find(exchangeId(tx));
        if (hit == byId.end()) return false;
        for (const auto &leg: legsOf(tx)) {
            for (size_t i: hit->second) {
                if (legs[i].used || !sameAmount(leg.amount, legs[i].leg.amount)) continue;
                legs[i].used = true;
                if (legs[i].leg.coin != leg.coin) renamed[leg.coin] = legs[i].leg.coin;
                else sameName.insert(leg.coin);
                break;
            }
        }
        return true;
    }

    //! A synced address's row under its chain transaction id. BlockPit gives
    //! both ends of a transfer that id: the side with this row's sign, and an
    //! amount that differs by no more than the network fee.
    bool takeByChainId(const BaseTransaction &tx) {
        const std::string id = RowHash::chainReference(tx.getTransactionHash());
        const auto hit = id.empty() ? byId.end() : byId.find(id);
        if (hit == byId.end()) return false;
        for (const auto &leg: legsOf(tx)) {
            for (size_t i: hit->second) {
                Held &held = legs[i];
                if (held.used || held.leg.coin != leg.coin || (held.leg.amount < 0) != (leg.amount < 0)) continue;
                if (!sameAmount(leg.amount, held.leg.amount) && !apartBy(leg.amount, held.leg.amount, held.fee)) continue;
                return held.used = true;
            }
        }
        return false;
    }

    //! How sure a match by legs is, the surest first.
    enum class Match { SameExchange, UnnamedPlace, FeeApart };

    //! Every leg of the row has one here; a row only partly matched takes
    //! none. An equal row at another exchange is another row.
    bool takeByLegs(const BaseTransaction &tx, Match match) {
        const std::string place = Depot::exchangeOf(Depot::keyOf(tx.getTransactionData()));
        const auto fits = [&](const Leg &leg, const Held &held) {
            const bool same = !place.empty() && place == held.place;
            if (match == Match::UnnamedPlace) return (place.empty() || held.place.empty()) && sameLeg(leg, held.leg);
            if (!same) return false;
            if (match == Match::SameExchange) return sameLeg(leg, held.leg);
            return leg.coin == held.leg.coin && std::llabs(leg.time - held.leg.time) <= 60 &&
                   (sameAmount(leg.amount, held.leg.amount) || apartBy(leg.amount, held.leg.amount, held.fee) ||
                    apartBy(leg.amount, held.leg.amount, feeIn(tx, leg.coin)));
        };
        std::vector<size_t> taken;
        for (const auto &leg: legsOf(tx)) {
            // A minute apart at most: the leg's own minute and the two beside it. The first leg added wins.
            size_t hit = legs.size();
            for (long long minute = minuteOf(leg.time) - 1; minute <= minuteOf(leg.time) + 1; ++minute) {
                const auto near = byMinute.find({leg.coin, minute});
                if (near == byMinute.end()) continue;
                for (const size_t i: near->second) {
                    if (i >= hit) break;
                    if (legs[i].used || !fits(leg, legs[i]) || std::find(taken.begin(), taken.end(), i) != taken.end()) continue;
                    hit = i;
                }
            }
            if (hit == legs.size()) return false;
            taken.push_back(hit);
        }
        for (size_t i: taken) legs[i].used = true;
        return !taken.empty();
    }

    //! A stock split BlockPit dates some days off.
    bool takeSplit(const BaseTransaction &tx) {
        constexpr long long kSplitReach = 7 * 86400LL;
        if (tx.getTransactionType() != stock_split) return false;
        const auto own = legsOf(tx);
        if (own.size() != 1) return false;
        for (auto &held: legs) {
            if (held.used || held.type != stock_split || held.leg.coin != own[0].coin ||
                std::llabs(held.leg.time - own[0].time) > kSplitReach || !sameAmount(own[0].amount, held.leg.amount))
                continue;
            return held.used = true;
        }
        return false;
    }

    //! A coin BlockPit carries under its later name from the start: the
    //! exchange's rename of it (both legs, the same amount) moves nothing.
    void takeRenames(const std::vector<const BaseTransaction *> &rows, std::vector<bool> &gone) const {
        for (size_t out = 0; out < rows.size(); ++out) {
            if (gone[out] || rows[out]->getTransactionType() != crypto_wallet_swap_debited) continue;
            const auto to = renamed.find(rows[out]->getCurrencyType());
            if (to == renamed.end() || exchangeId(*rows[out]).empty()) continue;
            const auto time = legsOf(*rows[out]).front().time;
            for (size_t in = 0; in < rows.size(); ++in) {
                if (gone[in] || rows[in]->getTransactionType() != crypto_wallet_swap_credited ||
                    exchangeId(*rows[in]).empty() || rows[in]->getCurrencyType() != to->second ||
                    !sameAmount(rows[in]->getAmount(), -rows[out]->getAmount()) ||
                    legsOf(*rows[in]).front().time != time)
                    continue;
                gone[out] = gone[in] = true;
                break;
            }
        }
    }

    //! [tx] with its coins under BlockPit's names; false = none differs. A
    //! ticker BlockPit keeps for some rows is no rename.
    bool rename(BaseTransaction &tx) const {
        if (exchangeId(tx).empty()) return false;
        const auto nameOf = [&](const std::string &coin) {
            const auto it = renamed.find(coin);
            return it == renamed.end() || sameName.count(coin) > 0 ? coin : it->second;
        };
        const std::string coin = nameOf(tx.getCurrencyType()), to = nameOf(tx.getToCurrencyType());
        if (coin == tx.getCurrencyType() && to == tx.getToCurrencyType()) return false;
        tx.setCurrencyType(coin);
        tx.setToCurrencyType(to);
        return true;
    }

    //! BlockPit's collective staking rows: one row over the exchange's many
    //! small payouts. The payouts up to its time that nothing matched go
    //! when their sum is exactly its amount.
    void takeCollected(const std::vector<const BaseTransaction *> &rows, std::vector<bool> &gone) {
        std::vector<size_t> collective;
        for (size_t i = 0; i < legs.size(); ++i)
            if (!legs[i].used && legs[i].type == crypto_earn_interest_paid && !legs[i].exchange.empty() && legs[i].leg.amount > 0.0L)
                collective.push_back(i);
        std::stable_sort(collective.begin(), collective.end(),
                         [&](size_t a, size_t b) { return legs[a].leg.time < legs[b].leg.time; });
        for (size_t c: collective) {
            const Leg &whole = legs[c].leg;
            std::vector<size_t> parts;
            long double sum = 0.0L;
            for (size_t r = 0; r < rows.size(); ++r) {
                if (gone[r] || rows[r]->getTransactionType() != crypto_earn_interest_paid ||
                    sharedExchange(*rows[r]) != legs[c].exchange)
                    continue;
                const auto own = legsOf(*rows[r]);
                if (own.size() != 1 || own[0].coin != whole.coin || own[0].time > whole.time + 60) continue;
                parts.push_back(r);
                sum += own[0].amount;
            }
            if (parts.size() < 2 || std::fabs(sum - whole.amount) > 5e-9L) continue;
            legs[c].used = true;
            for (size_t r: parts) gone[r] = true;
        }
    }

private:
    struct Held {
        Leg leg;
        std::string exchange;
        std::string place;      // Depot::exchangeOf; "" = only the user could name it
        long double fee = 0;    // in the leg's own coin
        TransactionType type = NONE;
        bool used = false;
    };
    static long long minuteOf(long long time) { return time >= 0 ? time / 60 : -((59 - time) / 60); }

    std::vector<Held> legs;
    std::map<std::string, std::vector<size_t>> byId;
    std::map<std::pair<std::string, long long>, std::vector<size_t>> byMinute;   // coin + minute -> legs, ascending
    std::map<std::string, std::string> renamed;   // the exchange's ticker -> BlockPit's
    std::set<std::string> sameName;   // tickers an id match found unchanged
};

// The ids of [rows] BlockPit holds too. [booked] = rows of earlier imports no
// BlockPit row matched one by one: a collective row may cover some of them
// together with new ones.
std::set<int> heldByBlockPit(BlockPitLegs &blockPit, std::vector<const BaseTransaction *> rows,
                             const std::vector<const BaseTransaction *> &booked = {}) {
    // The ids first: a match by amount must not take a leg an id names.
    std::vector<bool> gone(rows.size(), false);
    for (size_t i = 0; i < rows.size(); ++i) gone[i] = blockPit.takeById(*rows[i]) || blockPit.takeByChainId(*rows[i]);
    // The surest matches of all rows before the next kind: a guess must not take a leg another row fits better.
    for (const auto match: {BlockPitLegs::Match::SameExchange, BlockPitLegs::Match::UnnamedPlace, BlockPitLegs::Match::FeeApart})
        for (size_t i = 0; i < rows.size(); ++i)
            if (!gone[i]) gone[i] = blockPit.takeByLegs(*rows[i], match);
    for (size_t i = 0; i < rows.size(); ++i)
        if (!gone[i]) gone[i] = blockPit.takeSplit(*rows[i]);
    blockPit.takeRenames(rows, gone);
    rows.insert(rows.end(), booked.begin(), booked.end());
    gone.resize(rows.size(), false);
    blockPit.takeCollected(rows, gone);
    std::set<int> ids;
    std::map<int, const BaseTransaction *> byId;
    for (const auto *tx: rows) byId[tx->getTransactionId()] = tx;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!gone[i]) continue;
        const BaseTransaction &tx = *rows[i];
        ids.insert(tx.getTransactionId());
        // A mapped or Trade Republic trade is two rows, the cash booked just
        // before the asset: BlockPit's trade moves that cash itself.
        const std::string &hash = tx.getTransactionHash();
        if (!RowHash::isMapped(hash) && !TrStatement::isTradeRepublicHash(hash)) continue;
        const auto cash = byId.find(tx.getTransactionId() - 1);
        if (cash == byId.end() || cash->second->getTransactionHash() != hash ||
            !BaseTransaction::isFiatCurrency(cash->second->getCurrencyType()))
            continue;
        std::tm a = tx.getTransactionData().transactionDate, b = cash->second->getTransactionData().transactionDate;
        if (DateUtil::utcSeconds(a) == DateUtil::utcSeconds(b)) ids.insert(cash->first);
    }
    return ids;
}

} // namespace

void TransactionManager::pairSetAsideCash(std::vector<BaseTransaction> &fresh, bool withBooked) {
    constexpr long long kReach = 366 * 86400LL;
    struct Move {
        BaseTransaction *row;
        bool booked;
        long long time;
        long long cents;
        bool used = false;
    };
    std::vector<Move> moves;
    const auto collect = [&](std::vector<BaseTransaction> &rows, bool booked) {
        for (auto &tx: rows) {
            if (tx.getSource() != RowSourceTag::kBitpanda || tx.getTransactionType() != crypto_transfer ||
                tx.isExcludedFromTotals() || !BaseTransaction::isFiatCurrency(tx.getCurrencyType()))
                continue;
            std::tm date = tx.getTransactionData().transactionDate;
            moves.push_back({&tx, booked, DateUtil::utcSeconds(date), Cents::of(tx.getAmount())});
        }
    };
    if (withBooked) collect(transactions, true);
    collect(fresh, false);
    std::stable_sort(moves.begin(), moves.end(), [](const Move &a, const Move &b) { return a.time < b.time; });
    const auto settle = [&](Move &move) {
        move.used = true;
        move.row->setExcludedFromTotals(true);
        if (!move.booked) return;
        const auto wallet = wallets.find(move.row->getCurrencyType());
        if (wallet == wallets.end()) return;
        wallet->second.removeTransaction(*move.row);
        wallet->second.addTransaction(*move.row);
    };
    for (size_t o = 0; o < moves.size(); ++o) {
        Move &out = moves[o];
        if (out.used || out.cents >= 0) continue;
        const auto candidate = [&](const Move &in) {
            return !in.used && in.cents > 0 && in.row->getCurrencyType() == out.row->getCurrencyType() &&
                   in.time - out.time <= kReach;
        };
        std::vector<size_t> back;
        for (size_t i = o + 1; i < moves.size() && back.empty(); ++i)
            if (candidate(moves[i]) && moves[i].cents == -out.cents) back.push_back(i);
        // An order filled in part or split: its parts return within a minute.
        for (size_t i = o + 1; i < moves.size() && back.empty(); ++i) {
            if (!candidate(moves[i])) continue;
            std::vector<size_t> parts;
            long long sum = 0;
            for (size_t j = i; j < moves.size() && moves[j].time - moves[i].time <= 60; ++j) {
                if (!candidate(moves[j])) continue;
                parts.push_back(j);
                sum += moves[j].cents;
            }
            if (sum == -out.cents) back = parts;
        }
        if (back.empty()) continue;
        settle(out);
        for (size_t i: back) settle(moves[i]);
    }
}

void TransactionManager::settleGivenShares(const std::map<std::string, Bitpanda::GivenShares> &known,
                                           const std::vector<BaseTransaction> &file) {
    auto now = Bitpanda::splitsIn(transactions);
    const auto inFile = Bitpanda::splitsIn(file);
    // A split this file proves by its prices, booked as a gift before.
    for (const auto &tx: file)
        if (tx.getTransactionType() == stock_split) now[tx.getTransactionHash()] = Bitpanda::GivenShares::Split;
    if (now.empty()) return;
    const std::string mark = std::string(" | ") + Bitpanda::kUnclearSplit;
    for (auto &tx: transactions) {
        const auto hit = tx.getTransactionType() == crypto_airdrop_credited ? now.find(tx.getTransactionHash()) : now.end();
        if (hit == now.end()) continue;
        const size_t marked = tx.getNotes().find(mark);
        if (hit->second == Bitpanda::GivenShares::Split) {
            rebook(tx, [&](TransactionStruct &s) {
                s.transactionTypeString = "stock_split";
                s.transactionType = stock_split;
                s.amountBonus = 0.0L;
                if (marked != std::string::npos) s.notes.erase(marked, mark.size());
            });
        } else if (marked == std::string::npos && known.count(hit->first) == 0 && inFile.count(hit->first) == 0) {
            // No file held both the shares and the gift: its parser could not judge it.
            rebook(tx, [&](TransactionStruct &s) { s.notes += mark; });
        }
    }
}

size_t TransactionManager::dropBookedBlockPitOverlaps(int firstNewId) {
    BlockPitLegs blockPit;
    std::vector<const BaseTransaction *> rows;
    for (const auto &tx: transactions) {
        if (isBlockPitRow(tx)) blockPit.add(tx);
        else if (tx.getTransactionId() >= firstNewId) rows.push_back(&tx);
    }
    if (blockPit.empty() || rows.empty()) return 0;
    const std::set<int> ids = heldByBlockPit(blockPit, rows);
    if (ids.empty()) return 0;
    const auto trades = std::count_if(rows.begin(), rows.end(), [&](const BaseTransaction *tx) {
        return ids.count(tx->getTransactionId()) > 0 && !BaseTransaction::isFiatCurrency(tx->getCurrencyType());
    });
    removeTransactionsWhere([&](const BaseTransaction &tx) { return ids.count(tx.getTransactionId()) > 0; },
                            "already in the BlockPit export");
    return static_cast<size_t>(trades);
}

size_t TransactionManager::dropBlockPitOverlaps(std::vector<BaseTransaction> &fresh, bool freshIsBlockPit) {
    // BlockPit gathers the exchanges' rows: next to an exchange's own
    // export every trade would count twice. An exchange row goes when
    // BlockPit names its id, or when every leg of it has a BlockPit leg of
    // the same coin and signed amount within a minute.
    BlockPitLegs blockPit;
    for (const auto &tx: freshIsBlockPit ? fresh : transactions)
        if (freshIsBlockPit || isBlockPitRow(tx)) blockPit.add(tx);
    if (blockPit.empty()) return 0;
    std::vector<const BaseTransaction *> rows;
    for (const auto &tx: freshIsBlockPit ? transactions : fresh)
        if (!freshIsBlockPit || !isBlockPitRow(tx)) rows.push_back(&tx);
    std::vector<const BaseTransaction *> booked;
    if (!freshIsBlockPit)
        for (const auto &tx: transactions) if (!isBlockPitRow(tx)) booked.push_back(&tx);
    const std::set<int> ids = heldByBlockPit(blockPit, rows, booked);
    const auto matched = [&](const BaseTransaction &tx) { return ids.count(tx.getTransactionId()) > 0; };
    size_t dropped = 0;
    if (freshIsBlockPit) {
        if (!ids.empty()) dropped = removeTransactionsWhere(matched, "already in the BlockPit export");
        // The rows only the exchange has join BlockPit's name of their coin.
        std::vector<BaseTransaction> moved;
        std::set<int> movedIds;
        for (const auto &tx: transactions) {
            BaseTransaction copy = tx;
            if (isBlockPitRow(tx) || !blockPit.rename(copy)) continue;
            movedIds.insert(tx.getTransactionId());
            moved.push_back(std::move(copy));
        }
        if (!moved.empty()) {
            removeTransactionsWhere([&](const BaseTransaction &tx) { return movedIds.count(tx.getTransactionId()) > 0; },
                                    "booked again under the BlockPit export's name");
            fresh.insert(fresh.end(), moved.begin(), moved.end());
        }
    } else {
        const bool bookedGo = std::any_of(booked.begin(), booked.end(), [&](const BaseTransaction *tx) { return matched(*tx); });
        if (bookedGo) dropped = removeTransactionsWhere(matched, "already in the BlockPit export");
        const auto before = fresh.size();
        fresh.erase(std::remove_if(fresh.begin(), fresh.end(), matched), fresh.end());
        for (auto it = fresh.begin(); it != fresh.end();) {
            // Booked under the new name by an earlier import of the file.
            if (blockPit.rename(*it) && hasAppendKey(false, *it)) it = fresh.erase(it);
            else ++it;
        }
        dropped += before - fresh.size();
    }
    if (dropped > 0) {
        FileLog::i("TransactionManager", std::to_string(dropped) +
                                                 " exchange row(s) left out: the BlockPit export holds them");
    }
    return dropped;
}

namespace {

//! A payment settles within a week; some take a month.
constexpr long long kSettleDays = 7;
constexpr long long kLateSettleDays = 31;

//! One side of a payment that Curve charged to a card.
struct RoutedPay {
    const BaseTransaction *tx = nullptr;
    long long day = 0;
    long long cents = 0;
    std::string currency;
    std::string shop;
    bool paired = false;
};

std::string sourceOf(const BaseTransaction &tx) {
    if (!tx.getSource().empty()) return tx.getSource();
    const TransactionData d = tx.getTransactionData();
    return guessRowSource(d.transactionHash, d.notes, d.transactionTypeString, true);
}

//! [tx] as a card payment whose text says that Curve routed it.
bool cardSide(const BaseTransaction &tx, RoutedPay &out) {
    if (sourceOf(tx) != RowSourceTag::kCard) return false;
    const TransactionData d = tx.getTransactionData();
    const std::string shop = Spending::behindCurve(d.description, d.description);
    const long long cents = -Cents::of(d.nativeAmount);
    if (cents <= 0 || shop == d.description) return false;
    out = {&tx, DateUtil::epochDay(d.transactionDate), cents, d.notes.empty() ? "EUR" : d.notes, Spending::merchantKey(shop)};
    return true;
}

//! [tx] as a payment in Curve's own export, charged to whatever card.
bool curveSide(const BaseTransaction &tx, RoutedPay &out) {
    if (tx.isExcludedFromTotals() || sourceOf(tx) != RowSourceTag::kCurve) return false;
    const TransactionData d = tx.getTransactionData();
    const long long cents = Cents::of(d.amount);
    if (cents <= 0) return false;
    out = {&tx, DateUtil::epochDay(d.transactionDate), cents, d.currencyType, Spending::merchantKey(d.description)};
    return true;
}

//! Card statements cut a shop's name or add its town: one name starts the other.
bool sameShop(const RoutedPay &a, const RoutedPay &b) {
    const std::string &shorter = a.shop.size() < b.shop.size() ? a.shop : b.shop;
    const std::string &longer = a.shop.size() < b.shop.size() ? b.shop : a.shop;
    if (shorter.empty()) return false;
    return shorter == longer || (shorter.size() >= 4 && longer.compare(0, shorter.size(), shorter) == 0);
}

//! The card charged [card] for what Curve paid with [curve], [lo] to [hi] days
//! before; a day after it is the time zone.
bool samePayment(const RoutedPay &card, const RoutedPay &curve, long long lo, long long hi) {
    const long long days = card.day - curve.day;
    return !card.paired && !curve.paired && card.cents == curve.cents && card.currency == curve.currency && days >= lo && days <= hi;
}

} // namespace

size_t TransactionManager::dropCurveOverlaps(std::vector<BaseTransaction> &fresh) {
    std::vector<RoutedPay> cards, curves;
    std::set<int> gone;
    std::set<AppendKey> known;
    for (const auto &[id, key]: curvePaid_) known.insert(key);
    for (const auto *rows: {&cardTransactions, &fresh}) {
        for (const auto &tx: *rows) {
            RoutedPay pay;
            if (curveSide(tx, pay)) {
                if (curvePaid_.count(tx.getTransactionId()) == 0) curves.push_back(pay);
            } else if (cardSide(tx, pay)) {
                if (rows == &fresh && known.count(appendKeyOf(tx, restoredBase_)) > 0) gone.insert(tx.getTransactionId());
                else cards.push_back(pay);
            }
        }
    }
    const auto pair = [&](RoutedPay &card, RoutedPay &curve) {
        card.paired = curve.paired = true;
        gone.insert(card.tx->getTransactionId());
        curvePaid_.emplace(curve.tx->getTransactionId(), appendKeyOf(*card.tx, restoredBase_));
    };
    const auto byDay = [](const RoutedPay &a, const RoutedPay &b) { return a.day < b.day; };
    std::stable_sort(cards.begin(), cards.end(), byDay);
    std::stable_sort(curves.begin(), curves.end(), byDay);
    // The oldest open payment first: a later card row can still take the later one.
    for (const bool shop: {true, false}) {
        for (auto &card: cards) {
            const auto it = std::find_if(curves.begin(), curves.end(), [&](const RoutedPay &curve) {
                return samePayment(card, curve, -1, kSettleDays) && (!shop || sameShop(card, curve));
            });
            if (it != curves.end()) pair(card, *it);
        }
    }
    // A late one only for the same shop, and only when neither side has another
    // choice: the daily coffee of a month Curve's export does not hold is no late one.
    const auto late = [](const RoutedPay &card, const RoutedPay &curve) {
        return samePayment(card, curve, kSettleDays + 1, kLateSettleDays) && sameShop(card, curve);
    };
    std::vector<std::pair<RoutedPay *, RoutedPay *>> latePairs;
    for (auto &card: cards) {
        RoutedPay *only = nullptr;
        size_t choices = 0;
        for (auto &curve: curves) {
            if (!late(card, curve)) continue;
            ++choices;
            only = &curve;
        }
        if (choices != 1) continue;
        const auto rivals = std::count_if(cards.begin(), cards.end(), [&](const RoutedPay &other) { return late(other, *only); });
        if (rivals == 1) latePairs.emplace_back(&card, only);
    }
    for (const auto &[card, curve]: latePairs) pair(*card, *curve);
    if (gone.empty()) return 0;

    const auto matched = [&](const BaseTransaction &tx) { return gone.count(tx.getTransactionId()) > 0; };
    const auto before = fresh.size();
    fresh.erase(std::remove_if(fresh.begin(), fresh.end(), matched), fresh.end());
    size_t dropped = before - fresh.size();
    // Booked before Curve's export came, or by a version that kept both.
    if (gone.size() > dropped && std::any_of(cardTransactions.begin(), cardTransactions.end(), matched))
        dropped += removeTransactionsWhere(matched, "already in the Curve export");
    FileLog::i("TransactionManager", std::to_string(dropped) + " card row(s) left out: the Curve export holds them");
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
                // A coin swapped into itself has both its copies in one wallet.
                while (wallet.removeTransaction(probe)) {}
            }
        }
    }

    redrawSwapCosts();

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
