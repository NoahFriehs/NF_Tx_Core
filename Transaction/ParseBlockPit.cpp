// BaseTransaction: the BlockPit CSV rows.

#include "BaseTransaction.h"
#include "../RowSource.h"
#include "../Util/Util.h"

namespace {
// The comment Bitpanda puts on both legs of a token migration.
constexpr const char *kMergerComment = "Merger Crypto";
} // namespace

void BaseTransaction::parseBlockPit(const std::string &txString) {
    source = RowSourceTag::kBlockPit;
    // BlockPit CSV uses semicolons as delimiter with this format:
    // Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;
    // Incoming Asset;Incoming Amount;Fee Asset (optional);Fee Amount (optional);
    // Comment (optional);Trx. ID (optional);Source Type;Source Name
    auto tx = splitCsvLine(txString, ';');

    // Guard the unbounded column accesses below (operator[] does not check).
    if (tx.size() < 7) {
        throw std::invalid_argument(
                "BlockPit line needs at least 7 columns, got " + std::to_string(tx.size()));
    }
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTmBlockPit(tx[0]);
    description = tx[1];   // Integration Name

    // Column 2: Label → determines transaction type
    std::string label = tx[2];

    // Columns 3-4: Outgoing (what leaves the wallet)
    std::string outgoingAsset = tx[3];
    std::string outgoingAmountStr = tx[4];

    // Columns 5-6: Incoming (what arrives in the wallet)
    std::string incomingAsset = tx[5];
    std::string incomingAmountStr = tx[6];

    // Column 7: Fee Asset (optional)
    std::string incomingFeeAsset = tx.size() > 7 ? tx[7] : "";
    // Column 8: Fee Amount (optional)
    std::string incomingFeeAmountStr = tx.size() > 8 ? tx[8] : "";
    // Column 9: Comment (optional)
    std::string comment = tx.size() > 9 ? tx[9] : "";
    // Column 10: Transaction ID (optional)
    transactionHash = tx.size() > 10 ? tx[10] : "";
    // Column 12: Source Name (optional) — stored in notes
    std::string sourceName = tx.size() > 12 ? tx[12] : "";

    // Store metadata in notes
    notes = "Source: " + sourceName;
    if (!comment.empty()) {
        notes += " | Comment: " + comment;
    }

    // Parse fee fields
    if (!incomingFeeAsset.empty()) {
        feeAsset = incomingFeeAsset;
    }
    if (!incomingFeeAmountStr.empty()) {
        feeAmount = std::stold(incomingFeeAmountStr);
    }

    // Fee handling (verified against the real account balances in the 2026
    // export): a fee in the row's OUTGOING asset is charged on top of that
    // amount (Kraken's EUR pair-trade fees sum to 1.4572; 6,200 in -
    // 6,198.53 out - 1.4572 fees = 0.0079 EUR, the actual Kraken balance),
    // while a fee in the INCOMING asset is deducted from what arrives
    // (Binance: 51 EUR deposit, 1 EUR fee, 50 credit nets the account to 0).
    // Fee tokens that are neither side of the row (Kraken's KFEE) are left
    // to the manager, which settles them out of the token's own wallet.
    {
        long double feeValue = 0.0L;
        try {
            feeValue = incomingFeeAmountStr.empty() ? 0.0L : std::stold(incomingFeeAmountStr);
        } catch (const std::exception &) {
        }
        if (!incomingFeeAsset.empty() && feeValue > 0.0L) {
            auto applyFee = [](const std::string &amountStr, long double fee, bool deduct) -> std::string {
                if (amountStr.empty()) return amountStr;
                long double v;
                try {
                    v = std::stold(amountStr);
                } catch (const std::exception &) {
                    return amountStr;
                }
                v = deduct ? v - fee : v + fee;
                if (v < 0.0L) v = 0.0L;
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.15Lf", v);
                return buf;
            };
            if (incomingFeeAsset == outgoingAsset) {
                outgoingAmountStr = applyFee(outgoingAmountStr, feeValue, false);
            } else if (incomingFeeAsset == incomingAsset) {
                incomingAmountStr = applyFee(incomingAmountStr, feeValue, true);
            } else if (isFiatCurrency(incomingFeeAsset)) {
                if (isFiatCurrency(outgoingAsset)) {
                    outgoingAmountStr = applyFee(outgoingAmountStr, feeValue, false);
                } else if (isFiatCurrency(incomingAsset)) {
                    incomingAmountStr = applyFee(incomingAmountStr, feeValue, true);
                }
            }
        }
    }

    // Signed-amount convention (same as the CDC/Kraken parsers): a positive
    // amount increases the owning wallet's balance, a negative amount reduces
    // it. BlockPit reports absolute values, so outgoing quantities are stored
    // negated. Wallets are never mutated here — only amounts are prepared.
    auto toAmountValue = [](const std::string &s) -> long double {
        return s.empty() ? 0.0L : std::stold(s);
    };

    // Determine transaction type based on Label
    if (label == "Interest" || label == "Staking") {
        transactionTypeString = "crypto_earn_interest_paid";
        transactionType = crypto_earn_interest_paid;
        // Only incoming — wallet is the incoming asset
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Airdrop" && (comment == "Stock Split" || transactionHash.rfind("stock-split", 0) == 0)) {
        // Bitpanda exports a stock split as an airdrop: the new shares cost
        // nothing and earn nothing - the old basis spreads over them.
        transactionTypeString = "stock_split";
        transactionType = stock_split;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Airdrop") {
        transactionTypeString = "airdrop";
        transactionType = crypto_airdrop_credited;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Deposit" && comment == kMergerComment) {
        // Bitpanda books a token migration (a merger, a rename, a contract
        // swap) as a withdrawal of the old coin and a deposit of the new one
        // in the same second: the legs of a swap, nothing enters or leaves.
        transactionTypeString = "crypto_wallet_swap_credited";
        transactionType = crypto_wallet_swap_credited;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Withdrawal" && comment == kMergerComment) {
        transactionTypeString = "crypto_wallet_swap_debited";
        transactionType = crypto_wallet_swap_debited;
        currencyType = outgoingAsset;
        amount = -toAmountValue(outgoingAmountStr);
    } else if (label == "Deposit") {
        transactionTypeString = "crypto_deposit";
        transactionType = crypto_deposit;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Non-Taxable In" || label == "Auto-Balancing In") {
        transactionTypeString = "crypto_transfer";
        transactionType = crypto_transfer;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Withdrawal") {
        transactionTypeString = "crypto_withdrawal";
        transactionType = crypto_withdrawal;
        // Only outgoing — wallet is the outgoing asset, amount is negative
        currencyType = outgoingAsset;
        amount = -toAmountValue(outgoingAmountStr);
    } else if (label == "Trade") {
        bool hasOutgoing = !outgoingAsset.empty() && !outgoingAmountStr.empty();
        bool hasIncoming = !incomingAsset.empty() && !incomingAmountStr.empty();

        if (hasOutgoing && hasIncoming) {
            if (isFiatCurrency(outgoingAsset)) {
                // Classic purchase: currencyType = incoming crypto, amount = +qty.
                // nativeAmount = fiat cost, so the crypto wallet's moneySpent is
                // tracked exactly like in the CDC parser.
                currencyType = incomingAsset;
                amount = toAmountValue(incomingAmountStr);
                toCurrencyType = outgoingAsset;
                toAmount = toAmountValue(outgoingAmountStr);
                nativeAmount = toAmount;
                transactionTypeString = "crypto_purchase";
                transactionType = crypto_purchase;
                // A non-EUR cost is converted to EUR by the parser: the
                // code leads the notes (the cash side stays in its fiat).
                if (outgoingAsset != "EUR") notes = outgoingAsset + " | " + notes;
            } else if (isFiatCurrency(incomingAsset)) {
                // Sale: the opposite of the purchase above. The crypto wallet is
                // debited (negative amount) and the fiat proceeds land in the
                // outside fiat wallet — mirroring the CDC/Kraken convention of
                // recording a sale as a negative crypto_purchase. A negative
                // nativeAmount reduces the crypto wallet's moneySpent.
                currencyType = outgoingAsset;
                amount = -toAmountValue(outgoingAmountStr);
                toCurrencyType = incomingAsset;
                toAmount = toAmountValue(incomingAmountStr);
                nativeAmount = -toAmount;
                transactionTypeString = "crypto_purchase";
                transactionType = crypto_purchase;
                if (incomingAsset != "EUR") notes = incomingAsset + " | " + notes;
            } else {
                // Crypto-to-crypto swap: +incoming here, -outgoing is applied by
                // the manager to the outgoing asset's wallet.
                currencyType = incomingAsset;
                amount = toAmountValue(incomingAmountStr);
                toCurrencyType = outgoingAsset;
                toAmount = toAmountValue(outgoingAmountStr);
                transactionTypeString = "Swap";
                transactionType = STRING;
            }
        } else if (hasIncoming) {
            // Degenerate Trade (incoming only) — plain credit
            currencyType = incomingAsset;
            amount = toAmountValue(incomingAmountStr);
            transactionTypeString = "Transfer In";
            transactionType = STRING;
        } else if (hasOutgoing) {
            // Degenerate Trade (outgoing only) — plain debit
            currencyType = outgoingAsset;
            amount = -toAmountValue(outgoingAmountStr);
            transactionTypeString = "Transfer Out";
            transactionType = STRING;
        }
    } else if (label == "Bounty" || label == "Cashback") {
        transactionTypeString = "bounty";
        transactionType = crypto_bounty_credited;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Gift Received") {
        transactionTypeString = "gift received";
        transactionType = crypto_gift_received;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    } else if (label == "Fee" || label == "Lost" || label == "Non-Taxable Out" || label == "Auto-Balancing Out") {
        // Outgoing-only labels — the owning wallet's balance is reduced
        if (label == "Non-Taxable Out" || label == "Auto-Balancing Out") {
            transactionTypeString = "crypto_transfer";
            transactionType = crypto_transfer;
        } else {
            transactionTypeString = label;
            transactionType = STRING;
        }
        currencyType = outgoingAsset;
        amount = -toAmountValue(outgoingAmountStr);
    } else {
        // Unknown label — fall back to STRING and route the amount by direction
        transactionTypeString = label;
        transactionType = STRING;
        if (!outgoingAsset.empty()) {
            currencyType = outgoingAsset;
            amount = -toAmountValue(outgoingAmountStr);
        } else if (!incomingAsset.empty()) {
            currencyType = incomingAsset;
            amount = toAmountValue(incomingAmountStr);
        }
    }

    // Handle edge cases where currencyType ended up empty
    if (currencyType.empty() && !incomingAsset.empty()) {
        currencyType = incomingAsset;
    }
}
