// BaseTransaction: the BlockPit CSV rows.

#include "BaseTransaction.h"
#include "../RowSource.h"
#include "../Util/Util.h"

namespace {
// The comment Bitpanda puts on both legs of a token migration.
constexpr const char *kMergerComment = "Merger Crypto";

// Folds a fee into the side it was paid on, as text amounts. Fee handling (verified against the real account balances in the 2026
// export): a fee in the row's OUTGOING asset is charged on top of that
// amount (Kraken's EUR pair-trade fees sum to 1.4572; 6,200 in -
// 6,198.53 out - 1.4572 fees = 0.0079 EUR, the actual Kraken balance),
// while a fee in the INCOMING asset is deducted from what arrives
// (Binance: 51 EUR deposit, 1 EUR fee, 50 credit nets the account to 0).
// Fees in neither side of the row (Kraken's KFEE, a third currency) are left
// to the manager, which settles them out of the token's own wallet.
void applyFee(const std::string &feeAsset, const std::string &feeAmountStr, const std::string &outgoingAsset,
              std::string &outgoingAmountStr, const std::string &incomingAsset, std::string &incomingAmountStr) {
    long double feeValue = 0.0L;
    try {
        feeValue = feeAmountStr.empty() ? 0.0L : std::stold(feeAmountStr);
    } catch (const std::exception &) {
    }
    if (feeAsset.empty() || !(feeValue > 0.0L)) return;   // a NaN fee is no fee
    auto shift = [](const std::string &amountStr, long double fee, bool deduct) -> std::string {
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
    if (feeAsset == outgoingAsset) {
        outgoingAmountStr = shift(outgoingAmountStr, feeValue, false);
    } else if (feeAsset == incomingAsset) {
        incomingAmountStr = shift(incomingAmountStr, feeValue, true);
    }
}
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
    // Set by the parser where it joined two rows (mergeSameSecondTrades).
    if (tx.size() > 13) notes = withNotesPaidFrom(notes, tx[13]);

    // Parse fee fields
    if (!incomingFeeAsset.empty()) {
        feeAsset = incomingFeeAsset;
    }
    if (!incomingFeeAmountStr.empty()) {
        feeAmount = std::stold(incomingFeeAmountStr);
    }

    applyFee(incomingFeeAsset, incomingFeeAmountStr, outgoingAsset, outgoingAmountStr, incomingAsset,
             incomingAmountStr);

    // Signed-amount convention (same as the CDC/Kraken parsers): a positive
    // amount increases the owning wallet's balance, a negative amount reduces
    // it. BlockPit reports absolute values, so outgoing quantities are stored
    // negated. Wallets are never mutated here — only amounts are prepared.
    auto toAmountValue = [](const std::string &s) -> long double {
        return s.empty() ? 0.0L : std::stold(s);
    };

    // One-sided rows: a credit books the incoming side, a debit the outgoing one.
    auto credit = [&](const std::string &typeString, TransactionType type) {
        transactionTypeString = typeString;
        transactionType = type;
        currencyType = incomingAsset;
        amount = toAmountValue(incomingAmountStr);
    };
    auto debit = [&](const std::string &typeString, TransactionType type) {
        transactionTypeString = typeString;
        transactionType = type;
        currencyType = outgoingAsset;
        amount = -toAmountValue(outgoingAmountStr);
    };

    // The coin or money given and the one received.
    const auto trade = [&] {
        bool hasOutgoing = !outgoingAsset.empty() && !outgoingAmountStr.empty();
        bool hasIncoming = !incomingAsset.empty() && !incomingAmountStr.empty();

        if (hasOutgoing && hasIncoming) {
            if (isFiatCurrency(outgoingAsset)) {
                // Classic purchase: currencyType = incoming crypto, amount = +qty.
                // nativeAmount = fiat cost, so the crypto wallet's moneySpent is
                // tracked exactly like in the CDC parser.
                credit("crypto_purchase", crypto_purchase);
                toCurrencyType = outgoingAsset;
                toAmount = toAmountValue(outgoingAmountStr);
                nativeAmount = toAmount;
                // A non-EUR cost is converted to EUR by the parser: the
                // code leads the notes (the cash side stays in its fiat).
                if (outgoingAsset != "EUR") notes = outgoingAsset + " | " + notes;
            } else if (isFiatCurrency(incomingAsset)) {
                // Sale: the opposite of the purchase above. The crypto wallet is
                // debited (negative amount) and the fiat proceeds land in the
                // outside fiat wallet — mirroring the CDC/Kraken convention of
                // recording a sale as a negative crypto_purchase. A negative
                // nativeAmount reduces the crypto wallet's moneySpent.
                debit("crypto_purchase", crypto_purchase);
                toCurrencyType = incomingAsset;
                toAmount = toAmountValue(incomingAmountStr);
                nativeAmount = -toAmount;
                if (incomingAsset != "EUR") notes = incomingAsset + " | " + notes;
                // The fee, in the proceeds' currency: paid from them, or in
                // the coin sold (its share of the coins that left).
                const long double coins = -amount;
                if (feeAsset == incomingAsset) {
                    notes = withNotesFee(notes, static_cast<double>(feeAmount));
                } else if (feeAsset == outgoingAsset && feeAmount > 0.0L && coins > feeAmount) {
                    notes = withNotesFee(notes, static_cast<double>(toAmount * feeAmount / (coins - feeAmount)));
                }
            } else {
                // Crypto-to-crypto swap: +incoming here, -outgoing is applied by
                // the manager to the outgoing asset's wallet.
                credit("Swap", STRING);
                toCurrencyType = outgoingAsset;
                toAmount = toAmountValue(outgoingAmountStr);
            }
        } else if (hasIncoming) {
            credit("Transfer In", STRING);   // degenerate Trade: a plain credit
        } else if (hasOutgoing) {
            debit("Transfer Out", STRING);   // degenerate Trade: a plain debit
        } else {
            throw std::invalid_argument("BlockPit trade without an asset on either side");
        }
    };

    // Determine transaction type based on Label
    if (label == "Interest") {
        credit("crypto_earn_interest_paid", crypto_earn_interest_paid);
    } else if (label == "Staking") {
        // Kept apart from lending interest: staking is no current income
        // (cost 0), interest is taxed when received.
        credit("Staking", crypto_earn_interest_paid);
    } else if (label == "Airdrop" && (comment == "Stock Split" || transactionHash.rfind("stock-split", 0) == 0)) {
        // Bitpanda exports a stock split as an airdrop: the new shares cost
        // nothing and earn nothing - the old basis spreads over them.
        credit("stock_split", stock_split);
    } else if (label == "Airdrop") {
        credit("airdrop", crypto_airdrop_credited);
    } else if (label == "Deposit" && comment == kMergerComment) {
        // Bitpanda books a token migration (a merger, a rename, a contract
        // swap) as a withdrawal of the old coin and a deposit of the new one
        // in the same second: the legs of a swap, nothing enters or leaves.
        credit("crypto_wallet_swap_credited", crypto_wallet_swap_credited);
    } else if (label == "Withdrawal" && comment == kMergerComment) {
        debit("crypto_wallet_swap_debited", crypto_wallet_swap_debited);
    } else if (label == "Deposit") {
        credit("crypto_deposit", crypto_deposit);
    } else if (label == "Non-Taxable In" || label == "Auto-Balancing In") {
        credit("crypto_transfer", crypto_transfer);
    } else if (label == "Withdrawal") {
        debit("crypto_withdrawal", crypto_withdrawal);
    } else if (label == "Trade") {
        trade();
    } else if (label == "Bounty" || label == "Cashback") {
        credit("bounty", crypto_bounty_credited);
    } else if (label == "Gift Received") {
        credit("gift received", crypto_gift_received);
    } else if (label == "Non-Taxable Out" || label == "Auto-Balancing Out") {
        debit("crypto_transfer", crypto_transfer);
    } else if (label == "Fee" || label == "Lost") {
        debit(label, STRING);
    } else if (!outgoingAsset.empty() && !outgoingAmountStr.empty() && !incomingAsset.empty() && !incomingAmountStr.empty()) {
        trade();   // a label not known here ("Bridge") that names both sides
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

    if (feeAmount > 0.0L && !isFiatCurrency(feeAsset) && (feeAsset == outgoingAsset || feeAsset == incomingAsset))
        notes = withNotesOwnFee(notes, feeAsset, feeAmount);

    // Handle edge cases where currencyType ended up empty
    if (currencyType.empty() && !incomingAsset.empty()) {
        currencyType = incomingAsset;
    }
}
