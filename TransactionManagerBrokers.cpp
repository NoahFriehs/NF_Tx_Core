// TransactionManager: the Trade Republic, flatex and mapped-CSV imports.

#include "TransactionParser.h"
#include "RowSource.h"
#include "Util/Date.h"
#include "Util/Cents.h"
#include "Util/Ids.h"
#include <set>
#include <algorithm>
#include <ctime>
#include "TransactionManager.h"
#include "FileLog.h"
#include "FlatexNote.h"
#include "TradeRepublic.h"
#include "MappedCsv.h"
#include "ParseBudget.h"
#include <cmath>
#include <map>
#include <optional>

namespace {

//! A statement's opening balance row, by its kind text.
const std::string kTrOpeningKind = "Trade Republic Opening balance";

long trDay(const std::tm &t) { return (t.tm_year + 1900) * 10000L + (t.tm_mon + 1) * 100L + t.tm_mday; }

bool hasTag(const BaseTransaction &tx, const std::string &tag) {
    return tx.getTransactionHash().compare(0, tag.size(), tag) == 0;
}

//! One booked Trade Republic row, with the next transaction id.
BaseTransaction trRow(const std::string &hash, const std::tm &date, const std::string &currency, long double amount,
                      long double spent, const std::string &kind, const std::string &description) {
    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    s.transactionDate = date;
    s.currencyType = currency;
    s.amount = amount;
    s.nativeAmount = spent;
    s.transactionTypeString = kind;
    s.transactionType = ttConverter(kind);
    s.description = description;
    s.transactionHash = hash;
    s.notes = "EUR";
    s.source = RowSourceTag::kTradeRepublic;
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    return tx;
}

//! The statement's rows, led by its opening balance when it has one.
std::vector<TrStatement::Row> withOpeningRow(const TrStatement::Statement &st) {
    std::vector<TrStatement::Row> rows = st.rows;
    if (std::fabs(st.opening) > 0.005) {
        TrStatement::Row opening;
        opening.date = rows.front().date;
        opening.type = "Opening balance";
        opening.description = "Trade Republic opening balance";
        opening.amount = st.opening;
        rows.insert(rows.begin(), opening);
    }
    return rows;
}

//! The assets the rows buy (a coin by its symbol, a security by its ISIN).
std::set<std::string> assetsBoughtIn(const std::vector<TrStatement::Row> &rows) {
    std::set<std::string> bought;
    for (const auto &row: rows) {
        TrStatement::Trade t;
        if (row.hasTrade) t = row.trade;
        else if (row.type != "Handel" || !TrStatement::parseTrade(row.description, t)) continue;
        if (!t.buy) continue;
        const std::string coin = TrStatement::cryptoSymbolOf(t.isin);
        bought.insert(coin.empty() ? t.isin : coin);
    }
    return bought;
}

//! A unit price per ISIN from its unambiguous trades: the yardstick for a
//! quantity both separators can read ("1.000").
std::map<std::string, double> unambiguousUnitPrices(const std::vector<TrStatement::Row> &rows) {
    std::map<std::string, double> unitPrice;
    for (const auto &row: rows) {
        TrStatement::Trade t;
        if (row.hasTrade || row.type != "Handel" || !TrStatement::parseTrade(row.description, t)) continue;
        const double value = row.value >= 0 ? row.value : std::fabs(row.amount);
        if (t.altQuantity == 0 && value > 0) unitPrice.emplace(t.isin, value / t.quantity);
    }
    return unitPrice;
}

//! Switches [trade] to its other quantity reading when that one matches the asset's unit price.
void checkQuantityReading(TrStatement::Trade &trade, double value, const std::map<std::string, double> &unitPrice,
                          const std::string &description) {
    const auto ref = unitPrice.find(trade.isin);
    if (ref == unitPrice.end() || !TrStatement::preferAlternate(trade, value, ref->second)) return;
    FileLog::w("TransactionManager", "Trade Republic quantity read the other way (unit price " +
                                     std::to_string(value / trade.quantity) + " vs " +
                                     std::to_string(ref->second) + "): " + description.substr(0, 120));
    trade.quantity = trade.altQuantity;
}

//! An export is made during its last day: what a statement books on that day
//! and the export does not hold came later. Marks those of [statement] (EUR
//! cash amounts) by taking each export booking of the day ([exported], net of
//! its tax) off the list. An export booking without a counterpart means the
//! two files word the day differently: then none is marked.
std::vector<bool> bookedAfterExport(const std::vector<double> &statement, const std::map<std::string, double> &exported) {
    std::vector<bool> later(statement.size(), true);
    for (const auto &[id, eur]: exported) {
        if (std::fabs(eur) < 0.005) continue;
        size_t i = 0;
        while (i < statement.size() && (!later[i] || std::fabs(statement[i] - eur) >= 0.005)) ++i;
        if (i == statement.size()) return std::vector<bool>(statement.size(), false);
        later[i] = false;
    }
    return later;
}

//! A stored statement booking's text and EUR value: its cash, position and card rows share both.
std::pair<std::string, long long> trBookingOf(const BaseTransaction &tx) {
    const TransactionData d = tx.getTransactionData();
    const long double eur = d.currencyType == "EUR" ? d.amount : d.nativeAmount;
    return {d.description, Cents::of(std::fabs(eur))};
}

} // namespace

std::pair<long, long> TransactionManager::trExportDays(bool csv, const std::vector<TrStatement::Row> &rows) {
    long exportFrom = 0, exportTo = 0;
    auto widen = [&](const std::tm &t) {
        const long d = trDay(t);
        if (exportFrom == 0 || d < exportFrom) exportFrom = d;
        if (d > exportTo) exportTo = d;
    };
    if (csv) {
        for (const auto &row: rows) widen(row.date);
        const long from = exportFrom, to = exportTo;
        std::map<std::string, double> exported;
        for (const auto &row: rows)
            if (row.cashLeg && trDay(row.date) == to) exported[row.id] += row.amount;
        std::vector<double> amounts;
        std::vector<std::pair<std::string, long long>> bookings;
        for (const auto &tx: transactions) {
            const TransactionData d = tx.getTransactionData();
            if (!hasTag(tx, TrStatement::kStatementTag) || d.currencyType != "EUR" || trDay(d.transactionDate) != to ||
                d.transactionTypeString == kTrOpeningKind) continue;
            amounts.push_back(static_cast<double>(d.amount));
            bookings.push_back(trBookingOf(tx));
        }
        const std::vector<bool> later = bookedAfterExport(amounts, exported);
        std::set<std::pair<std::string, long long>> kept;
        for (size_t i = 0; i < later.size(); ++i) if (later[i]) kept.insert(bookings[i]);
        for (size_t i = 0; i < later.size(); ++i) if (!later[i]) kept.erase(bookings[i]);
        removeTransactionsWhere(
                [&](const BaseTransaction &tx) {
                    const long d = trDay(tx.getTransactionData().transactionDate);
                    return hasTag(tx, TrStatement::kStatementTag) && d >= from && d <= to &&
                           !(d == to && kept.count(trBookingOf(tx)) > 0);
                },
                "of a Trade Republic statement the transaction export covers");
    } else {
        for (const auto *bucket: {&transactions, &cardTransactions})
            for (const auto &tx: *bucket)
                if (hasTag(tx, TrStatement::kExportTag)) widen(tx.getTransactionData().transactionDate);
    }
    return {exportFrom, exportTo};
}

bool TransactionManager::dropRepeatedTrOpenings(int ownOpeningId) {
    // A statement's opening balance is the money held before it: only the
    // earliest one is new money, every later one repeats the cash the
    // statements before it already booked (in any import order).
    auto isOpening = [&](const BaseTransaction &tx) {
        return hasTag(tx, TrStatement::kStatementTag) && tx.getTransactionTypeString() == kTrOpeningKind;
    };
    long firstRowDay = 0;
    int keepId = -1;
    long keepDay = 0;
    for (const auto &tx: transactions) {
        if (!hasTag(tx, TrStatement::kStatementTag) && !hasTag(tx, TrStatement::kExportTag)) continue;
        const long d = trDay(tx.getTransactionData().transactionDate);
        if (isOpening(tx)) {
            if (keepId < 0 || d < keepDay) {
                keepId = tx.getTransactionId();
                keepDay = d;
            }
        } else if (firstRowDay == 0 || d < firstRowDay) {
            firstRowDay = d;
        }
    }
    if (keepId >= 0 && firstRowDay != 0 && firstRowDay < keepDay) keepId = -1;
    bool ownOpeningDropped = false;
    removeTransactionsWhere(
            [&](const BaseTransaction &tx) {
                if (!isOpening(tx) || tx.getTransactionId() == keepId) return false;
                if (tx.getTransactionId() == ownOpeningId) ownOpeningDropped = true;
                return true;
            },
            "repeating an earlier Trade Republic statement's cash as an opening balance");
    return ownOpeningDropped;
}

namespace {

const char *const kPrivateOrder = "Private Markets";

struct PrivateOrder {
    std::tm date{};
    double cost = 0;
    std::string description;
};

//! The private-market orders earlier statements booked as cash and no sale
//! has taken as its buy yet. A booked buy took every order open at its
//! time, the oldest first, at their summed cost.
std::vector<PrivateOrder> openPrivateOrders(const std::vector<BaseTransaction> &rows) {
    std::vector<PrivateOrder> orders;
    double taken = 0;
    for (const auto &tx: rows) {
        const TransactionData d = tx.getTransactionData();
        if (!hasTag(tx, TrStatement::kStatementTag) || d.description.rfind(kPrivateOrder, 0) != 0) continue;
        if (d.currencyType == "EUR" && d.amount < 0) {
            orders.push_back({d.transactionDate, -static_cast<double>(d.amount), d.description});
        } else if (tx.getTransactionType() == crypto_purchase) {
            taken += static_cast<double>(d.nativeAmount);
        }
    }
    std::stable_sort(orders.begin(), orders.end(), [](const PrivateOrder &a, const PrivateOrder &b) {
        return trDay(a.date) < trDay(b.date);
    });
    size_t used = 0;
    while (used < orders.size() && taken > 0.005) taken -= orders[used++].cost;
    orders.erase(orders.begin(), orders.begin() + static_cast<long>(used));
    return orders;
}

} // namespace

size_t TransactionManager::importTradeRepublic(const std::vector<std::string> &lines) {
    std::lock_guard<std::mutex> lock(mutex);
    const bool csv = TrStatement::looksLikeCsv(lines);
    const TrStatement::Statement st = csv ? TrStatement::parseCsv(lines) : TrStatement::parseStatement(lines);
    failedLines = st.failed;
    coveredRows_ = 0;
    if (st.rows.empty()) return 0;

    // Every booked row is tagged with its source: the export (gross, with
    // its tax rows) supersedes the statement (net) on the days it covers.
    const std::string kStatementTag = TrStatement::kStatementTag;
    const std::string kExportTag = TrStatement::kExportTag;
    const auto [exportFrom, exportTo] = trExportDays(csv, st.rows);

    // Duplicates are rows an EARLIER file booked (overlapping statements);
    // identical rows inside this statement are separate rows.
    const auto before = appendCryptoKeys_;
    const int firstNewId = BaseTransaction::getTxIdCounter();
    std::string hash = kStatementTag;
    auto make = [&hash](const std::tm &date, const std::string &currency, long double amount, long double spent,
                        const std::string &kind, const std::string &description) {
        return trRow(hash, date, currency, amount, spent, kind, description);
    };

    const std::vector<TrStatement::Row> rows = withOpeningRow(st);
    // The rows of the export's last day that came after it was made.
    std::set<const TrStatement::Row *> afterExport;
    if (!csv && exportTo != 0) {
        std::map<std::string, double> exported;
        for (const auto &tx: transactions) {
            const TransactionData d = tx.getTransactionData();
            if (hasTag(tx, TrStatement::kExportTag) && d.currencyType == "EUR" && trDay(d.transactionDate) == exportTo)
                exported[d.transactionHash] += static_cast<double>(d.amount);
        }
        std::vector<double> amounts;
        std::vector<const TrStatement::Row *> day;
        for (const auto &row: rows) {
            if (trDay(row.date) != exportTo || "Trade Republic " + row.type == kTrOpeningKind) continue;
            amounts.push_back(row.amount);
            day.push_back(&row);
        }
        const std::vector<bool> later = bookedAfterExport(amounts, exported);
        for (size_t i = 0; i < day.size(); ++i) if (later[i]) afterExport.insert(day[i]);
    }
    size_t booked = 0;
    size_t duplicates = 0;
    size_t covered = 0;
    // Private-market orders (an ELTIF) carry no ISIN or quantity: they wait
    // here until a sale of more than the statement holds names the asset.
    std::vector<PrivateOrder> privateOrders = csv ? std::vector<PrivateOrder>{} : openPrivateOrders(transactions);
    std::map<std::string, double> held;
    // An asset this statement buys is no private-market position: an
    // oversale of it stays uncovered instead of consuming the orders.
    const std::set<std::string> boughtHere = assetsBoughtIn(rows);
    const std::map<std::string, double> unitPrice = unambiguousUnitPrices(rows);
    int openingId = -1;
    size_t seen = 0;
    for (const auto &row: rows) {
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionManager", "Parse budget exceeded: Trade Republic import stopped early");
            ParseBudget::markCut(static_cast<int>(rows.size() - seen));
            break;
        }
        ++seen;
        if (!csv && exportTo != 0 && trDay(row.date) >= exportFrom && trDay(row.date) <= exportTo &&
            afterExport.count(&row) == 0) {
            ++covered;
            continue;
        }
        hash = csv ? kExportTag + row.id : kStatementTag;
        const std::string kind = "Trade Republic " + row.type;
        // Money put in or taken out moves "money spent"; earnings
        // (interest, dividends, bonuses) and the tax withheld on them do not.
        const bool earning = row.type == "Zinsen" || row.type == "Ertrag" || row.type == "Bonus" ||
                             row.type == "Zinsen (brutto)" || row.type == "Ertrag (brutto)" ||
                             row.type == "Steuern";
        if (row.cashLeg) {
            BaseTransaction cash = make(row.date, "EUR", row.amount, earning ? 0.0 : row.amount, kind,
                                        row.description);
            cash.setNotes(withNotesOrderFee(cash.getNotes(), row.orderedIsin, row.fee));
            if (before.count(appendKeyOf(cash, restoredBase_)) > 0) {
                ++duplicates;
                // Booked before the fee was kept with the order.
                for (auto &tx: transactions) {
                    if (row.orderedIsin.empty() || tx.getTransactionHash() != hash || tx.getCurrencyType() != "EUR" ||
                        tx.getNotes() == cash.getNotes())
                        continue;
                    rebook(tx, [&](TransactionStruct &s) { s.notes = cash.getNotes(); });
                }
                continue;
            }
            getOrCreateWallet(wallets, "EUR").addTransaction(cash);
            transactions.push_back(cash);
            appendCryptoKeys_.insert(appendKeyOf(cash, restoredBase_));
            if (kind == kTrOpeningKind) openingId = cash.getTransactionId();
            ++booked;
        }

        if (row.type == "Kartentransaktion") {
            BaseTransaction card = make(row.date, "EUR", row.amount, row.amount, "Trade Republic", row.description);
            getOrCreateWallet(cardWallets, "Trade Republic").addTransaction(card);
            cardTransactions.push_back(card);
            appendCardKeys_.insert(appendKeyOf(card, restoredBase_));
            hasCardTxData = true;
            continue;
        }

        TrStatement::Trade trade;
        // (The export names a private-market buy in its own position rows.)
        if (!csv && row.type == "Handel" && row.amount < 0 && row.description.rfind(kPrivateOrder, 0) == 0) {
            privateOrders.push_back({row.date, -row.amount, row.description});
            continue;
        }
        if (row.hasTrade) {
            trade = row.trade;
        } else if (row.type != "Handel" || !TrStatement::parseTrade(row.description, trade)) {
            // Only the cash leg was booked: name the row, so a missing
            // position can be traced to the statement line that carried it.
            if (row.type.rfind("Ertrag", 0) != 0 && row.type != "Steuern" && TrStatement::mentionsIsin(row.description))
                FileLog::w("TransactionManager", "Trade Republic row with an ISIN booked as cash only: " +
                                                 row.type + " | " + row.description.substr(0, 120));
            continue;
        }
        const double value = row.value >= 0 ? row.value : std::fabs(row.amount);
        checkQuantityReading(trade, value, unitPrice, row.description);
        // A coin books into its coin wallet, a security into a wallet of its
        // ISIN: every trade keeps its own date (the charts and returns read
        // the per-day quantity from the wallet ledger).
        const std::string crypto = TrStatement::cryptoSymbolOf(trade.isin);
        const std::string asset = crypto.empty() ? trade.isin : crypto;
        // TR's order rows name no asset; Private Markets products are ELTIFs,
        // so only an ELTIF sale can be what the orders bought.
        if (!trade.buy && held[asset] + 1e-9 < trade.quantity && !privateOrders.empty() &&
            boughtHere.count(asset) == 0 && trade.name.find("ELTIF") != std::string::npos) {
            // The sale names what the private-market orders bought: book
            // them as its buy, dated at the first order, at their summed cost.
            FileLog::w("TransactionManager", "Trade Republic: " + std::to_string(privateOrders.size()) +
                                             " private-market order(s) booked as the buy of " + trade.isin);
            double cost = 0;
            for (const auto &order: privateOrders) cost += order.cost;
            const double quantity = trade.quantity - std::max(0.0, held[asset]);
            BaseTransaction buy = make(privateOrders.front().date, asset, quantity, cost, "crypto_purchase",
                                       privateOrders.front().description + " " + trade.isin + " " + trade.name);
            getOrCreateWallet(wallets, asset).addTransaction(buy);
            transactions.push_back(buy);
            held[asset] += quantity;
            privateOrders.clear();
        }
        held[asset] += trade.buy ? trade.quantity : -trade.quantity;
        BaseTransaction tx = trade.buy
                ? make(row.date, asset, trade.quantity, value, "crypto_purchase", row.description)
                : make(row.date, asset, -trade.quantity, -value, "crypto_viban_exchange", row.description);
        if (!row.cashLeg) {
            // A position leg has no cash row to dedup on: its own key.
            if (before.count(appendKeyOf(tx, restoredBase_)) > 0) {
                ++duplicates;
                continue;
            }
            appendCryptoKeys_.insert(appendKeyOf(tx, restoredBase_));
            ++booked;
        }
        if (!trade.buy || row.fee > 0) {
            TransactionStruct s = tx.getTransactionStruct();
            if (!trade.buy) {
                s.toCurrencyType = "EUR";
                s.toAmount = value;
            }
            s.notes = withNotesFee(s.notes, row.fee);
            tx.fromTransactionStruct(s);
        }
        if (crypto.empty()) tx.setNotes(withNotesAssetClass(tx.getNotes(), trade.assetClass));
        getOrCreateWallet(wallets, asset).addTransaction(tx);
        transactions.push_back(tx);
        if (std::find(currencies.begin(), currencies.end(), asset) == currencies.end()) currencies.push_back(asset);
    }

    if (csv) settleOrderFees();
    if (dropRepeatedTrOpenings(openingId)) --booked;
    if (const size_t dropped = dropBookedBlockPitOverlaps(firstNewId); dropped > 0) {
        booked -= std::min(booked, dropped);
        duplicates += dropped;
    }

    redrawSwapCosts();
    hasTxData = hasTxData || booked > 0;
    if (std::find(currencies.begin(), currencies.end(), "EUR") == currencies.end()) currencies.push_back("EUR");
    if (hasCardTxData && std::find(cardTxTypes.begin(), cardTxTypes.end(), "Trade Republic") == cardTxTypes.end())
        cardTxTypes.push_back("Trade Republic");
    appendedDuplicateSkips_ += duplicates;
    coveredRows_ = covered;
    isReadyFlag = true;
    FileLog::i("TransactionManager", std::string(csv ? "Trade Republic export: " : "Trade Republic statement: ") +
                                             std::to_string(booked) + " row(s) booked, " +
                                             std::to_string(duplicates) + " already booked, " +
                                             std::to_string(covered) + " covered by the export, " +
                                             std::to_string(st.failed) + " unreadable");
    return booked;
}

void TransactionManager::rebook(BaseTransaction &row, const std::function<void(TransactionStruct &)> &change) {
    const auto wallet = wallets.find(row.getCurrencyType());
    const bool held = wallet != wallets.end() && wallet->second.removeTransaction(row);
    TransactionStruct s = row.getTransactionStruct();
    change(s);
    row.fromTransactionStruct(s);
    if (held) wallet->second.addTransaction(row);
}

void TransactionManager::settleOrderFees() {
    constexpr const char *kPrivateFund = "PRIVATE_FUND";
    std::vector<std::pair<long long, BaseTransaction *>> rows;
    for (auto &tx: transactions) {
        if (!hasTag(tx, TrStatement::kExportTag)) continue;
        const bool shares = tx.getTransactionType() == crypto_purchase && notesAssetClass(tx.getNotes()) == kPrivateFund;
        if (!shares && notesOrderFee(tx.getNotes()).first.empty()) continue;
        std::tm date = tx.getTransactionData().transactionDate;
        rows.emplace_back(DateUtil::utcSeconds(date), &tx);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    std::map<std::string, double> open;
    for (const auto &[time, tx]: rows) {
        if (const auto [isin, fee] = notesOrderFee(tx->getNotes()); !isin.empty()) {
            open[isin] += fee;
            continue;
        }
        const auto paid = open.find(tx->getCurrencyType());
        if (paid == open.end()) continue;
        const double fee = paid->second;
        open.erase(paid);
        if (notesFee(tx->getNotes()) > 0) continue;   // its own file held the order
        rebook(*tx, [&](TransactionStruct &s) {
            s.nativeAmount += fee;
            s.notes = withNotesAssetClass(withNotesFee("EUR", fee), notesAssetClass(s.notes));
        });
    }
}

size_t TransactionManager::importFlatex(const std::vector<std::string> &lines) {
    std::lock_guard<std::mutex> lock(mutex);
    std::string why;
    std::optional<FlatexNote::Note> note;
    std::optional<FlatexNote::Accumulation> income;
    if (FlatexNote::looksLikeAccumulation(lines)) income = FlatexNote::parseAccumulation(lines, &why);
    else note = FlatexNote::parse(lines, &why);
    if (!note && !income) {
        failedLines = 1;
        FileLog::w("TransactionManager", "flatex note not booked: " + why);
        return 0;
    }
    failedLines = 0;
    // The order number is the note's identity: the same note under another
    // file name (downloaded twice) books nothing.
    const std::string hash = income ? FlatexNote::kTaxTag + income->number : FlatexNote::kTag + note->order;
    for (const auto &tx: transactions) {
        if (tx.getTransactionHash() == hash) {
            ++appendedDuplicateSkips_;
            return 0;
        }
    }

    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    s.transactionHash = hash;
    s.source = RowSourceTag::kFlatex;
    if (income) {
        // No unit, no money put in, and no cash row: one row of flatex's cash
        // would pass for all of it.
        s.transactionDate = income->date;
        s.currencyType = income->isin;
        s.transactionTypeString = "flatex Thesaurierung";
        s.transactionType = STRING;
        s.description = "flatex Thesaurierung " + income->name + " " + income->isin;
        s.notes = withNotesWithheld("EUR", income->tax);
    } else {
        // A buy costs the total paid (fees included); a sale returns the total
        // received (after fees and the KESt withheld). The sale's to-side keeps
        // the proceeds before the KESt: the tax pass reads the gain from it and
        // the difference as the KESt withheld.
        const long double total = std::fabs(note->total);
        s.transactionDate = note->date;
        s.currencyType = note->isin;
        s.amount = note->buy ? note->quantity : -note->quantity;
        s.nativeAmount = note->buy ? total : -total;
        s.transactionTypeString = note->buy ? "crypto_purchase" : "crypto_viban_exchange";
        s.transactionType = note->buy ? crypto_purchase : crypto_viban_exchange;
        s.description = std::string("flatex ") + (note->buy ? "Kauf " : "Verkauf ") + note->name + " " + note->isin;
        s.notes = withNotesFee("EUR", note->fees);
        if (!note->buy) {
            s.toCurrencyType = "EUR";
            s.toAmount = note->value - note->fees;
        }
    }
    const std::string isin = s.currencyType;
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    getOrCreateWallet(wallets, isin).addTransaction(tx);
    transactions.push_back(tx);
    appendCryptoKeys_.insert(appendKeyOf(tx, restoredBase_));
    if (std::find(currencies.begin(), currencies.end(), isin) == currencies.end())
        currencies.push_back(isin);
    hasTxData = true;
    isReadyFlag = true;
    FileLog::i("TransactionManager", std::string("flatex ") + (income ? "fund tax" : note->buy ? "buy" : "sale") +
                                     " booked: " + isin + " number " + (income ? income->number : note->order));
    return 1;
}

namespace {

//! One booked mapped row, with the next transaction id.
BaseTransaction mappedRow(const std::tm &date, const std::string &currency, long double amount, long double spent,
                          long double bonus, const std::string &kind, TransactionType type,
                          const std::string &description, const std::string &hash, const std::string &native) {
    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    s.transactionDate = date;
    s.currencyType = currency;
    s.amount = amount;
    s.nativeAmount = spent;
    s.amountBonus = bonus;
    s.transactionTypeString = kind;
    s.transactionType = type;
    s.description = description;
    s.transactionHash = hash;
    s.notes = native;
    s.source = RowSourceTag::kMapped;
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    return tx;
}

//! The stored mapped rows of [bucket] by key: a re-import refreshes a
//! matched row's tag (a profile's domestic switch), text and party in place.
using MappedIndex = std::map<TransactionManager::AppendKey, std::vector<size_t>>;

MappedIndex mappedIndexOf(const std::vector<BaseTransaction> &bucket, bool exportPrecision) {
    MappedIndex index;
    for (size_t i = 0; i < bucket.size(); ++i) {
        if (RowHash::isMapped(bucket[i].getTransactionHash())) {
            index[TransactionManager::appendKeyOf(bucket[i], exportPrecision)].push_back(i);
        }
    }
    return index;
}

//! The profile id in a mapped row's hash ("mp:<id>:KIND...").
std::string profileIdOf(const std::string &hash) {
    const size_t from = hash.find(':') + 1;
    return hash.substr(from, hash.find(':', from) - from);
}

//! The account a bank row's party names; "" = none.
std::string accountOf(const std::string &party) {
    for (size_t at = 0; at <= party.size();) {
        const size_t end = std::min(party.find('|', at), party.size());
        if (party.compare(at, 8, "account=") == 0) return party.substr(at + 8, end - at - 8);
        at = end + 1;
    }
    return "";
}

//! True when [stored] can be the same line of the same account as [fresh]: an
//! equal fee on one day at two banks is two rows. A profile made again keeps
//! its account by the number or, without one, by its name.
bool sameMappedAccount(const BaseTransaction &stored, const BaseTransaction &fresh, const std::string &profileName) {
    const std::string a = accountOf(stored.getParty()), b = accountOf(fresh.getParty());
    if (!a.empty() && !b.empty()) return a == b;
    if (profileIdOf(stored.getTransactionHash()) == profileIdOf(fresh.getTransactionHash())) return true;
    const std::string kind = stored.getTransactionTypeString();
    return kind == profileName || kind.rfind(profileName + " ", 0) == 0;
}

//! The coins exchanges price trades in. A list, not "anything but a fiat
//! code": a bank's odd currency text must not become a coin.
bool isQuoteCoin(const std::string &code) {
    static const std::set<std::string> coins{"USDT", "USDC", "BUSD", "FDUSD", "TUSD", "DAI", "EURC", "EURI", "EURT",
                                             "BTC", "XBT", "ETH", "BNB", "SOL", "XRP", "TRX"};
    return coins.count(code) > 0;
}

//! A trade priced in a coin is a swap: one coin in, the other out, no cash.
//! The fee is in the quote, like a Kraken coin pair's.
std::optional<BaseTransaction> mappedSwap(const MappedCsv::Row &row, const std::string &hash) {
    using MappedCsv::Kind;
    if ((row.kind != Kind::Buy && row.kind != Kind::Sell) || row.asset.empty() || row.quantity == 0.0 ||
        !isQuoteCoin(row.currency)) return std::nullopt;
    const bool buy = row.kind == Kind::Buy;
    const std::string quote = row.currency == "XBT" ? "BTC" : row.currency;
    const long double coins = std::fabs(row.quantity);
    const long double paid = std::fabs(row.cash);
    BaseTransaction tx = mappedRow(row.date, buy ? row.asset : quote, buy ? coins : paid - row.fee - row.tax, 0.0L, 0.0L,
                                   "Swap", STRING, row.description, hash, "EUR");
    TransactionStruct s = tx.getTransactionStruct();
    s.toCurrencyType = buy ? quote : row.asset;
    s.toAmount = buy ? paid + row.fee : coins;
    tx.fromTransactionStruct(s);
    tx.setParty(row.party);
    return tx;
}

//! The asset leg of a mapped row; nullopt for a kind without one.
std::optional<BaseTransaction> mappedAssetLeg(const MappedCsv::Row &row, const std::string &hash) {
    using MappedCsv::Kind;
    // The asset leg costs what the cash leg paid (a buy) or returned (a
    // sale), so a trade moves no money spent overall.
    BaseTransaction tx;
    switch (row.kind) {
        case Kind::Buy:
            tx = mappedRow(row.date, row.asset, row.quantity, std::fabs(row.cash) + row.fee, 0.0L,
                           "crypto_purchase", crypto_purchase, row.description, hash, row.currency);
            break;
        case Kind::Sell: {
            const long double proceeds = std::fabs(row.cash) - row.fee - row.tax;
            tx = mappedRow(row.date, row.asset, row.quantity, -proceeds, 0.0L, "crypto_viban_exchange",
                           crypto_viban_exchange, row.description, hash, row.currency);
            TransactionStruct s = tx.getTransactionStruct();
            // To-side: the proceeds before the withheld tax, like a flatex
            // sale; the difference to the native is the tax paid.
            s.toCurrencyType = row.currency;
            s.toAmount = proceeds + row.tax;
            tx.fromTransactionStruct(s);
            break;
        }
        case Kind::Reward:
            tx = mappedRow(row.date, row.asset, row.quantity, 0.0L, row.quantity, "admin_wallet_credited",
                           admin_wallet_credited, row.description, hash, "EUR");
            break;
        case Kind::TransferIn:
            tx = mappedRow(row.date, row.asset, row.quantity, 0.0L, 0.0L, "crypto_deposit", crypto_deposit,
                           row.description, hash, "EUR");
            break;
        case Kind::TransferOut:
            tx = mappedRow(row.date, row.asset, row.quantity, 0.0L, 0.0L, "crypto_withdrawal", crypto_withdrawal,
                           row.description, hash, "EUR");
            break;
        default:
            return std::nullopt;
    }
    // EUR rows only: the day's rate converts the native of a foreign row, not this tag. A coin sale's tag is read
    // against its to-side, which stays in the row's currency.
    if ((row.kind == Kind::Buy || row.kind == Kind::Sell) && row.fee > 0.0 &&
        (row.currency == "EUR" || (row.kind == Kind::Sell && !IdUtil::isIsin(row.asset)))) {
        TransactionStruct s = tx.getTransactionStruct();
        s.notes = withNotesFee(s.notes, static_cast<double>(row.fee));
        tx.fromTransactionStruct(s);
    }
    tx.setParty(row.party);
    return tx;
}

} // namespace

size_t TransactionManager::importMapped(const std::vector<std::string> &lines, const MappedCsv::Profile &profile) {
    using MappedCsv::Kind;
    std::lock_guard<std::mutex> lock(mutex);
    const MappedCsv::Result parsed = MappedCsv::parse(lines, profile);
    failedLines = parsed.errors.size();
    if (parsed.header < 0) {
        FileLog::e("TransactionManager", "Mapped import (" + profile.id + "): the header was not found");
        return 0;
    }

    // Duplicates are rows an EARLIER file booked; identical rows inside
    // this file are separate rows.
    const auto beforeCrypto = appendCryptoKeys_;
    const int firstNewId = BaseTransaction::getTxIdCounter();
    const auto beforeCard = appendCardKeys_;
    // The stored mapped rows by key: a re-import refreshes a matched row's
    // tag (a profile's domestic switch), text and party in place.
    const auto cryptoIndex = mappedIndexOf(transactions, restoredBase_);
    const auto cardIndex = mappedIndexOf(cardTransactions, restoredBase_);
    size_t updated = 0;
    // Stored rows a row of this file already refreshed: of two equal rows each gets its own.
    std::set<std::pair<bool, size_t>> taken;
    // The stored row [fresh] repeats, as (bucket, index): the one with its reference first.
    auto twinOf = [&](bool card, const BaseTransaction &fresh, bool freeOnly) -> std::optional<size_t> {
        const auto &index = card ? cardIndex : cryptoIndex;
        const auto at = index.find(appendKeyOf(fresh, restoredBase_));
        if (at == index.end()) return std::nullopt;
        const auto &bucket = card ? cardTransactions : transactions;
        std::optional<size_t> twin;
        for (size_t i: at->second) {
            if (freeOnly && taken.count({card, i}) > 0) continue;
            if (!sameMappedAccount(bucket[i], fresh, profile.name)) continue;
            if (bucket[i].getTransactionHash() == fresh.getTransactionHash()) return i;
            if (!twin) twin = i;
        }
        return twin;
    };
    // true = an earlier file booked [fresh]; a mapped row of another account does not count.
    auto bookedBefore = [&](bool card, const BaseTransaction &fresh) {
        const AppendKey key = appendKeyOf(fresh, restoredBase_);
        const auto &before = card ? beforeCard : beforeCrypto;
        if (before.count(key) == 0) {
            // A row restored from an export without hashes has no transaction id.
            if (key.reference.empty()) return false;
            AppendKey bare = key;
            bare.reference.clear();
            return before.count(bare) > 0;
        }
        return (card ? cardIndex : cryptoIndex).count(key) == 0 || twinOf(card, fresh, false).has_value();
    };
    // true = the stored twin of [fresh] took its hash and text.
    auto refresh = [&](bool card, const BaseTransaction &fresh) {
        const auto twin = twinOf(card, fresh, true);
        if (!twin) return false;
        taken.insert({card, *twin});
        BaseTransaction &stored = (card ? cardTransactions : transactions)[*twin];
        const TransactionData now = fresh.getTransactionData();
        // Booked while its day had no EUR rate, and the file read again with one.
        const std::string code = leadingNotesCurrency(stored.getNotes());
        const bool rated = !code.empty() && code != "EUR" && notesConvertedToEur(now.notes);
        if (!rated && stored.getTransactionHash() == fresh.getTransactionHash() &&
            stored.getTransactionData().description == now.description && stored.getParty() == fresh.getParty() &&
            stored.getSource() == fresh.getSource()) {
            return false;
        }
        stored.setTransactionHash(fresh.getTransactionHash());
        stored.setDescription(now.description);
        stored.setParty(fresh.getParty());
        stored.setSource(fresh.getSource());   // an own export names no bank account
        if (rated) {
            stored.setNativeAmount(now.nativeAmount);
            stored.setNotes(now.notes);
        }
        auto &walletMap = card ? cardWallets : wallets;
        const std::string walletName = card ? stored.getTransactionData().transactionTypeString : stored.getCurrencyType();
        if (const auto w = walletMap.find(walletName); w != walletMap.end()) w->second.updateTransaction(stored);
        return true;
    };
    auto addCurrency = [this](const std::string &c) {
        if (std::find(currencies.begin(), currencies.end(), c) == currencies.end()) currencies.push_back(c);
    };

    size_t booked = 0;
    size_t duplicates = 0;
    size_t unconverted = 0;
    size_t cashOnly = 0;   // money movements of a profile that books no cash
    size_t seen = 0;
    for (const auto &row: parsed.rows) {
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionManager", "Parse budget exceeded: mapped import stopped early");
            ParseBudget::markCut(static_cast<int>(parsed.rows.size() - seen));
            break;
        }
        ++seen;
        const std::string token = MappedCsv::kindToken(row.kind);
        // The kind token rides the hash: later passes (tax, income) read
        // the row's kind without the profile.
        const std::string tag = profile.domestic ? RowHash::kMappedDomestic : RowHash::kMapped;
        const std::string hash = tag + profile.id + ":" + token + (row.id.empty() ? "" : ":" + row.id);
        const std::string kindText = profile.name + " " + (row.word.empty() ? token : row.word);
        const bool earning = row.kind == Kind::Dividend || row.kind == Kind::Interest || row.kind == Kind::Tax;
        // Income names its security: the tax pass tells a fund distribution from a dividend by the ISIN.
        std::string description = row.description;
        if (earning && !row.asset.empty() && description.find(row.asset) == std::string::npos)
            description += (description.empty() ? "" : " ") + row.asset;
        bool rowBooked = false;
        // Tax withheld on income is its own row: the income stays gross.
        const bool withheldTax = (row.kind == Kind::Dividend || row.kind == Kind::Interest) && row.tax > 0.0;
        auto taxRow = [&] {
            const std::string taxKind = profile.name + " TAX";
            BaseTransaction tax = mappedRow(row.date, row.currency, -row.tax, 0.0L, 0.0L, taxKind, ttConverter(taxKind),
                                            description, tag + profile.id + ":TAX" + (row.id.empty() ? "" : ":" + row.id),
                                            row.currency);
            tax.setParty(row.party);
            return tax;
        };

        if (profile.target != MappedCsv::Target::Card && profile.target != MappedCsv::Target::Bank) {
            if (std::optional<BaseTransaction> swap = mappedSwap(row, hash)) {
                if (bookedBefore(false, *swap)) {
                    if (refresh(false, *swap)) ++updated;
                    else ++duplicates;
                    continue;
                }
                bookSwap(*swap);
                transactions.push_back(*swap);
                appendCryptoKeys_.insert(appendKeyOf(*swap, restoredBase_));
                addCurrency(swap->getCurrencyType());
                addCurrency(swap->getToCurrencyType());
                ++booked;
                continue;
            }
        }

        // A trade's fee is part of its cash; on any other row it is a payment
        // of its own, so the row keeps the amount the file names.
        const bool ownFee = row.fee > 0.0 && row.kind != Kind::Buy && row.kind != Kind::Sell && row.kind != Kind::Fee;
        const std::string feeHash = tag + profile.id + ":" + MappedCsv::kindToken(Kind::Fee) +
                                    (row.id.empty() ? "" : ":" + row.id);

        auto cashFeeRow = [&] {
            const std::string feeKind = profile.name + " " + MappedCsv::kindToken(Kind::Fee);
            BaseTransaction fee = mappedRow(row.date, row.currency, -row.fee, -row.fee, 0.0L, feeKind,
                                            ttConverter(feeKind), description, feeHash, row.currency);
            fee.setParty(row.party);
            return fee;
        };
        auto cardRow = [&] {
            BaseTransaction card = mappedRow(row.date, row.currency, row.cash, row.cash, 0.0L, profile.name, STRING,
                                             row.description, hash, row.currency);
            card.setParty(row.party);
            if (profile.target == MappedCsv::Target::Bank) card.setSource(RowSourceTag::kBank);
            return card;
        };
        auto cardFeeRow = [&] {
            BaseTransaction fee = mappedRow(row.date, row.currency, -row.fee, -row.fee, 0.0L, profile.name, STRING,
                                            row.description, feeHash, row.currency);
            fee.setParty(row.party);
            if (profile.target == MappedCsv::Target::Bank) fee.setSource(RowSourceTag::kBank);
            TransactionParser::convertNativeToEur(fee);
            return fee;
        };

        // The cash leg: the gross amount less what the row's fee and tax took.
        // A card file's payments are its card wallet's alone (no cash account
        // behind it here): a cash leg too would count each one twice.
        const bool cardLedger =
                profile.target == MappedCsv::Target::Card || profile.target == MappedCsv::Target::Bank;
        if (profile.bookCash && !cardLedger && row.kind != Kind::Reward &&
            row.kind != Kind::TransferIn && row.kind != Kind::TransferOut) {
            long double cash = row.cash;
            if (row.kind == Kind::Buy) cash -= row.fee;
            if (row.kind == Kind::Sell) cash -= row.fee + row.tax;
            BaseTransaction tx = mappedRow(row.date, row.currency, cash, earning ? 0.0L : cash, 0.0L, kindText,
                                           ttConverter(kindText), description, hash, row.currency);
            tx.setParty(row.party);
            if (bookedBefore(false, tx)) {
                bool changed = refresh(false, tx);
                if (withheldTax) changed = refresh(false, taxRow()) || changed;
                if (ownFee) changed = refresh(false, cashFeeRow()) || changed;
                if (!row.asset.empty() && row.quantity != 0.0) {
                    // The position leg of the same row (no key of its own): its stored twin by text, amount, day.
                    if (auto asset = mappedAssetLeg(row, hash)) {
                        TransactionParser::convertNativeToEur(*asset);
                        changed = refresh(false, *asset) || changed;
                    }
                }
                if (row.kind == Kind::Card) {
                    BaseTransaction card = cardRow();
                    TransactionParser::convertNativeToEur(card);
                    changed = refresh(true, card) || changed;
                    if (ownFee) changed = refresh(true, cardFeeRow()) || changed;
                }
                if (changed) ++updated;
                else ++duplicates;
                continue;
            }
            getOrCreateWallet(wallets, row.currency).addTransaction(tx);
            transactions.push_back(tx);
            appendCryptoKeys_.insert(appendKeyOf(tx, restoredBase_));
            addCurrency(row.currency);
            rowBooked = true;
            if (withheldTax) {
                BaseTransaction taxTx = taxRow();
                getOrCreateWallet(wallets, row.currency).addTransaction(taxTx);
                transactions.push_back(taxTx);
                appendCryptoKeys_.insert(appendKeyOf(taxTx, restoredBase_));
            }
            if (ownFee) {
                BaseTransaction fee = cashFeeRow();
                getOrCreateWallet(wallets, row.currency).addTransaction(fee);
                transactions.push_back(fee);
                appendCryptoKeys_.insert(appendKeyOf(fee, restoredBase_));
            }
        }

        if (row.kind == Kind::Card || cardLedger) {
            BaseTransaction card = cardRow();
            // Only the EUR value is converted; the amount, which the
            // duplicate and taught-link keys read, stays the file's.
            if (!TransactionParser::convertNativeToEur(card)) ++unconverted;
            if (bookedBefore(true, card)) {
                bool changed = !rowBooked && refresh(true, card);
                if (!rowBooked && ownFee) changed = refresh(true, cardFeeRow()) || changed;
                if (rowBooked) ++booked;
                else if (changed) ++updated;
                else ++duplicates;
                continue;
            }
            getOrCreateWallet(cardWallets, profile.name).addTransaction(card);
            cardTransactions.push_back(card);
            appendCardKeys_.insert(appendKeyOf(card, restoredBase_));
            if (ownFee) {
                BaseTransaction fee = cardFeeRow();
                getOrCreateWallet(cardWallets, profile.name).addTransaction(fee);
                cardTransactions.push_back(fee);
                appendCardKeys_.insert(appendKeyOf(fee, restoredBase_));
            }
            hasCardTxData = true;
            if (std::find(cardTxTypes.begin(), cardTxTypes.end(), profile.name) == cardTxTypes.end())
                cardTxTypes.push_back(profile.name);
            ++booked;
            continue;
        }

        if (row.asset.empty() || row.quantity == 0.0) {
            if (rowBooked) ++booked;
            else ++cashOnly;
            continue;
        }
        std::optional<BaseTransaction> leg = mappedAssetLeg(row, hash);
        if (!leg) {
            if (rowBooked) ++booked;
            else ++cashOnly;
            continue;
        }
        BaseTransaction &tx = *leg;
        // A cost in another currency is EUR at the day's rate; without a
        // rate yet the code stays in the notes (FXNEEDS asks for it, the
        // re-import after the fetch converts it).
        if (!TransactionParser::convertNativeToEur(tx)) ++unconverted;
        if (!rowBooked) {
            // A position leg without a cash row: its own duplicate key.
            if (bookedBefore(false, tx)) {
                if (refresh(false, tx)) ++updated;
                else ++duplicates;
                continue;
            }
            appendCryptoKeys_.insert(appendKeyOf(tx, restoredBase_));
        }
        getOrCreateWallet(wallets, row.asset).addTransaction(tx);
        transactions.push_back(tx);
        addCurrency(row.asset);
        ++booked;
    }

    if (const size_t dropped = dropBookedBlockPitOverlaps(firstNewId); dropped > 0) {
        booked -= std::min(booked, dropped);
        duplicates += dropped;
    }
    redrawSwapCosts();
    hasTxData = hasTxData || !transactions.empty();
    appendedDuplicateSkips_ += duplicates + updated;
    isReadyFlag = true;
    if (unconverted > 0) {
        FileLog::w("TransactionManager", std::to_string(unconverted) +
                                                 " mapped row(s) kept in their currency: no EUR rate yet");
    }
    FileLog::i("TransactionManager", "Mapped import (" + profile.id + "): " + std::to_string(booked) +
                                             " row(s) booked, " + std::to_string(duplicates) + " already booked, " +
                                             std::to_string(updated) + " updated in place, " +
                                             std::to_string(parsed.ignored) + " ignored, " +
                                             std::to_string(cashOnly) + " money movement(s) left out, " +
                                             std::to_string(parsed.errors.size()) + " unreadable");
    return booked;
}
