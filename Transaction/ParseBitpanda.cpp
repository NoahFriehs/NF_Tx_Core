// Bitpanda's own CSV export.

#include "Bitpanda.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <stdexcept>
#include "../FileLog.h"
#include "../ParseBudget.h"
#include "../RowSource.h"
#include "../SheetSerde.h"
#include "../Util/Date.h"
#include "../Util/Util.h"

namespace Bitpanda {
namespace {

constexpr size_t kMaxHeaderLine = 20;
constexpr const char *kClassTag = "Asset class: ";   // in the notes of a row that is no coin
constexpr const char *kDerivative = "(derivative)";   // the class of a share
constexpr long long kSplitDays = 30;   // a split may arrive in several rows

struct Columns {
    int id = -1, time = -1, type = -1, direction = -1, fiatAmount = -1, fiat = -1, quantity = -1, asset = -1,
        assetClass = -1, tax = -1, price = -1, priceCur = -1;
};

enum class Role { Plain, Internal, Migration, Split, Fee, Swap, SwapSale };

struct Row {
    std::string id, type, fiat, asset, assetClass;
    bool incoming = false;
    long long time = 0;   // UTC seconds
    long double cash = 0.0L, quantity = 0.0L;
    long double price = 0.0L;   // of one unit in [priceCur]; 0 = none named
    std::string priceCur;
    bool unclearSplit = false;
    double tax = 0.0;   // the KESt withheld; negative = paid back
    Role role = Role::Plain;
    // A swap (the purchase row): the coin that went, under the sale's id.
    std::string fromAsset, fromId;
    long double fromQuantity = 0.0L;

    [[nodiscard]] bool isCoin() const { return assetClass == "Cryptocurrency"; }
    [[nodiscard]] bool isCash() const { return assetClass == "Fiat"; }
    //! A share, an ETF, a metal; a row without a class counts as a coin.
    [[nodiscard]] bool isNoCoin() const { return !assetClass.empty() && !isCash() && assetClass.rfind("Crypto", 0) != 0; }
    [[nodiscard]] bool isTransfer() const { return type == "transfer"; }
    [[nodiscard]] bool isTrade() const { return type == "buy" || type == "sell"; }
    //! What the row does to the balance of its asset.
    [[nodiscard]] long double change() const {
        const bool in = type == "buy" || (type != "sell" && incoming);
        return in ? quantity : -quantity;
    }
};

std::string clean(std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
    return line;
}

bool readHeader(const std::string &line, Columns &out) {
    if (line.find("Transaction ID") == std::string::npos) return false;
    const auto f = splitCsvLine(clean(line), ',');
    auto at = [&](const char *name) {
        const auto it = std::find(f.begin(), f.end(), name);
        return it == f.end() ? -1 : static_cast<int>(it - f.begin());
    };
    out = {at("Transaction ID"), at("Timestamp"), at("Transaction Type"), at("In/Out"), at("Amount Fiat"), at("Fiat"),
           at("Amount Asset"), at("Asset"), at("Asset class"), at("Tax Fiat"),
           at("Asset market price"), at("Asset market price currency")};
    return std::min({out.id, out.time, out.type, out.direction, out.fiatAmount, out.fiat, out.quantity, out.asset,
                     out.assetClass}) >= 0;
}

//! "2022-07-02T08:53:13+02:00" (or "Z") as UTC seconds.
long long utcSeconds(const std::string &text) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, used = 0;
    if (std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &s, &used) != 6 || used != 19 ||
        !DateUtil::parseIsoDay(text.substr(0, 10)) || h > 23 || mi > 59 || s > 60)
        throw std::invalid_argument("unreadable time");
    const std::string zone = text.substr(19);
    long long offset = 0;
    if (zone != "Z") {
        char sign = 0;
        int oh = 0, om = 0, zoneUsed = 0;
        if (std::sscanf(zone.c_str(), "%c%2d:%2d%n", &sign, &oh, &om, &zoneUsed) != 3 || zoneUsed != 6 ||
            zone.size() != 6 || (sign != '+' && sign != '-'))
            throw std::invalid_argument("time without a UTC offset");
        offset = (oh * 60LL + om) * 60LL * (sign == '-' ? -1 : 1);
    }
    return DateUtil::epochDay(y, mo, d) * 86400LL + h * 3600LL + mi * 60LL + s - offset;
}

//! An amount; "-" and an empty field are none.
long double amountOf(const std::string &text) {
    if (text.empty() || text == "-") return 0.0L;
    size_t used = 0;
    const long double v = std::stold(text, &used);
    if (used != text.size() || !std::isfinite(v) || v < 0.0L) throw std::invalid_argument("unreadable amount");
    return v;
}

//! Bitpanda writes metals by name; they are held in grams, like XAU here.
std::string symbolOf(const std::string &asset) {
    if (asset == "Gold") return "XAU";
    if (asset == "Silver") return "XAG";
    if (asset == "Platinum") return "XPT";
    if (asset == "Palladium") return "XPD";
    return asset;
}

Row readRow(const std::string &line, const Columns &c) {
    const auto f = splitCsvLine(line, ',');
    auto col = [&](int i) { return i < 0 || static_cast<size_t>(i) >= f.size() ? std::string() : f[static_cast<size_t>(i)]; };
    if (f.size() <= static_cast<size_t>(std::max(c.asset, c.assetClass)))
        throw std::invalid_argument("only " + std::to_string(f.size()) + " columns");
    Row r;
    r.id = col(c.id);
    if (r.id.size() == 37 && (r.id[0] == 'T' || r.id[0] == 'F')) r.id.erase(0, 1);
    r.time = utcSeconds(col(c.time));
    r.type = col(c.type);
    const std::string direction = col(c.direction);
    if (direction != "incoming" && direction != "outgoing") throw std::invalid_argument("unknown direction");
    r.incoming = direction == "incoming";
    r.cash = amountOf(col(c.fiatAmount));
    r.fiat = col(c.fiat);
    r.quantity = amountOf(col(c.quantity));
    r.asset = symbolOf(col(c.asset));
    r.assetClass = col(c.assetClass);
    // The "Fee" column is not read: the amount holds it, and one paid in another coin has a row of its own.
    // Only a hint for splits: an unreadable one is none.
    double price = 0.0;
    if (SheetSerde::parseDecimal(col(c.price), price) && price > 0.0) r.price = price;
    r.priceCur = col(c.priceCur);
    if (!SheetSerde::parseDecimal(col(c.tax), r.tax)) r.tax = 0.0;   // "-" and an empty cell are none
    const bool stakeMove = r.type.rfind("transfer(", 0) == 0;
    if (!r.isTrade() && !r.isTransfer() && !stakeMove && r.type != "deposit" && r.type != "withdrawal" &&
        r.type != "reward")
        throw std::invalid_argument("unknown transaction type " + r.type);
    if (r.asset.empty() || (r.isCash() ? r.cash : r.quantity) <= 0.0L) throw std::invalid_argument("no amount");
    if (stakeMove) r.role = Role::Internal;
    return r;
}

bool near(long double a, long double b) {
    return std::fabs(a - b) <= std::max(1e-8L, std::fabs(b) * 1e-6L);
}

enum class Halved { Yes, No, Unknown };

//! Whether the price of row [at]'s asset halved around it. The row itself may
//! still carry the old price (Bitpanda's own splits did), so the last price
//! before it is compared with its own and with the next one.
Halved priceHalved(const std::vector<Row> &rows, size_t at) {
    constexpr long long kReach = 90 * 86400LL;
    const Row &r = rows[at];
    const auto usable = [&](const Row &o) { return o.asset == r.asset && o.price > 0.0L && o.priceCur == r.priceCur; };
    const auto isHalf = [](long double now, long double then) { return now >= 0.4L * then && now <= 0.6L * then; };
    long double before = 0.0L, after = 0.0L;
    for (size_t j = at; j-- > 0 && r.time - rows[j].time <= kReach;)
        if (usable(rows[j])) {
            before = rows[j].price;
            break;
        }
    for (size_t j = at + 1; j < rows.size() && rows[j].time - r.time <= kReach; ++j)
        if (usable(rows[j])) {
            after = rows[j].price;
            break;
        }
    if (before > 0.0L && r.price > 0.0L && isHalf(r.price, before)) return Halved::Yes;
    const long double old = before > 0.0L ? before : r.price;
    if (old > 0.0L && after > 0.0L) return isHalf(after, old) ? Halved::Yes : Halved::No;
    return Halved::Unknown;
}

//! The shares held of one asset, and the split that is arriving.
struct Holding {
    long double held = 0.0L, base = 0.0L;
    long long splitTime = 0;

    [[nodiscard]] bool splitRunning(long long time) const { return base > 0.0L && time - splitTime <= kSplitDays * 86400LL; }
    //! How many times the shares held before the split [quantity] is; 0 = no whole number of times.
    [[nodiscard]] long double wholeRatio(long double quantity, long long time) const {
        const long double before = splitRunning(time) ? base : held;
        const long double ratio = before > 0.0L ? std::round(quantity / before) : 0.0L;
        return ratio >= 1.0L && near(quantity, ratio * before) ? ratio : 0.0L;
    }
    void noteSplit(long long time) {
        if (splitRunning(time)) return;
        base = held;
        splitTime = time;
    }
};

//! Pairs the rows that only make sense together ([rows] in time order).
void assignRoles(std::vector<Row> &rows) {
    // The rows around i no further than [seconds] away.
    auto around = [&](size_t i, long long seconds, auto &&visit) {
        for (size_t j = i; j-- > 0 && rows[i].time - rows[j].time <= seconds;) if (visit(rows[j])) return;
        for (size_t j = i + 1; j < rows.size() && rows[j].time - rows[i].time <= seconds; ++j) if (visit(rows[j])) return;
    };
    // A stake move: the coins leave and arrive again within the account.
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row &stake = rows[i];
        if (stake.type.rfind("transfer(", 0) != 0) continue;
        around(i, 5, [&](Row &o) {
            if (o.role != Role::Plain || !o.isTransfer() || o.incoming == stake.incoming || o.asset != stake.asset ||
                !near(o.quantity, stake.quantity))
                return false;
            o.role = Role::Internal;
            return true;
        });
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        Row &out = rows[i];
        if (out.role != Role::Plain || !out.isTransfer() || out.incoming || out.isCash()) continue;
        around(i, 1, [&](Row &in) {
            if (in.role != Role::Plain || !in.isTransfer() || !in.incoming || in.isCash() || in.asset == out.asset)
                return false;
            out.role = in.role = Role::Migration;
            in.time = out.time;   // one second = one migration for the wallets
            return true;
        });
        if (out.role != Role::Plain) continue;
        around(i, 1, [&](Row &trade) {
            if (!trade.isTrade()) return false;
            out.role = Role::Fee;
            return true;
        });
    }
    // A coin swap: Bitpanda writes the sale and the purchase it paid for as
    // two rows of one second and one amount. Metals and shares are no coins:
    // selling them for a coin stays a sale.
    for (size_t i = 0; i < rows.size(); ++i) {
        Row &sale = rows[i];
        if (sale.type != "sell" || !sale.isCoin()) continue;
        for (size_t j = i + 1; j < rows.size() && rows[j].time == sale.time; ++j) {
            Row &buy = rows[j];
            if (buy.type != "buy" || buy.role != Role::Plain || !buy.isCoin() || buy.asset == sale.asset ||
                buy.cash != sale.cash || buy.fiat != sale.fiat)
                continue;
            sale.role = Role::SwapSale;
            buy.role = Role::Swap;
            buy.fromAsset = sale.asset;
            buy.fromQuantity = sale.quantity;
            buy.fromId = sale.id;
            break;
        }
    }
    std::map<std::string, Holding> shares;
    for (size_t i = 0; i < rows.size(); ++i) {
        Row &r = rows[i];
        if (r.role == Role::Internal || r.assetClass.find(kDerivative) == std::string::npos) continue;
        Holding &h = shares[r.asset];
        if (r.role == Role::Plain && r.isTransfer() && r.incoming) {
            const bool running = h.splitRunning(r.time);
            const long double ratio = h.wholeRatio(r.quantity, r.time);
            const bool whole = ratio >= 1.0L;
            // A second gift of the same size looks like a 2:1 split: the price tells.
            const Halved halved = whole && ratio < 2.0L && !running ? priceHalved(rows, i) : Halved::Yes;
            r.unclearSplit = halved == Halved::Unknown;
            if (whole && halved == Halved::Yes) {
                r.role = Role::Split;
                h.noteSplit(r.time);
            }
        }
        h.held += r.change();
    }
}

BaseTransaction book(const Row &r) {
    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    s.transactionDate = DateUtil::utcFromSeconds(r.time);
    s.transactionHash = kHashPrefix + r.id;
    s.source = RowSourceTag::kBitpanda;
    s.description = "Bitpanda " + r.type;
    s.currencyType = r.isCash() ? r.fiat : r.asset;
    const long double value = r.isCash() ? r.cash : r.quantity;
    s.amount = r.incoming ? value : -value;
    auto kind = [&](const char *name, TransactionType type) {
        s.transactionTypeString = name;
        s.transactionType = type;
    };
    if (r.role == Role::Migration) {
        s.description = "Bitpanda migration";   // both legs alike: the wallets pair them by it
        if (r.incoming) kind("crypto_wallet_swap_credited", crypto_wallet_swap_credited);
        else kind("crypto_wallet_swap_debited", crypto_wallet_swap_debited);
    } else if (r.role == Role::Split) {
        kind("stock_split", stock_split);
    } else if (r.role == Role::Swap) {
        // Like a BlockPit swap: the coin that arrived, the to-side what went.
        s.description = "Bitpanda swap";
        s.transactionHash = kHashPrefix + r.fromId;
        kind("Swap", STRING);
        s.amount = r.quantity;
        s.toCurrencyType = r.fromAsset;
        s.toAmount = r.fromQuantity;
    } else if (r.isTrade()) {
        // Signed like a BlockPit trade: a sale is a negative purchase.
        const bool buy = r.type == "buy";
        kind("crypto_purchase", crypto_purchase);
        s.amount = buy ? r.quantity : -r.quantity;
        s.toCurrencyType = r.fiat;
        s.toAmount = r.cash;
        s.nativeAmount = buy ? r.cash : -r.cash;
        // Another fiat is converted by the parser: the code leads the notes.
        if (r.fiat != "EUR") s.notes = r.fiat;
    } else if (r.type == "deposit") {
        kind("crypto_deposit", crypto_deposit);
    } else if (r.type == "withdrawal") {
        kind("crypto_withdrawal", crypto_withdrawal);
    } else if (r.isCash()) {
        // Cash set aside for an open order, or moved to another Bitpanda account.
        kind("crypto_transfer", crypto_transfer);
    } else if (r.type == "reward") {
        kind("Staking", crypto_earn_interest_paid);
    } else if (r.incoming) {
        kind("airdrop", crypto_airdrop_credited);
    } else {
        kind(r.role == Role::Fee ? "Fee" : "Lost", STRING);
    }
    if (r.tax != 0.0 && !r.isCash()) s.notes = withNotesWithheld(s.notes.empty() ? "EUR" : s.notes, r.tax);
    if (r.isNoCoin()) s.notes += (s.notes.empty() ? "" : " | ") + (kClassTag + r.assetClass);
    if (r.unclearSplit) s.notes += (s.notes.empty() ? "" : " | ") + std::string(kUnclearSplit);
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    return tx;
}

} // namespace

bool holdsRow(const TransactionData &d) {
    if (d.source == RowSourceTag::kBitpanda) return true;
    if (d.source != RowSourceTag::kBlockPit) return false;
    // A row entered by hand in BlockPit names no source, only its account.
    return d.notes.find("Source: Bitpanda") != std::string::npos || d.description.find("Bitpanda") != std::string::npos;
}

std::map<std::string, GivenShares> splitsIn(const std::vector<BaseTransaction> &rows) {
    std::set<std::string> shares;
    std::vector<std::pair<long long, const BaseTransaction *>> moves;
    for (const auto &tx: rows) {
        if (tx.getSource() == RowSourceTag::kBitpanda && tx.getNotes().find(kDerivative) != std::string::npos)
            shares.insert(tx.getCurrencyType());
    }
    if (shares.empty()) return {};
    for (const auto &tx: rows) {
        if (shares.count(tx.getCurrencyType()) == 0 || !holdsRow(tx.getTransactionData())) continue;
        std::tm date = tx.getTransactionData().transactionDate;
        moves.emplace_back(DateUtil::utcSeconds(date), &tx);
    }
    std::stable_sort(moves.begin(), moves.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    std::map<std::string, GivenShares> out;
    std::map<std::string, Holding> holdings;
    for (const auto &[time, tx]: moves) {
        Holding &h = holdings[tx->getCurrencyType()];
        const bool split = tx->getTransactionType() == stock_split;
        if (split) {
            h.noteSplit(time);
        } else if (tx->getTransactionType() == crypto_airdrop_credited && tx->getAmount() > 0.0L) {
            const bool running = h.splitRunning(time);
            const long double ratio = h.wholeRatio(tx->getAmount(), time);
            if (ratio >= 2.0L || (running && ratio >= 1.0L)) {
                out[tx->getTransactionHash()] = GivenShares::Split;
                h.noteSplit(time);
            } else if (ratio >= 1.0L) {
                out[tx->getTransactionHash()] = GivenShares::AsManyAsHeld;
            }
        }
        h.held += tx->getAmount();
    }
    return out;
}

std::set<std::string> nonCoins(const std::vector<BaseTransaction> &rows) {
    std::set<std::string> out = {"XAU", "XAG", "XPT", "XPD"};
    for (const auto &tx: rows) {
        const TransactionData d = tx.getTransactionData();
        if (!holdsRow(d)) continue;
        if (tx.getTransactionType() == stock_split || d.notes.find(kClassTag) != std::string::npos ||
            d.notes.find("Comment: Stock ") != std::string::npos ||
            d.notes.find("Comment: Security Token ") != std::string::npos)
            out.insert(d.currencyType);
    }
    return out;
}

bool looksLikeExport(const std::vector<std::string> &lines) {
    Columns c;
    for (size_t i = 0; i < std::min(lines.size(), kMaxHeaderLine); ++i)
        if (readHeader(lines[i], c)) return true;
    return false;
}

Result parse(const std::vector<std::string> &lines) {
    Result result;
    Columns columns;
    size_t line = 0;
    while (line < std::min(lines.size(), kMaxHeaderLine) && !readHeader(lines[line], columns)) ++line;
    if (columns.assetClass < 0) throw std::invalid_argument("Bitpanda export without its header row");
    std::vector<Row> rows;
    for (++line; line < lines.size(); ++line) {
        if (ParseBudget::exceeded()) {
            FileLog::e("Bitpanda", "Parse budget exceeded: stopping early");
            ParseBudget::markCut(static_cast<int>(lines.size() - line));
            break;
        }
        const std::string text = clean(lines[line]);
        if (text.find_first_not_of(" \t") == std::string::npos) continue;
        try {
            rows.push_back(readRow(text, columns));
        } catch (const std::exception &e) {
            ++result.failed;
            FileLog::w("Bitpanda", "Skipping unreadable line: " + std::string(e.what()));
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.time < b.time; });
    assignRoles(rows);
    for (const Row &r: rows) {
        if (r.role == Role::Internal) ++result.internal;
        else if (r.role != Role::SwapSale) result.rows.push_back(book(r));   // its purchase row is the swap
    }
    return result;
}

} // namespace Bitpanda
