// The record codecs of the save files: dates, transactions and wallets.

#ifndef NF_TX_CORE_BINARYCODEC_H
#define NF_TX_CORE_BINARYCODEC_H

#include <cstdint>
#include <cstring>
#include <ctime>

#include "BinaryIO.h"
#include "Structs.h"

namespace BinaryUtil {

// ---------------------------------------------------------------------------
// v3 records
// ---------------------------------------------------------------------------

// Beyond any calendar = damaged: the date code counts from year to year.
// The save asks it too: a record the load refuses costs the whole store.
inline bool storableDate(int year, int mon, int mday, int h, int mi, int s) {
    return year >= 0 && year <= 9999 && mon >= 0 && mon <= 12 && mday >= 0 && mday <= 31 &&
           h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && s >= 0 && s <= 60;
}

inline bool storableDate(const std::tm &tm) {
    return storableDate(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

// Date: wall-clock fields, exactly as they are displayed.
inline void writeDate(Writer &w, const std::tm &tm) {
    w.i32(tm.tm_year + 1900);
    w.u8(static_cast<uint8_t>(tm.tm_mon + 1));
    w.u8(static_cast<uint8_t>(tm.tm_mday));
    w.u8(static_cast<uint8_t>(tm.tm_hour));
    w.u8(static_cast<uint8_t>(tm.tm_min));
    w.u8(static_cast<uint8_t>(tm.tm_sec));
}

inline bool readDate(Reader &r, std::tm &tm) {
    int32_t year = 0;
    uint8_t mon = 0, mday = 0, h = 0, mi = 0, s = 0;
    if (!r.i32(year)) return false;
    if (!r.u8(mon) || !r.u8(mday) || !r.u8(h) || !r.u8(mi) || !r.u8(s)) return false;
    if (!storableDate(year, mon, mday, h, mi, s)) return false;
    std::memset(&tm, 0, sizeof(tm));
    tm.tm_year = year - 1900;
    tm.tm_mon = mon - 1;
    tm.tm_mday = mday;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
    return true;
}

// The writer always emits the CURRENT layout (v4: two flag bytes).
inline void writeTransaction(Writer &w, const TransactionData &t) {
    w.i32(t.transactionId);
    w.i32(t.walletId);
    w.i32(t.fromWalletId);
    w.i32(t.transactionTypeOrdinal);
    writeDate(w, t.transactionDate);
    w.f64(static_cast<double>(t.amount));
    w.f64(static_cast<double>(t.toAmount));
    w.f64(static_cast<double>(t.nativeAmount));
    w.f64(static_cast<double>(t.amountBonus));
    w.u8(t.isOutsideTransaction ? 1 : 0);
    w.u8(t.excludedFromTotals ? 1 : 0);
    w.string(t.description);
    w.string(t.currencyType);
    w.string(t.toCurrencyType);
    w.string(t.transactionTypeString);
    w.string(t.transactionHash);
    w.string(t.notes);
    w.string(t.source);
    w.string(t.party);
    w.u8(static_cast<uint8_t>(t.copyRole));
}

// [layout] selects the record shape of the FILE (the v3 record has no
// excludedFromTotals byte; the version byte decides which one applies).
inline bool readTransaction(Reader &r, TransactionData &t, TxRecordLayout layout) {
    if (!r.i32(t.transactionId)) return false;
    if (!r.i32(t.walletId)) return false;
    if (!r.i32(t.fromWalletId)) return false;
    if (!r.i32(t.transactionTypeOrdinal)) return false;
    if (!readDate(r, t.transactionDate)) return false;
    double amount = 0, toAmount = 0, nativeAmount = 0, amountBonus = 0;
    if (!r.f64(amount)) return false;
    if (!r.f64(toAmount)) return false;
    if (!r.f64(nativeAmount)) return false;
    if (!r.f64(amountBonus)) return false;
    t.amount = amount;
    t.toAmount = toAmount;
    t.nativeAmount = nativeAmount;
    t.amountBonus = amountBonus;
    uint8_t outside = 0;
    if (!r.u8(outside)) return false;
    t.isOutsideTransaction = outside != 0;
    if (layout != TxRecordLayout::V3) {
        // The excludedFromTotals byte exists from the v4 record on; a v3
        // file has none, so the flag defaults to false for it.
        uint8_t excluded = 0;
        if (!r.u8(excluded)) return false;
        t.excludedFromTotals = excluded != 0;
    }
    if (!r.string(t.description)) return false;
    if (!r.string(t.currencyType)) return false;
    if (!r.string(t.toCurrencyType)) return false;
    if (!r.string(t.transactionTypeString)) return false;
    if (!r.string(t.transactionHash)) return false;
    if (!r.string(t.notes)) return false;
    t.party.clear();
    t.copyRole = CopyRole::Row;
    if (layout == TxRecordLayout::V3 || layout == TxRecordLayout::V4) return true;
    if (!r.string(t.source)) return false;
    if (layout == TxRecordLayout::V7) return true;
    if (!r.string(t.party)) return false;
    if (layout == TxRecordLayout::V8) return true;
    uint8_t role = 0;
    if (!r.u8(role) || role > kLastCopyRole) return false;
    t.copyRole = static_cast<CopyRole>(role);
    return true;
}

inline TransactionData toTransactionData(const TransactionStruct &s) {
    TransactionData d;
    d.transactionId = s.transactionId;
    d.walletId = s.walletId;
    d.fromWalletId = s.fromWalletId;
    d.description = s.description;
    d.transactionDate = s.transactionDate;
    d.currencyType = s.currencyType;
    d.toCurrencyType = s.toCurrencyType;
    d.amount = s.amount;
    d.toAmount = s.toAmount;
    d.nativeAmount = s.nativeAmount;
    d.amountBonus = s.amountBonus;
    d.transactionTypeOrdinal = static_cast<int>(s.transactionType);
    d.transactionTypeString = s.transactionTypeString;
    d.transactionHash = s.transactionHash;
    d.isOutsideTransaction = s.isOutsideTransaction;
    d.excludedFromTotals = s.excludedFromTotals;
    d.notes = s.notes;
    d.source = s.source;
    d.party = s.party;
    d.copyRole = s.copyRole;
    return d;
}

inline void writeWallet(Writer &w, const WalletStruct &wlt) {
    w.i32(wlt.walletId);
    w.f64(static_cast<double>(wlt.balance));
    w.f64(static_cast<double>(wlt.nativeBalance));
    w.f64(static_cast<double>(wlt.bonusBalance));
    w.f64(static_cast<double>(wlt.moneySpent));
    w.u8(wlt.isOutsideWallet ? 1 : 0);
    w.string(wlt.currencyType);
    w.string(wlt.notes);
    w.count(wlt.transactions.size());
    for (const auto &tx: wlt.transactions) {
        writeTransaction(w, toTransactionData(tx));
    }
}

// Smallest valid encoded transaction, per layout: fixed fields + 6
// zero-length strings + the layout's flag bytes (the v3/v4 difference
// is exactly ONE flag byte - it sits mid-record, which is why the
// layout is version-selected rather than probed).
inline constexpr size_t kMinTransactionSizeV3 =
        16 /*i32x4*/ + 9 /*date*/ + 32 /*f64x4*/ + 1 /*flags*/ + 24 /*string lens*/;
inline constexpr size_t kMinTransactionSizeV4 =
        16 /*i32x4*/ + 9 /*date*/ + 32 /*f64x4*/ + 2 /*flags*/ + 24 /*string lens*/;
inline constexpr size_t kMinTransactionSizeV7 = kMinTransactionSizeV4 + 4 /*source len*/;
inline constexpr size_t kMinTransactionSizeV8 = kMinTransactionSizeV7 + 4 /*party len*/;
inline constexpr size_t kMinTransactionSizeV9 = kMinTransactionSizeV8 + 1 /*copy role*/;

inline size_t minTransactionSize(TxRecordLayout layout) {
    if (layout == TxRecordLayout::V9) return kMinTransactionSizeV9;
    if (layout == TxRecordLayout::V8) return kMinTransactionSizeV8;
    if (layout == TxRecordLayout::V7) return kMinTransactionSizeV7;
    return layout == TxRecordLayout::V4 ? kMinTransactionSizeV4 : kMinTransactionSizeV3;
}
// Smallest valid encoded wallet: fixed fields + 2 empty strings + zero
// transactions. The count clamp must bound the count from ABOVE, so the
// worst case (no transactions) is what keeps it safe.
inline constexpr size_t kMinWalletSize = 4 /*id*/ + 32 /*4xf64*/ + 1 /*flags*/ + 4 + 4 /*2 string lens*/ + 4 /*tx count*/;

inline bool readWalletBody(Reader &r, WalletStruct &w, TxRecordLayout layout) {
    int32_t id = 0;
    double balance = 0, nativeBalance = 0, bonusBalance = 0, moneySpent = 0;
    uint8_t flags = 0;
    if (!r.i32(id)) return false;
    if (!r.f64(balance)) return false;
    if (!r.f64(nativeBalance)) return false;
    if (!r.f64(bonusBalance)) return false;
    if (!r.f64(moneySpent)) return false;
    if (!r.u8(flags)) return false;
    w.walletId = id;
    w.balance = balance;
    w.nativeBalance = nativeBalance;
    w.bonusBalance = bonusBalance;
    w.moneySpent = moneySpent;
    w.isOutsideWallet = (flags & 1) != 0;
    if (!r.string(w.currencyType)) return false;
    if (!r.string(w.notes)) return false;
    const size_t minTx = minTransactionSize(layout);
    const uint32_t txCount = r.count(static_cast<int>(minTx));
    w.transactions.reserve(txCount);
    for (uint32_t i = 0; i < txCount; i++) {
        TransactionData tx;
        if (!readTransaction(r, tx, layout)) return false;
        w.transactions.push_back(tx.getTransactionStruct());
    }
    return true;
}

} // namespace BinaryUtil

#endif // NF_TX_CORE_BINARYCODEC_H
