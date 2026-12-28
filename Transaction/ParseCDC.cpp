// BaseTransaction: the Crypto.com app and card CSV rows.

#include <cmath>
#include "BaseTransaction.h"
#include "../RowSource.h"
#include "../Util/Util.h"

void BaseTransaction::parseCDC(const std::string &txString) {
    source = RowSourceTag::kCdc;
    auto tx = splitCsvLine(txString, ',');

    // Guard the unbounded column accesses below (operator[] does not check).
    if (tx.size() < 10) {
        throw std::invalid_argument(
                "CDC line needs at least 10 columns, got " + std::to_string(tx.size()));
    }
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTmOrThrow(tx[0]);
    description = tx[1];
    currencyType = tx[2];
    amount = std::stold(tx[3]);
    nativeAmount = std::stold(tx[7]);
    transactionTypeString = tx[9];
    transactionType = ttConverter(transactionTypeString);
    // The native amount's currency (the tax overview converts non-EUR
    // natives); CDC crypto rows carry no other notes.
    notes = tx[6];

    if (tx.size() == 11) transactionHash = tx[10];
    const std::string &to = tx[4];
    if (transactionType == STRING && !to.empty() && !tx[5].empty()) {
        // A kind without a name here: its columns say what it is.
        if (isFiatCurrency(currencyType) && !isFiatCurrency(to)) transactionType = viban_purchase;
        else if (!isFiatCurrency(currencyType) && isFiatCurrency(to) && amount < 0) transactionType = crypto_viban_exchange;
    }
    if (transactionType == viban_purchase) {
        toCurrencyType = tx[4];
        toAmount = std::stold(tx[5]);
    }
    if (transactionType == STRING && !to.empty() && !tx[5].empty() && !isFiatCurrency(currencyType) && !isFiatCurrency(to)) {
        // An in-app coin -> coin conversion: the export's Currency/Amount
        // is the coin given (negative), To Currency/To Amount the coin
        // received. Booked as a swap - the row's own coin is the incoming
        // one, the to-side the outgoing one (the Kraken coin-pair layout).
        toCurrencyType = currencyType;
        toAmount = std::fabs(amount);
        currencyType = tx[4];
        amount = std::fabs(std::stold(tx[5]));
        nativeAmount = std::fabs(nativeAmount);
    }

}

void BaseTransaction::parseCard(const std::string &txString) {
    source = RowSourceTag::kCard;
    auto tx = splitCsvLine(txString, ',');

    // Guard the unbounded column accesses below (operator[] does not check).
    if (tx.size() < 8) {
        throw std::invalid_argument(
                "Card line needs at least 8 columns, got " + std::to_string(tx.size()));
    }
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTmOrThrow(tx[0]);
    description = tx[1];
    currencyType = tx[2];
    amount = std::stold(tx[3]);
    nativeAmount = std::stold(tx[7]);
    transactionTypeString = tx[1];
    transactionType = STRING;
    // A card kept in another currency: the code asks for its EUR rate.
    if (tx[6] != "EUR") notes = tx[6];

}
