
#ifndef NF_TX_CORE_TRANSACTIONSTRUCT_H
#define NF_TX_CORE_TRANSACTIONSTRUCT_H

#include "../Enums.h"
#include "../Util/Util.h"
#include <string>
#include <ctime>
#include <cstring>

//! What a stored copy of a row stands for. One row can sit in several wallets with one id.
//! The values are the save's (v9): append only.
enum class CopyRole : unsigned char {
    Row,         //!< the row itself, in its own wallet or on both ends of a transfer
    FiatSide,    //!< the cash a trade took from or left in a fiat wallet
    SwapDebit,   //!< the coin a swap gave away
    Fee,         //!< a fee paid in a third coin: the amount goes out of this wallet
};
constexpr unsigned char kLastCopyRole = static_cast<unsigned char>(CopyRole::Fee);

struct TransactionStruct {
    int transactionId{};
    int walletId = -1;
    int fromWalletId{};
    std::string description = {};
    std::tm transactionDate{};
    std::string currencyType = {};
    std::string toCurrencyType = {};
    std::string feeAsset = {};
    long double amount{};
    long double toAmount{};
    long double nativeAmount{};
    long double amountBonus{};
    TransactionType transactionType = NONE;
    std::string transactionTypeString = {};
    std::string transactionHash = {};
    bool isOutsideTransaction = false;
    bool excludedFromTotals = false;
    std::string notes = {};
    //! Which export the row came from (RowSource.h); "" = unknown (filled on load).
    std::string source = {};
    //! A bank row's counterparty and account (MappedCsv::partyValue); "" = none.
    std::string party = {};
    CopyRole copyRole = CopyRole::Row;
};

#endif //NF_TX_CORE_TRANSACTIONSTRUCT_H
