
#ifndef NF_TX_CORE_TRANSACTIONSTRUCT_H
#define NF_TX_CORE_TRANSACTIONSTRUCT_H

#include "../Enums.h"
#include "../Util/Util.h"
#include <string>
#include <ctime>
#include <cstring>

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
};

#endif //NF_TX_CORE_TRANSACTIONSTRUCT_H
