// See Depot.h for the contract.

#include "Depot.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

#include "FlatexNote.h"
#include "RowSource.h"
#include "SheetSerde.h"
#include "Util/Cents.h"
#include "Util/Date.h"
#include "Util/Util.h"

namespace Depot {
namespace {

//! Below this a balance is a float residue, not a holding.
constexpr double kResidue = 1e-9;

bool endsWith(const std::string &s, const std::string &end) {
    return s.size() > end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

std::string trimmed(const std::string &s) {
    const size_t from = s.find_first_not_of(' ');
    return from == std::string::npos ? std::string{} : s.substr(from, s.find_last_not_of(' ') - from + 1);
}

//! The places the app imports itself, by the name a BlockPit export gives them.
const std::map<std::string, std::string> &ownPlaces() {
    static const std::map<std::string, std::string> places = {
            {"Kraken", RowSourceTag::kKraken},
            {"Bitpanda", RowSourceTag::kBitpanda},
            {"Bitpanda Main", RowSourceTag::kBitpanda},
            {"Crypto.com App", RowSourceTag::kCdc},
            {"Trade Republic", RowSourceTag::kTradeRepublic},
            {"flatex", RowSourceTag::kFlatex},
            {"Flatex", RowSourceTag::kFlatex}};
    return places;
}

//! The label of a synced address: its rows read "<label> receive" and
//! "<label> send incl. fee"; "" = the row names none.
std::string addressLabel(const std::string &description) {
    for (const std::string end: {" receive", " send incl. fee"})
        if (endsWith(description, end)) return trimmed(description.substr(0, description.size() - end.size()));
    return {};
}

//! A trade of a coin against money.
struct Trade {
    std::string coin;
    long long cents = 0;
    bool sale = false;
    bool rated = true;   //!< false = in another currency without a EUR rate
};

std::optional<Trade> tradeOf(const BaseTransaction &tx, const TransactionData &d) {
    const TransactionType type = tx.getTransactionType();
    if (type != crypto_purchase && type != crypto_viban_exchange && type != viban_purchase) return std::nullopt;
    if (tx.isExcludedFromTotals()) return std::nullopt;
    // A buy out of the cash wallet stands under the cash, its coin on the to-side.
    const bool fromCash = BaseTransaction::isFiatCurrency(d.currencyType);
    Trade t;
    t.coin = fromCash ? d.toCurrencyType : d.currencyType;
    if (t.coin.empty() || BaseTransaction::isFiatCurrency(t.coin)) return std::nullopt;
    // The sources sign a sale's EUR differently; the coins that left tell.
    t.sale = !fromCash && d.amount < 0;
    const std::string code = rowNotesCurrency(d.transactionHash, d.notes);
    t.rated = code.empty() || code == "EUR";
    t.cents = Cents::of(std::fabs(static_cast<double>(d.nativeAmount)));
    return t;
}

//! The KESt a flatex note took from the account, whose cash no file books; 0 = another row.
long long taxCentsOf(const TransactionData &d) {
    return FlatexNote::isTaxHash(d.transactionHash) ? Cents::of(notesWithheld(d.notes)) : 0;
}

std::string eurOf(long long cents) { return SheetSerde::formatCents(static_cast<double>(cents) / 100.0); }

//! The place a wallet's row moved its coin at: what leaves, leaves the place that paid.
std::string placeOf(const TransactionData &d, long double delta, const Names &names) {
    return named(delta < 0 ? payerOf(d) : keyOf(d), names);
}

//! The place of a trade's money: it paid for a buy, a sale's arrived there.
std::string moneyPlaceOf(const Trade &trade, const TransactionData &d, const Names &names) {
    return named(trade.sale ? keyOf(d) : payerOf(d), names);
}

std::string balanceText(long double balance) {
    const double v = static_cast<double>(balance);
    return SheetSerde::formatDecimalSigned(std::fabs(v) < kResidue ? 0.0 : v);
}

} // namespace

std::string ofIntegration(const std::string &name) {
    std::string place = trimmed(name);
    if (place.empty()) return RowSourceTag::kBlockPit;
    for (const std::string end: {" _", " Depot"})
        if (endsWith(place, end)) place = trimmed(place.substr(0, place.size() - end.size()));
    // "Bitpanda Depot - Staking": the account inside one exchange.
    static const std::string kAccount = " Depot - ";
    if (const size_t at = place.find(kAccount); at != std::string::npos) place.replace(at, kAccount.size(), " ");
    const auto own = ownPlaces().find(place);
    return own == ownPlaces().end() ? place : own->second;
}

std::string exchangeOf(const std::string &depot) {
    for (const auto &[name, key]: ownPlaces())
        if (depot == key) return key;
    if (depot == "Bitpanda Staking") return RowSourceTag::kBitpanda;
    static const std::set<std::string> others = {"Binance", "Bitpanda Pro", "FTX", "Coinbase", "Coinbase Pro", "Bybit", "KuCoin",
                                                 "OKX", "Bitstamp", "Bitfinex", "Gate.io", "Huobi", "Gemini", "Bitvavo",
                                                 "Crypto.com Exchange"};
    return others.count(depot) > 0 ? depot : std::string{};
}

std::string keyOf(const TransactionData &d) {
    if (d.source == RowSourceTag::kBlockPit) return ofIntegration(d.description);
    const std::string &hash = d.transactionHash;
    if (!RowHash::isMapped(hash)) return d.source;
    if (hash.rfind("mp:onchain:", 0) == 0)
        if (const std::string label = addressLabel(d.description); !label.empty()) return label;
    const size_t a = hash.find(':') + 1;
    return std::string(RowSourceTag::kMapped) + ":" + hash.substr(a, hash.find(':', a) - a);
}

std::string payerOf(const TransactionData &d) {
    const std::string from = d.source == RowSourceTag::kBlockPit ? notesPaidFrom(d.notes) : std::string{};
    return from.empty() ? keyOf(d) : ofIntegration(from);
}

std::string named(const std::string &key, const Names &names) {
    std::string at = key;
    std::set<std::string> seen;   // two depots named after each other
    while (seen.insert(at).second) {
        const auto it = names.find(at);
        if (it == names.end()) break;
        at = it->second;
    }
    return at;
}

std::vector<std::string> nameLines(const std::map<std::string, Wallet> &wallets, const Names &names) {
    std::set<std::string> keys;
    for (const auto &[coin, wallet]: wallets) {
        for (const auto &tx: wallet.transactionsView()) {
            const TransactionData d = tx.getTransactionData();
            keys.insert(keyOf(d));
            keys.insert(payerOf(d));
        }
    }
    std::vector<std::string> out;
    for (const auto &key: keys)
        out.push_back("DN;" + SheetSerde::escapeField(key) + ";" + SheetSerde::escapeField(named(key, names)));
    return out;
}

std::vector<std::string> lines(const std::map<std::string, Wallet> &wallets, const Names &names) {
    struct Held {
        long double balance = 0;
        size_t rows = 0;
        long long first = 0, last = 0;
    };
    std::vector<std::string> out;
    for (const auto &[coin, wallet]: wallets) {
        const auto &rows = wallet.transactionsView();
        const bool split = wallet.hasLedger();
        std::map<std::string, Held> places;
        for (size_t i = 0; i < rows.size(); ++i) {
            const TransactionData d = rows[i].getTransactionData();
            const long long day = DateUtil::epochDay(d.transactionDate);
            Held &h = places[!split ? "-" : placeOf(d, wallet.deltaAt(i).balance, names)];
            if (split) h.balance += wallet.deltaAt(i).balance;
            h.first = h.rows == 0 ? day : std::min(h.first, day);
            h.last = h.rows == 0 ? day : std::max(h.last, day);
            ++h.rows;
        }
        if (!split && !rows.empty()) places["-"].balance = wallet.getBalance();
        for (const auto &[place, h]: places) {
            out.push_back("DEP;" + SheetSerde::escapeField(place) + ";" + SheetSerde::escapeField(coin) + ";" +
                          balanceText(h.balance) + ";" +
                          std::to_string(h.rows) + ";" + DateUtil::isoDay(h.first) + ";" + DateUtil::isoDay(h.last));
        }
    }
    return out;
}

std::vector<std::string> rowsAt(const std::map<std::string, Wallet> &wallets, const std::string &coin,
                                const std::string &depot, const Names &names) {
    const auto it = wallets.find(coin);
    if (it == wallets.end()) return {};
    const Wallet &wallet = it->second;
    const auto &rows = wallet.transactionsView();
    const bool split = wallet.hasLedger();
    long double balance = split ? 0 : wallet.getBalance();
    long long bought = 0, sold = 0;
    bool moved = false;
    std::vector<std::string> out{""};
    for (size_t i = 0; i < rows.size(); ++i) {
        const TransactionData d = rows[i].getTransactionData();
        const long double delta = split ? wallet.deltaAt(i).balance : 0;
        if ((split ? placeOf(d, delta, names) : "-") != depot) continue;
        balance += delta;
        out.push_back("DR;" + std::to_string(rows[i].getTransactionId()));
        const auto trade = tradeOf(rows[i], d);
        if (trade && trade->coin == coin && trade->rated && trade->cents != 0) (trade->sale ? sold : bought) += trade->cents;
        else moved = moved || !split || delta != 0;
    }
    if (out.size() == 1) return {};
    out.front() = "DS;" + balanceText(balance) + ";" + eurOf(bought) + ";" + eurOf(sold) + ";" + (moved ? "1" : "0");
    return out;
}

std::vector<std::string> buys(const std::vector<BaseTransaction> &ledger, const std::string &depot,
                              int fromMonth, int toMonth, const Names &names) {
    struct Traded {
        long long bought = 0, sold = 0;
        size_t buys = 0, sales = 0;
    };
    std::map<std::string, Traded> coins;
    size_t unrated = 0;
    long long taxes = 0;
    for (const auto &tx: ledger) {
        const TransactionData d = tx.getTransactionData();
        const auto trade = tradeOf(tx, d);
        const long long tax = taxCentsOf(d);
        if (!trade && tax == 0) continue;
        const int month = (d.transactionDate.tm_year + 1900) * 12 + d.transactionDate.tm_mon;
        if (month < fromMonth || month > toMonth) continue;
        if (!trade) {
            if (named(keyOf(d), names) == depot) taxes += tax;
            continue;
        }
        if (moneyPlaceOf(*trade, d, names) != depot) continue;
        if (!trade->rated) {
            ++unrated;
            continue;
        }
        if (trade->cents == 0) continue;
        Traded &t = coins[trade->coin];
        (trade->sale ? t.sold : t.bought) += trade->cents;
        ++(trade->sale ? t.sales : t.buys);
    }
    std::vector<std::pair<std::string, Traded>> sorted(coins.begin(), coins.end());
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto &x, const auto &y) {
        return x.second.bought - x.second.sold > y.second.bought - y.second.sold;
    });
    std::vector<std::string> out;
    for (const auto &[coin, t]: sorted)
        out.push_back("FB;" + SheetSerde::escapeField(coin) + ";" + eurOf(t.bought) + ";" + eurOf(t.sold) + ";" +
                      std::to_string(t.buys) + ";" + std::to_string(t.sales));
    if (taxes != 0) out.push_back("FT;" + eurOf(taxes));
    if (unrated > 0) out.push_back("FB;-;" + std::to_string(unrated));
    return out;
}

std::map<std::string, long long> tradedByDay(const std::vector<BaseTransaction> &ledger, const std::string &depot,
                                             const Names &names) {
    std::map<std::string, long long> out;
    for (const auto &tx: ledger) {
        const TransactionData d = tx.getTransactionData();
        if (const long long tax = taxCentsOf(d); tax != 0 && named(keyOf(d), names) == depot)
            out[DateUtil::isoDay(DateUtil::epochDay(d.transactionDate))] -= tax;
        const auto trade = tradeOf(tx, d);
        if (!trade || !trade->rated || trade->cents == 0 || moneyPlaceOf(*trade, d, names) != depot) continue;
        out[DateUtil::isoDay(DateUtil::epochDay(d.transactionDate))] += trade->sale ? trade->cents : -trade->cents;
    }
    return out;
}

std::map<std::string, long double> cashByDay(const std::map<std::string, Wallet> &wallets, const std::string &depot,
                                             const Names &names) {
    std::map<std::string, long double> out;
    const auto it = wallets.find("EUR");
    if (it == wallets.end() || !it->second.hasLedger()) return out;
    const auto &rows = it->second.transactionsView();
    for (size_t i = 0; i < rows.size(); ++i) {
        const TransactionData d = rows[i].getTransactionData();
        const long double delta = it->second.deltaAt(i).balance;
        if (placeOf(d, delta, names) == depot) out[DateUtil::isoDay(DateUtil::epochDay(d.transactionDate))] += delta;
    }
    return out;
}

} // namespace Depot
