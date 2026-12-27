
#include "BaseTransaction.h"
#include "../FileLog.h"

#include <algorithm>
#include <array>

namespace {
// Monotonic per process; the v3 state blob restores it via the guarded
// setter, so a relaunched core never re-issues an id of a saved transaction.
int txIdCounter;
} // namespace

BaseTransaction::BaseTransaction() = default;

BaseTransaction::~BaseTransaction() = default;

bool BaseTransaction::isExcludedFromTotals() const {
    return excludedFromTotals;
}

std::string BaseTransaction::getCurrencyType() const {
    return currencyType;
}

long double BaseTransaction::getAmount() const {
    return amount;
}

long double BaseTransaction::getNativeAmount() const {
    return nativeAmount;
}

TransactionType BaseTransaction::getTransactionType() const {
    return transactionType;
}

void BaseTransaction::setAmountBonus(long double bonus) {
    amountBonus = bonus;
}

void BaseTransaction::setAmountToAmountBonus() {
    amountBonus = amount;
}

void BaseTransaction::setAmount(long double amount_) {
    amount = amount_;
}

void BaseTransaction::setNativeAmount(long double nativeAmount_) {
    nativeAmount = nativeAmount_;
}

void BaseTransaction::setCurrencyType(const std::string &currencyType_) {
    currencyType = currencyType_;
}

void BaseTransaction::setToCurrencyType(const std::string &toCurrencyType_) {
    toCurrencyType = toCurrencyType_;
}

void BaseTransaction::setToAmount(long double toAmount_) {
    toAmount = toAmount_;
}

void BaseTransaction::setWalletId(int id) {
    walletId = id;
}

void BaseTransaction::setFromWalletId(int id) {
    fromWalletId = id;
}

int BaseTransaction::getFromWalletId() const {
    return fromWalletId;
}

std::string BaseTransaction::getToCurrencyType() const {
    return toCurrencyType;
}

std::string BaseTransaction::getTransactionTypeString() const {
    return transactionTypeString;
}

int BaseTransaction::getWalletId() const {
    return walletId;
}

long double BaseTransaction::getAmountBonus() const {
    return amountBonus;
}

long double BaseTransaction::getFeeAmount() const {
    return feeAmount;
}

std::string BaseTransaction::getFeeAsset() const {
    return feeAsset;
}

long double BaseTransaction::getToAmount() const {
    return toAmount;
}

TransactionData BaseTransaction::getTransactionData() const {
    TransactionData txData;
    txData.transactionId = transactionId;
    txData.walletId = walletId;
    txData.fromWalletId = fromWalletId;
    txData.description = description;
    txData.transactionDate = transactionDate;
    txData.currencyType = currencyType;
    txData.toCurrencyType = toCurrencyType;
    txData.amount = amount;
    txData.toAmount = toAmount;
    txData.nativeAmount = nativeAmount;
    txData.amountBonus = amountBonus;
    txData.transactionTypeOrdinal = transactionType;
    txData.transactionTypeString = transactionTypeString;
    txData.transactionHash = transactionHash;
    txData.isOutsideTransaction = isOutsideTransaction;
    txData.excludedFromTotals = excludedFromTotals;
    txData.notes = notes;
    txData.source = source;
    txData.party = party;
    txData.copyRole = copyRole;

    return txData;
}

TransactionStruct BaseTransaction::getTransactionStruct() {
    TransactionStruct data;
    data.transactionId = transactionId;
    data.walletId = walletId;
    data.fromWalletId = fromWalletId;
    data.description = description;
    data.transactionDate = transactionDate;
    data.currencyType = currencyType;
    data.toCurrencyType = toCurrencyType;
    data.feeAsset = feeAsset;
    data.amount = amount;
    data.toAmount = toAmount;
    data.nativeAmount = nativeAmount;
    data.amountBonus = amountBonus;
    data.transactionType = transactionType;
    data.transactionTypeString = transactionTypeString;
    data.transactionHash = transactionHash;
    data.isOutsideTransaction = isOutsideTransaction;
    data.excludedFromTotals = excludedFromTotals;
    data.notes = notes;
    data.source = source;
    data.party = party;
    data.copyRole = copyRole;
    return data;
}

void BaseTransaction::fromTransactionStruct(const TransactionStruct &data) {
    transactionId = data.transactionId;
    walletId = data.walletId;
    fromWalletId = data.fromWalletId;
    description = data.description;
    transactionDate = data.transactionDate;
    currencyType = data.currencyType;
    toCurrencyType = data.toCurrencyType;
    feeAsset = data.feeAsset;
    amount = data.amount;
    toAmount = data.toAmount;
    nativeAmount = data.nativeAmount;
    amountBonus = data.amountBonus;
    transactionType = data.transactionType;
    transactionTypeString = data.transactionTypeString;
    transactionHash = data.transactionHash;
    isOutsideTransaction = data.isOutsideTransaction;
    excludedFromTotals = data.excludedFromTotals;
    notes = data.notes;
    source = data.source;
    party = data.party;
    copyRole = data.copyRole;
}

void BaseTransaction::setTxIdCounter(int txIdCounter_) {
    // Forward-only: the counter may only increase so that transaction ids are
    // never reused. Values at or behind the current counter are ignored
    // (stale saved state) instead of throwing.
    if (txIdCounter_ > txIdCounter) {
        txIdCounter = txIdCounter_;
    } else if (txIdCounter_ < txIdCounter) {
        // Equal values are the normal "restore my own state" case - no log.
        FileLog::w("BaseTransaction",
                   "Ignoring txIdCounter " + std::to_string(txIdCounter_) +
                           " (current: " + std::to_string(txIdCounter) + ")");
    }
}

int BaseTransaction::getTxIdCounter() {
    return txIdCounter;
}

void BaseTransaction::resetTxIdCounterForTests() {
    txIdCounter = 0;
}

int BaseTransaction::nextTransactionId() {
    return txIdCounter++;
}

int BaseTransaction::getTransactionId() const {
    return transactionId;
}

void BaseTransaction::setTransactionData(const TransactionStruct &txStruct) {
    transactionId = txStruct.transactionId;
    walletId = txStruct.walletId;
    fromWalletId = txStruct.fromWalletId;
    description = txStruct.description;
    transactionDate = txStruct.transactionDate;
    currencyType = txStruct.currencyType;
    toCurrencyType = txStruct.toCurrencyType;
    feeAsset = txStruct.feeAsset;
    amount = txStruct.amount;
    toAmount = txStruct.toAmount;
    nativeAmount = txStruct.nativeAmount;
    amountBonus = txStruct.amountBonus;
    transactionType = txStruct.transactionType;
    transactionTypeString = txStruct.transactionTypeString;
    transactionHash = txStruct.transactionHash;
    isOutsideTransaction = txStruct.isOutsideTransaction;
    excludedFromTotals = txStruct.excludedFromTotals;
    notes = txStruct.notes;
    source = txStruct.source;
    party = txStruct.party;
    copyRole = txStruct.copyRole;
}

//! Check if a currency string represents a fiat currency (EUR, USD, etc.)
bool BaseTransaction::isFiatCurrency(std::string_view currency) {
    static constexpr std::array<std::string_view, 9> fiatCurrencies = {
        "EUR", "USD", "GBP", "CHF", "JPY", "CNY", "CAD", "AUD", "NZD"
    };
    return std::ranges::find(fiatCurrencies, currency) != fiatCurrencies.end();
}
