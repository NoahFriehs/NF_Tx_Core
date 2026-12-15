// The v2 save files: raw memory dumps of fixed-size C structs (read-only).

#ifndef NF_TX_CORE_BINARYLEGACYV2_H
#define NF_TX_CORE_BINARYLEGACYV2_H

#include "Enums.h"
#include "FileLog.h"
#include "Structs.h"
#include "Util/Util.h"   // TimestampConverter

namespace BinaryUtil {

// ---------------------------------------------------------------------------
// Legacy v2 files: raw memory dumps of fixed-size C structs (read-only).
// The layouts below are byte-compatible with the structs the old writer
// dumped; do not change field order, types or sizes.
// (Old MagicNumbers: MAX_WALLETS=100, MAX_STRING_LENGTH=100, MAX_DATE_LENGTH=40,
//  MAX_TRANSACTIONS=1000.)
// ---------------------------------------------------------------------------
namespace V2 {

inline constexpr int kMaxWallets = 100;
inline constexpr int kMaxString = 100;
inline constexpr int kMaxDate = 40;
inline constexpr int kMaxTxs = 1000;

struct Transaction {
    int transactionId{};
    int walletId{-1};
    int fromWalletId{};
    char description[kMaxString]{};
    char dateTimeStr[kMaxDate]{};
    char currencyType[kMaxString]{};
    char toCurrencyType[kMaxString]{};
    long double amount{};
    long double toAmount{};
    long double nativeAmount{};
    long double amountBonus{};
    TransactionType transactionType{NONE};
    char transactionTypeString[kMaxString]{};
    char transactionHash[64]{};
    bool isOutsideTransaction{false};
    char notes[255]{};
};

struct Wallet {
    int walletId{};
    Transaction transactions[kMaxTxs]{};
    int numTransactions{};
    char currencyType[kMaxString]{};
    long double balance{};
    long double nativeBalance{};
    long double bonusBalance{};
    long double moneySpent{};
    bool isOutsideWallet{};
    char notes[kMaxString]{};
};

struct State {
    bool isBig{};
    bool hasTxData{};
    bool hasCardTxData{};
    bool isReadyFlag{};
    int txIdCounter{};
    int walletIdCounter{};
    char currencies[kMaxWallets][kMaxString] = {};
    char cardTxTypes[kMaxWallets][kMaxString] = {};
};

inline TransactionStruct convertTransaction(const V2::Transaction &t) {
    TransactionStruct s;
    s.transactionId = t.transactionId;
    s.walletId = t.walletId;
    s.fromWalletId = t.fromWalletId;
    s.description = t.description;
    s.transactionDate = TimestampConverter::stringToTm(t.dateTimeStr);
    s.currencyType = t.currencyType;
    s.toCurrencyType = t.toCurrencyType;
    s.amount = t.amount;
    s.toAmount = t.toAmount;
    s.nativeAmount = t.nativeAmount;
    s.amountBonus = t.amountBonus;
    s.transactionType = t.transactionType;
    s.transactionTypeString = t.transactionTypeString;
    s.transactionHash = t.transactionHash;
    s.isOutsideTransaction = t.isOutsideTransaction;
    s.notes = t.notes;
    return s;
}

inline WalletStruct convertWallet(const V2::Wallet &v) {
    WalletStruct w;
    w.walletId = v.walletId;
    w.currencyType = v.currencyType;
    w.balance = v.balance;
    w.nativeBalance = v.nativeBalance;
    w.bonusBalance = v.bonusBalance;
    w.moneySpent = v.moneySpent;
    w.isOutsideWallet = v.isOutsideWallet;
    w.notes = v.notes;
    int n = v.numTransactions;
    if (n < 0) n = 0;
    if (n > kMaxTxs) {
        FileLog::e("BinaryUtil", "Corrupt numTransactions " + std::to_string(n) +
                                       ", clamping to " + std::to_string(kMaxTxs));
        n = kMaxTxs;
    }
    w.transactions.reserve(n);
    for (int i = 0; i < n; i++) {
        w.transactions.push_back(convertTransaction(v.transactions[i]));
    }
    return w;
}

} // namespace V2

} // namespace BinaryUtil

#endif // NF_TX_CORE_BINARYLEGACYV2_H
