// TransactionManager: the own-export restore and the Trade Republic statement / export import.
#include "TransactionParser.h"
#include "RowSource.h"

#include <set>
#include <unordered_set>
#include <stdexcept>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <ctime>
#include <unordered_map>
#include <unordered_set>
#include "TransactionManager.h"
#include "FileLog.h"
#include "BinaryUtil.h"
#include "ExportCsv.h"
#include "FlatexNote.h"
#include "TradeRepublic.h"
#include "MappedCsv.h"
#include "Util/Util.h"
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <map>

size_t TransactionManager::restoreOwnExport(const std::vector<std::string> &lines,
                                            std::string &sheetSection) {
    std::lock_guard<std::mutex> lock(mutex);
    sheetSection.clear();
    if (lines.empty()) return 0;
    std::string header = lines[0];
    if (header.rfind("\xEF\xBB\xBF", 0) == 0) header.erase(0, 3);
    while (!header.empty() && (header.back() == '\r' || header.back() == '\n')) header.pop_back();
    const bool v3 = header == CsvExport::kHeaderLine;
    const bool v2 = v3 || header == CsvExport::kHeaderLineV2;
    if (!v2 && header != CsvExport::kHeaderLineV1) return 0;

    // Same-row copies: one crypto row booked into two wallets (a transfer
    // in the inner AND the outside wallet, a viban purchase in both of its
    // currencies) keeps one id, so the row list shows it once. Identical
    // rows in the SAME wallet are separate rows.
    struct PairKey {
        std::string kind, description, currency;
        long long minute;
        long double amount;
        bool operator<(const PairKey &o) const {
            return std::tie(kind, description, currency, minute, amount) <
                   std::tie(o.kind, o.description, o.currency, o.minute, o.amount);
        }
    };
    struct Unpaired {
        std::string wallet;   // kind + name
        size_t index;         // in `transactions`
    };
    std::multimap<PairKey, Unpaired> unpaired;

    auto close = [](long double a, long double b) {
        return std::fabs(a - b) <= 1e-9L * std::max({1.0L, std::fabs(a), std::fabs(b)});
    };

    // v3: the exported row id -> the restored one, and whether the group's
    // row is in the bucket yet (a group without a primary copy falls back
    // to its first copy).
    struct Group {
        int id;
        bool inBucket;
        bool card;
        BaseTransaction first;
    };
    std::map<int, Group> groups;

    size_t restored = 0;
    size_t failed = 0;
    bool inSheet = false;
    for (size_t i = 1; i < lines.size(); ++i) {
        std::string line = lines[i];
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        if (line == CsvExport::kBalanceSheetMarker) {
            inSheet = true;
            continue;
        }
        if (line.rfind("# exported ", 0) == 0) continue;
        if (inSheet) {
            if (!sheetSection.empty()) sheetSection += '\n';
            sheetSection += line;
            continue;
        }
        if (!v2) {
            // v1 rows carry no ledger: not restorable; counted, so the
            // import reports them as skipped.
            ++failed;
            continue;
        }
        CsvExport::Row row;
        if (!CsvExport::parseRow(line, row, v3)) {
            ++failed;
            continue;
        }
        if (v3) {
            // The row is exported whole: no inference from its delta.
            const bool card = row.walletKind == "card" || row.walletKind == "unbooked-card";
            auto [it, fresh] = groups.try_emplace(row.group);
            Group &group = it->second;
            if (fresh) {
                group.id = BaseTransaction::getTxIdCounter();
                BaseTransaction::setTxIdCounter(group.id + 1);
                group.inBucket = false;
                group.card = card;
            }
            TransactionStruct s;
            s.transactionId = group.id;
            s.transactionDate = row.date;
            s.description = row.description;
            s.currencyType = row.currency;
            s.toCurrencyType = row.toCurrency;
            s.amount = row.amount;
            s.toAmount = row.toAmount;
            s.nativeAmount = row.nativeAmount;
            s.amountBonus = row.amountBonus;
            s.transactionTypeString = row.txKind;
            s.transactionType = row.typeOrdinal >= 0 && row.typeOrdinal <= kLastTransactionType
                                        ? static_cast<TransactionType>(row.typeOrdinal)
                                        : ttConverter(row.txKind);
            s.transactionHash = row.hash;
            s.notes = row.notes;
            // The export has no source column: the row's own marks tell it.
            s.source = guessRowSource(row.hash, row.notes, row.txKind, card);
            s.excludedFromTotals = (row.flags & 1) != 0;
            s.isOutsideTransaction = (row.flags & 2) != 0;
            BaseTransaction tx;
            tx.fromTransactionStruct(s);

            if (row.walletKind != "unbooked" && row.walletKind != "unbooked-card") {
                const bool outside = row.walletKind == "outside";
                std::map<std::string, Wallet> &target = card ? cardWallets : outside ? outWallets : wallets;
                Wallet &wallet = getOrCreateWallet(target, row.wallet);
                if (outside) wallet.setIsOutWallet(true);
                wallet.restoreRow(tx, {row.balanceDelta, row.spent, row.bonusDelta});
            }
            if (fresh) group.first = tx;
            if (row.primary && !group.inBucket) {
                (card ? cardTransactions : transactions).push_back(tx);
                group.inBucket = true;
            }
            ++restored;
            continue;
        }

        // The apply path the row went through, read back from its delta:
        // added (+amount), withdrawn (-amount) or credited with the to-side
        // amount; a row that booked nothing was excluded from the totals.
        TransactionStruct s;
        s.transactionDate = row.date;
        s.description = row.description;
        s.currencyType = row.currency;
        s.amount = row.amount;
        s.transactionTypeString = row.txKind;
        s.transactionType = ttConverter(row.txKind);
        s.amountBonus = row.bonusDelta;
        const bool booked = row.balanceDelta != 0.0L || row.bonusDelta != 0.0L || row.spent != 0.0L;
        if (!booked && row.amount != 0.0L) {
            s.excludedFromTotals = true;
        } else if (row.amount != 0.0L && close(row.balanceDelta, -row.amount) &&
                   !close(row.balanceDelta, row.amount)) {
            s.nativeAmount = -row.spent;
        } else {
            s.nativeAmount = row.spent;
            if (!close(row.balanceDelta, row.amount)) s.toAmount = row.balanceDelta;
        }
        s.isOutsideTransaction = row.walletKind == "outside";

        const long long minute =
                ((((static_cast<long long>(row.date.tm_year) * 12 + row.date.tm_mon) * 31 +
                   row.date.tm_mday) * 24 + row.date.tm_hour) * 60) + row.date.tm_min;
        const PairKey key{row.txKind, row.description, row.currency, minute, row.amount};
        const std::string walletId = row.walletKind + ";" + row.wallet;

        const bool card = row.walletKind == "card";
        const bool outside = row.walletKind == "outside";
        std::map<std::string, Wallet> &target = card ? cardWallets : outside ? outWallets : wallets;
        Wallet &wallet = getOrCreateWallet(target, row.wallet);
        if (outside) wallet.setIsOutWallet(true);

        auto paired = unpaired.end();
        if (!card) {
            for (auto [it, end] = unpaired.equal_range(key); it != end; ++it) {
                if (it->second.wallet != walletId) {
                    paired = it;
                    break;
                }
            }
        }
        if (paired != unpaired.end()) {
            s.transactionId = transactions[paired->second.index].getTransactionId();
        } else {
            s.transactionId = BaseTransaction::getTxIdCounter();
            BaseTransaction::setTxIdCounter(s.transactionId + 1);
        }
        BaseTransaction tx;
        tx.fromTransactionStruct(s);
        wallet.restoreRow(tx, {row.balanceDelta, row.spent, row.bonusDelta});

        if (card) {
            cardTransactions.push_back(tx);
        } else if (paired != unpaired.end()) {
            // The later copy wins, as on a load: the outside copy of a
            // transfer is the row as parsed (the inner one has its EUR value
            // zeroed).
            transactions[paired->second.index] = tx;
            unpaired.erase(paired);
        } else {
            unpaired.emplace(key, Unpaired{walletId, transactions.size()});
            transactions.push_back(tx);
        }
        ++restored;
    }

    for (auto &[exported, group]: groups) {
        if (group.inBucket) continue;
        (group.card ? cardTransactions : transactions).push_back(group.first);
    }

    hasTxData = !transactions.empty();
    hasCardTxData = !cardTransactions.empty();
    currencies.clear();
    for (const auto &entry: wallets) currencies.push_back(entry.first);
    cardTxTypes.clear();
    for (const auto &entry: cardWallets) cardTxTypes.push_back(entry.first);
    currentMode = Mode::OwnExport;
    restoredBase_ = true;
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);
    failedLines = failed;
    isReadyFlag = true;
    fillMissingSources();
    FileLog::i("TransactionManager",
               "Restored " + std::to_string(restored) + " row(s) from the app's own export (v" +
                       (v3 ? "3" : v2 ? "2" : "1") + "), " + std::to_string(failed) + " line(s) failed");
    return restored;
}

size_t TransactionManager::importTradeRepublic(const std::vector<std::string> &lines) {
    std::lock_guard<std::mutex> lock(mutex);
    const bool csv = TrStatement::looksLikeCsv(lines);
    const TrStatement::Statement st = csv ? TrStatement::parseCsv(lines) : TrStatement::parseStatement(lines);
    failedLines = st.failed;
    if (st.rows.empty()) return 0;

    // Every booked row is tagged with its source: the export (gross, with
    // its tax rows) supersedes the statement (net) on the days it covers.
    const std::string kStatementTag = TrStatement::kStatementTag;
    const std::string kExportTag = TrStatement::kExportTag;
    auto dayOf = [](const std::tm &t) { return (t.tm_year + 1900) * 10000L + (t.tm_mon + 1) * 100L + t.tm_mday; };
    auto tagged = [](const BaseTransaction &tx, const std::string &tag) {
        return tx.getTransactionHash().compare(0, tag.size(), tag) == 0;
    };
    long exportFrom = 0, exportTo = 0;
    auto widen = [&](const std::tm &t) {
        const long d = dayOf(t);
        if (exportFrom == 0 || d < exportFrom) exportFrom = d;
        if (d > exportTo) exportTo = d;
    };
    if (csv) {
        for (const auto &row: st.rows) widen(row.date);
        const long from = exportFrom, to = exportTo;
        removeTransactionsWhere(
                [&](const BaseTransaction &tx) {
                    const long d = dayOf(tx.getTransactionData().transactionDate);
                    return tagged(tx, kStatementTag) && d >= from && d <= to;
                },
                "of a Trade Republic statement the transaction export covers");
    } else {
        for (const auto *bucket: {&transactions, &cardTransactions})
            for (const auto &tx: *bucket)
                if (tagged(tx, kExportTag)) widen(tx.getTransactionData().transactionDate);
    }

    // Duplicates are rows an EARLIER file booked (overlapping statements);
    // identical rows inside this statement are separate rows.
    const auto before = appendCryptoKeys_;
    std::string hash = kStatementTag;
    auto make = [&hash](const std::tm &date, const std::string &currency, long double amount, long double spent,
                        const std::string &kind, const std::string &description) {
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
    };

    std::vector<TrStatement::Row> rows = st.rows;
    if (std::fabs(st.opening) > 0.005) {
        TrStatement::Row opening;
        opening.date = rows.front().date;
        opening.type = "Opening balance";
        opening.description = "Trade Republic opening balance";
        opening.amount = st.opening;
        rows.insert(rows.begin(), opening);
    }

    size_t booked = 0;
    size_t duplicates = 0;
    size_t covered = 0;
    // Private-market orders (an ELTIF) carry no ISIN or quantity: they wait
    // here until a sale of more than the statement holds names the asset.
    std::vector<const TrStatement::Row *> privateOrders;
    std::map<std::string, double> held;
    // An asset this statement buys is no private-market position: an
    // oversale of it stays uncovered instead of consuming the orders.
    std::set<std::string> boughtHere;
    for (const auto &row: rows) {
        TrStatement::Trade t;
        if (row.hasTrade) t = row.trade;
        else if (row.type != "Handel" || !TrStatement::parseTrade(row.description, t)) continue;
        if (!t.buy) continue;
        const std::string coin = TrStatement::cryptoSymbolOf(t.isin);
        boughtHere.insert(coin.empty() ? t.isin : coin);
    }
    // A unit price per asset from its unambiguous trades: the yardstick for
    // a quantity both separators can read ("1.000").
    std::map<std::string, double> unitPrice;
    for (const auto &row: rows) {
        TrStatement::Trade t;
        if (row.hasTrade || row.type != "Handel" || !TrStatement::parseTrade(row.description, t)) continue;
        const double value = row.value >= 0 ? row.value : std::fabs(row.amount);
        if (t.altQuantity == 0 && value > 0) unitPrice.emplace(t.isin, value / t.quantity);
    }
    const std::string kOpeningKind = "Trade Republic Opening balance";
    int openingId = -1;
    size_t seen = 0;
    for (const auto &row: rows) {
        if (parseBudgetExceeded()) {
            FileLog::e("TransactionManager", "Parse budget exceeded: Trade Republic import stopped early");
            markLastParseCut(static_cast<int>(rows.size() - seen));
            break;
        }
        ++seen;
        if (!csv && exportTo != 0 && dayOf(row.date) >= exportFrom && dayOf(row.date) <= exportTo) {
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
            if (before.count(appendKeyOf(cash, restoredBase_)) > 0) {
                ++duplicates;
                continue;
            }
            getOrCreateWallet(wallets, "EUR").addTransaction(cash);
            transactions.push_back(cash);
            appendCryptoKeys_.insert(appendKeyOf(cash, restoredBase_));
            if (kind == kOpeningKind) openingId = cash.getTransactionId();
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
        if (!csv && row.type == "Handel" && row.amount < 0 && row.description.rfind("Private Markets", 0) == 0) {
            privateOrders.push_back(&row);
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
        if (const auto ref = unitPrice.find(trade.isin);
                ref != unitPrice.end() && TrStatement::preferAlternate(trade, value, ref->second)) {
            FileLog::w("TransactionManager", "Trade Republic quantity read the other way (unit price " +
                                             std::to_string(value / trade.quantity) + " vs " +
                                             std::to_string(ref->second) + "): " + row.description.substr(0, 120));
            trade.quantity = trade.altQuantity;
        }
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
            for (const auto *order: privateOrders) cost += std::fabs(order->amount);
            const double quantity = trade.quantity - std::max(0.0, held[asset]);
            BaseTransaction buy = make(privateOrders.front()->date, asset, quantity, cost, "crypto_purchase",
                                       privateOrders.front()->description + " " + trade.isin + " " + trade.name);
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
        if (!trade.buy) {
            TransactionStruct s = tx.getTransactionStruct();
            s.toCurrencyType = "EUR";
            s.toAmount = value;
            tx.fromTransactionStruct(s);
        }
        getOrCreateWallet(wallets, asset).addTransaction(tx);
        transactions.push_back(tx);
        if (std::find(currencies.begin(), currencies.end(), asset) == currencies.end()) currencies.push_back(asset);
    }

    // A statement's opening balance is the money held before it: only the
    // earliest one is new money, every later one repeats the cash the
    // statements before it already booked (in any import order).
    auto isOpening = [&](const BaseTransaction &tx) {
        return tagged(tx, kStatementTag) && tx.getTransactionTypeString() == kOpeningKind;
    };
    long firstRowDay = 0;
    int keepId = -1;
    long keepDay = 0;
    for (const auto &tx: transactions) {
        if (!tagged(tx, kStatementTag) && !tagged(tx, kExportTag)) continue;
        const long d = dayOf(tx.getTransactionData().transactionDate);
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
                if (tx.getTransactionId() == openingId) ownOpeningDropped = true;
                return true;
            },
            "repeating an earlier Trade Republic statement's cash as an opening balance");
    if (ownOpeningDropped) --booked;

    hasTxData = hasTxData || booked > 0;
    if (std::find(currencies.begin(), currencies.end(), "EUR") == currencies.end()) currencies.push_back("EUR");
    if (hasCardTxData && std::find(cardTxTypes.begin(), cardTxTypes.end(), "Trade Republic") == cardTxTypes.end())
        cardTxTypes.push_back("Trade Republic");
    appendedDuplicateSkips_ += duplicates;
    isReadyFlag = true;
    FileLog::i("TransactionManager", std::string(csv ? "Trade Republic export: " : "Trade Republic statement: ") +
                                             std::to_string(booked) + " row(s) booked, " +
                                             std::to_string(duplicates) + " already booked, " +
                                             std::to_string(covered) + " covered by the export, " +
                                             std::to_string(st.failed) + " unreadable");
    return booked;
}

size_t TransactionManager::importFlatex(const std::vector<std::string> &lines) {
    std::lock_guard<std::mutex> lock(mutex);
    std::string why;
    const std::optional<FlatexNote::Note> note = FlatexNote::parse(lines, &why);
    if (!note) {
        failedLines = 1;
        FileLog::w("TransactionManager", "flatex trade confirmation not booked: " + why);
        return 0;
    }
    failedLines = 0;
    // The order number is the note's identity: the same note under another
    // file name (downloaded twice) books nothing.
    const std::string hash = FlatexNote::kTag + note->order;
    for (const auto &tx: transactions) {
        if (tx.getTransactionHash() == hash) {
            ++appendedDuplicateSkips_;
            return 0;
        }
    }

    // A buy costs the total paid (fees included); a sale returns the total
    // received (after fees and the KESt withheld). The sale's to-side keeps
    // the proceeds before the KESt: the tax pass reads the gain from it and
    // the difference as the KESt withheld.
    const long double total = std::fabs(note->total);
    TransactionStruct s;
    s.transactionId = BaseTransaction::getTxIdCounter();
    BaseTransaction::setTxIdCounter(s.transactionId + 1);
    s.transactionDate = note->date;
    s.currencyType = note->isin;
    s.amount = note->buy ? note->quantity : -note->quantity;
    s.nativeAmount = note->buy ? total : -total;
    s.transactionTypeString = note->buy ? "crypto_purchase" : "crypto_viban_exchange";
    s.transactionType = note->buy ? crypto_purchase : crypto_viban_exchange;
    s.description = std::string("flatex ") + (note->buy ? "Kauf " : "Verkauf ") + note->name + " " + note->isin;
    s.transactionHash = hash;
    s.notes = "EUR";
    s.source = RowSourceTag::kFlatex;
    if (!note->buy) {
        s.toCurrencyType = "EUR";
        s.toAmount = note->value - note->fees;
    }
    BaseTransaction tx;
    tx.fromTransactionStruct(s);
    getOrCreateWallet(wallets, note->isin).addTransaction(tx);
    transactions.push_back(tx);
    appendCryptoKeys_.insert(appendKeyOf(tx, restoredBase_));
    if (std::find(currencies.begin(), currencies.end(), note->isin) == currencies.end())
        currencies.push_back(note->isin);
    hasTxData = true;
    isReadyFlag = true;
    FileLog::i("TransactionManager", std::string("flatex ") + (note->buy ? "buy" : "sale") + " booked: " +
                                     note->isin + " order " + note->order);
    return 1;
}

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
    const auto beforeCard = appendCardKeys_;
    // The stored mapped rows by key: a re-import refreshes a matched row's
    // tag (a profile's domestic switch) and text in place.
    auto mappedIndex = [this](const std::vector<BaseTransaction> &bucket) {
        std::map<AppendKey, size_t> index;
        for (size_t i = 0; i < bucket.size(); ++i) {
            const std::string &h = bucket[i].getTransactionHash();
            if (h.rfind("mp:", 0) == 0 || h.rfind("mpd:", 0) == 0) index.emplace(appendKeyOf(bucket[i], restoredBase_), i);
        }
        return index;
    };
    const auto cryptoIndex = mappedIndex(transactions);
    const auto cardIndex = mappedIndex(cardTransactions);
    size_t updated = 0;
    // true = the stored twin of [fresh] took its hash and text.
    auto refresh = [&](bool card, const BaseTransaction &fresh) {
        const auto &index = card ? cardIndex : cryptoIndex;
        const auto at = index.find(appendKeyOf(fresh, restoredBase_));
        if (at == index.end()) return false;
        BaseTransaction &stored = (card ? cardTransactions : transactions)[at->second];
        const TransactionData now = fresh.getTransactionData();
        if (stored.getTransactionHash() == fresh.getTransactionHash() &&
            stored.getTransactionData().description == now.description) {
            return false;
        }
        stored.setTransactionHash(fresh.getTransactionHash());
        stored.setDescription(now.description);
        auto &walletMap = card ? cardWallets : wallets;
        const std::string walletName = card ? stored.getTransactionData().transactionTypeString : stored.getCurrencyType();
        if (const auto w = walletMap.find(walletName); w != walletMap.end()) w->second.updateTransaction(stored);
        return true;
    };
    auto make = [](const std::tm &date, const std::string &currency, long double amount, long double spent,
                   long double bonus, const std::string &kind, TransactionType type, const std::string &description,
                   const std::string &hash, const std::string &native) {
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
    };
    auto addCurrency = [this](const std::string &c) {
        if (std::find(currencies.begin(), currencies.end(), c) == currencies.end()) currencies.push_back(c);
    };

    size_t booked = 0;
    size_t duplicates = 0;
    size_t unconverted = 0;
    size_t seen = 0;
    for (const auto &row: parsed.rows) {
        if (parseBudgetExceeded()) {
            FileLog::e("TransactionManager", "Parse budget exceeded: mapped import stopped early");
            markLastParseCut(static_cast<int>(parsed.rows.size() - seen));
            break;
        }
        ++seen;
        const std::string token = MappedCsv::kindToken(row.kind);
        // The kind token rides the hash: later passes (tax, income) read
        // the row's kind without the profile.
        const std::string tag = profile.domestic ? "mpd:" : "mp:";
        const std::string hash = tag + profile.id + ":" + token + (row.id.empty() ? "" : ":" + row.id);
        const std::string kindText = profile.name + " " + (row.word.empty() ? token : row.word);
        const bool earning = row.kind == Kind::Dividend || row.kind == Kind::Interest || row.kind == Kind::Tax;
        // Income names its security: the tax pass tells a fund distribution from a dividend by the ISIN.
        std::string description = row.description;
        if (earning && !row.asset.empty() && description.find(row.asset) == std::string::npos)
            description += (description.empty() ? "" : " ") + row.asset;
        bool rowBooked = false;

        // The cash leg: the gross amount less what the row's fee and tax took.
        // A card file's payments are its card wallet's alone (no cash account
        // behind it here): a cash leg too would count each one twice.
        if (profile.bookCash && profile.target != MappedCsv::Target::Card && row.kind != Kind::Reward &&
            row.kind != Kind::TransferIn && row.kind != Kind::TransferOut) {
            long double cash = row.cash;
            if (row.kind == Kind::Buy) cash -= row.fee;
            if (row.kind == Kind::Sell) cash -= row.fee + row.tax;
            BaseTransaction tx = make(row.date, row.currency, cash, earning ? 0.0L : cash, 0.0L, kindText,
                                      ttConverter(kindText), description, hash, row.currency);
            if (beforeCrypto.count(appendKeyOf(tx, restoredBase_)) > 0) {
                bool changed = refresh(false, tx);
                if ((row.kind == Kind::Dividend || row.kind == Kind::Interest) && row.tax > 0.0) {
                    const BaseTransaction taxTx = make(row.date, row.currency, -row.tax, 0.0L, 0.0L,
                                                       profile.name + " TAX", ttConverter(profile.name + " TAX"),
                                                       description,
                                                       tag + profile.id + ":TAX" + (row.id.empty() ? "" : ":" + row.id),
                                                       row.currency);
                    changed = refresh(false, taxTx) || changed;
                }
                if (!row.asset.empty() && row.quantity != 0.0) {
                    // The position leg of the same row (no key of its own): its stored twin by text, amount, day.
                    BaseTransaction asset = make(row.date, row.asset, row.quantity, 0.0L, 0.0L, "", NONE,
                                                 row.description, hash, row.currency);
                    changed = refresh(false, asset) || changed;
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
            // Tax withheld on income is its own row: the income stays gross.
            if ((row.kind == Kind::Dividend || row.kind == Kind::Interest) && row.tax > 0.0) {
                const std::string taxHash = tag + profile.id + ":TAX" + (row.id.empty() ? "" : ":" + row.id);
                const std::string taxKind = profile.name + " TAX";
                BaseTransaction taxTx = make(row.date, row.currency, -row.tax, 0.0L, 0.0L, taxKind,
                                             ttConverter(taxKind), description, taxHash, row.currency);
                getOrCreateWallet(wallets, row.currency).addTransaction(taxTx);
                transactions.push_back(taxTx);
                appendCryptoKeys_.insert(appendKeyOf(taxTx, restoredBase_));
            }
        }

        if (row.kind == Kind::Card || profile.target == MappedCsv::Target::Card) {
            BaseTransaction card = make(row.date, row.currency, row.cash, row.cash, 0.0L, profile.name, STRING,
                                        row.description, hash, row.currency);
            if (beforeCard.count(appendKeyOf(card, restoredBase_)) > 0) {
                if (rowBooked) ++booked;
                else if (refresh(true, card)) ++updated;
                else ++duplicates;
                continue;
            }
            getOrCreateWallet(cardWallets, profile.name).addTransaction(card);
            cardTransactions.push_back(card);
            appendCardKeys_.insert(appendKeyOf(card, restoredBase_));
            hasCardTxData = true;
            if (std::find(cardTxTypes.begin(), cardTxTypes.end(), profile.name) == cardTxTypes.end())
                cardTxTypes.push_back(profile.name);
            ++booked;
            continue;
        }

        if (row.asset.empty() || row.quantity == 0.0) {
            if (rowBooked) ++booked;
            continue;
        }
        // The asset leg costs what the cash leg paid (a buy) or returned (a
        // sale), so a trade moves no money spent overall.
        BaseTransaction tx;
        switch (row.kind) {
            case Kind::Buy:
                tx = make(row.date, row.asset, row.quantity, std::fabs(row.cash) + row.fee, 0.0L,
                          "crypto_purchase", crypto_purchase, row.description, hash, row.currency);
                break;
            case Kind::Sell: {
                const long double proceeds = std::fabs(row.cash) - row.fee - row.tax;
                tx = make(row.date, row.asset, row.quantity, -proceeds, 0.0L, "crypto_viban_exchange",
                          crypto_viban_exchange, row.description, hash, row.currency);
                TransactionStruct s = tx.getTransactionStruct();
                s.toCurrencyType = row.currency;
                s.toAmount = proceeds;
                tx.fromTransactionStruct(s);
                break;
            }
            case Kind::Reward:
                tx = make(row.date, row.asset, row.quantity, 0.0L, row.quantity, "admin_wallet_credited",
                          admin_wallet_credited, row.description, hash, "EUR");
                break;
            case Kind::TransferIn:
                tx = make(row.date, row.asset, row.quantity, 0.0L, 0.0L, "crypto_deposit", crypto_deposit,
                          row.description, hash, "EUR");
                break;
            case Kind::TransferOut:
                tx = make(row.date, row.asset, row.quantity, 0.0L, 0.0L, "crypto_withdrawal", crypto_withdrawal,
                          row.description, hash, "EUR");
                break;
            default:
                if (rowBooked) ++booked;
                continue;
        }
        // A cost in another currency is EUR at the day's rate; without a
        // rate yet the code stays in the notes (FXNEEDS asks for it, the
        // re-import after the fetch converts it).
        if (!TransactionParser::convertNativeToEur(tx)) ++unconverted;
        if (!rowBooked) {
            // A position leg without a cash row: its own duplicate key.
            if (beforeCrypto.count(appendKeyOf(tx, restoredBase_)) > 0) {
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
                                             std::to_string(parsed.errors.size()) + " unreadable");
    return booked;
}
