// TransactionManager: the restore from the app's own export.

#include "RowSource.h"
#include <algorithm>
#include "TransactionManager.h"
#include "FileLog.h"
#include "ExportCsv.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace {

//! The header line without a BOM and line ends.
std::string headerOf(std::string header) {
    if (header.rfind("\xEF\xBB\xBF", 0) == 0) header.erase(0, 3);
    while (!header.empty() && (header.back() == '\r' || header.back() == '\n')) header.pop_back();
    return header;
}

bool close(long double a, long double b) {
    return std::fabs(a - b) <= 1e-9L * std::max({1.0L, std::fabs(a), std::fabs(b)});
}

//! A minute count that orders and matches row times (not a calendar value).
long long minuteOf(const std::tm &date) {
    return ((((static_cast<long long>(date.tm_year) * 12 + date.tm_mon) * 31 + date.tm_mday) * 24 + date.tm_hour) *
            60) + date.tm_min;
}

//! The amount column holds ten digits, the balance delta all of them: where
//! the delta is the same amount, it gives the digits.
long double exactAmount(const CsvExport::Row &row) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.10g", static_cast<double>(std::fabs(row.balanceDelta)));
    const long double rounded = std::strtod(buf, nullptr);
    if (row.balanceDelta == 0.0L || std::fabs(rounded - std::fabs(row.amount)) > 1e-12L * rounded) return row.amount;
    return std::copysign(std::fabs(row.balanceDelta), row.amount);
}

//! A v3 row as exported whole: no inference from its delta.
TransactionStruct v3Struct(const CsvExport::Row &row, int id, bool card) {
    TransactionStruct s;
    s.transactionId = id;
    s.transactionDate = row.date;
    s.description = row.description;
    s.currencyType = row.currency;
    s.toCurrencyType = row.toCurrency;
    s.amount = exactAmount(row);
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
    return s;
}

//! A v2 row without its id: the apply path the row went through, read back
//! from its delta - added (+amount), withdrawn (-amount) or credited with
//! the to-side amount; a row that booked nothing was excluded from the totals.
TransactionStruct v2Struct(const CsvExport::Row &row) {
    TransactionStruct s;
    s.transactionDate = row.date;
    s.description = row.description;
    s.currencyType = row.currency;
    s.amount = exactAmount(row);
    s.transactionTypeString = row.txKind;
    s.transactionType = ttConverter(row.txKind);
    s.amountBonus = row.bonusDelta;
    const bool booked = row.balanceDelta != 0.0L || row.bonusDelta != 0.0L || row.spent != 0.0L;
    if (!booked && row.amount != 0.0L) {
        s.excludedFromTotals = true;
    } else if (row.amount != 0.0L && close(row.balanceDelta, -row.amount) && !close(row.balanceDelta, row.amount)) {
        s.nativeAmount = -row.spent;
    } else {
        s.nativeAmount = row.spent;
        if (!close(row.balanceDelta, row.amount)) s.toAmount = row.balanceDelta;
    }
    s.isOutsideTransaction = row.walletKind == "outside";
    return s;
}

} // namespace

size_t TransactionManager::restoreOwnExport(const std::vector<std::string> &lines,
                                            std::string &sheetSection) {
    std::lock_guard<std::mutex> lock(mutex);
    sheetSection.clear();
    if (lines.empty()) return 0;
    const std::string header = headerOf(lines[0]);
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

    // v3: the exported row id -> the restored one, and whether the group's
    // row is in the bucket yet (a group without a primary copy falls back
    // to its first copy).
    struct Group {
        int id;
        bool inBucket;
        bool card;
        bool booked;   // a wallet holds a copy
        BaseTransaction first;
    };
    std::map<int, Group> groups;
    std::vector<std::pair<size_t, int>> listedApart;   // "unbooked" rows: index in `transactions`, group

    // Every copy of a row names the wallet of the row itself (the primary
    // copy): that is how a load tells the row from its fee settled in
    // another coin. The primary copy may come after the others in the file.
    std::map<int, std::pair<std::string, std::string>> rowWallets;   // group -> wallet kind, name
    if (v3) {
        for (size_t i = 1; i < lines.size() && headerOf(lines[i]) != CsvExport::kBalanceSheetMarker; ++i) {
            CsvExport::Row row;
            if (!CsvExport::parseRow(headerOf(lines[i]), row, true) || !row.primary) continue;
            if (row.walletKind == "unbooked" || row.walletKind == "unbooked-card") continue;
            rowWallets.try_emplace(row.group, row.walletKind == "outside" ? "crypto" : row.walletKind, row.wallet);
        }
    }
    const auto walletOf = [this](const std::string &kind, const std::string &name) -> Wallet & {
        const bool outside = kind == "outside";
        Wallet &wallet = getOrCreateWallet(kind == "card" ? cardWallets : outside ? outWallets : wallets, name);
        if (outside) wallet.setIsOutWallet(true);
        return wallet;
    };
    // The outside copy of a transfer belongs to its coin's wallet, as after an import.
    const auto ownerOf = [&walletOf](const CsvExport::Row &row) {
        return row.walletKind == "outside" ? walletOf("crypto", row.wallet).getWalletId() : -1;
    };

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
                group.booked = false;
            }
            BaseTransaction tx;
            tx.fromTransactionStruct(v3Struct(row, group.id, card));
            // A swap's own row stands in no wallet: -1, since the default 0 is the first wallet of the process.
            const auto own = rowWallets.find(row.group);
            tx.setFromWalletId(own == rowWallets.end() ? -1 : walletOf(own->second.first, own->second.second).getWalletId());

            if (row.walletKind != "unbooked" && row.walletKind != "unbooked-card") {
                walletOf(row.walletKind, row.wallet).restoreRow(tx, {row.balanceDelta, row.spent, row.bonusDelta}, ownerOf(row));
                group.booked = true;
            } else if (!card && row.primary && !group.inBucket) {
                listedApart.emplace_back(transactions.size(), row.group);
            }
            if (fresh) group.first = tx;
            if (row.primary && !group.inBucket) {
                (card ? cardTransactions : transactions).push_back(tx);
                group.inBucket = true;
            }
            ++restored;
            continue;
        }

        TransactionStruct s = v2Struct(row);
        const PairKey key{row.txKind, row.description, row.currency, minuteOf(row.date), row.amount};
        const std::string walletId = row.walletKind + ";" + row.wallet;

        const bool card = row.walletKind == "card";
        Wallet &wallet = walletOf(row.walletKind, row.wallet);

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
        wallet.restoreRow(tx, {row.balanceDelta, row.spent, row.bonusDelta}, ownerOf(row));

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

    // A row listed beside its wallet copies (a swap) names its coin's wallet
    // like they do; a row no wallet holds stays without one.
    for (const auto &[index, group]: listedApart) {
        if (!groups.at(group).booked) continue;
        const auto wallet = wallets.find(transactions[index].getCurrencyType());
        if (wallet != wallets.end()) transactions[index].setWalletId(wallet->second.getWalletId());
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
    upgradeLegacyRows();
    guessCopyRoles();
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);
    failedLines = failed;
    isReadyFlag = true;
    FileLog::i("TransactionManager",
               "Restored " + std::to_string(restored) + " row(s) from the app's own export (v" +
                       (v3 ? "3" : v2 ? "2" : "1") + "), " + std::to_string(failed) + " line(s) failed");
    redrawSwapCosts();
    return restored;
}
