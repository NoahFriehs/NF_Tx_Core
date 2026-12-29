// TransactionManager: the Trade Republic and flatex imports.

#include "TransactionParser.h"
#include "RowSource.h"
#include "Util/Date.h"
#include "Util/Cents.h"
#include <set>
#include <algorithm>
#include <ctime>
#include "TransactionManager.h"
#include "FileLog.h"
#include "FlatexNote.h"
#include "TradeRepublic.h"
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
    if (csv) nameTrCardRows(st.rows);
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

void TransactionManager::nameTrCardRows(const std::vector<TrStatement::Row> &rows) {
    std::map<std::string, const TrStatement::Row *> named;
    for (const auto &row: rows)
        if (!row.genericText.empty() && !row.id.empty()) named.emplace(TrStatement::kExportTag + row.id, &row);
    if (named.empty()) return;
    const auto shopOf = [&named](const BaseTransaction &tx) -> const std::string * {
        const auto it = named.find(tx.getTransactionHash());
        const bool generic = it != named.end() && tx.getTransactionData().description == it->second->genericText;
        return generic ? &it->second->description : nullptr;
    };
    for (auto *map: {&wallets, &cardWallets}) {
        for (auto &[name, wallet]: *map) {
            const auto &held = wallet.transactionsView();
            for (size_t i = 0; i < held.size(); ++i)
                if (const std::string *shop = shopOf(held[i])) wallet.setRowDescription(i, *shop);
        }
    }
    for (const bool card: {false, true}) {
        for (auto &tx: card ? cardTransactions : transactions) {
            const std::string *shop = shopOf(tx);
            if (shop == nullptr) continue;
            tx.setDescription(*shop);
            registerAppendKeys(card, {tx});
        }
    }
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
