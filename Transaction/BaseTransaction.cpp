
#include <cmath>
#include <cctype>
#include <algorithm>
#include "BaseTransaction.h"
#include "../FileLog.h"
#include "../RowSource.h"
#include "../Util/Util.h"

// Monotonic per process; the v3 state blob restores it via the guarded
// setter, so a relaunched core never re-issues an id of a saved transaction.
int txIdCounter;

BaseTransaction::BaseTransaction() = default;

BaseTransaction::~BaseTransaction() = default;

void BaseTransaction::parseCDC(const std::string &txString) {
    source = RowSourceTag::kCdc;
    auto tx = splitCsvLine(txString, ',');

    // Guard the unbounded column accesses below (operator[] does not check).
    if (tx.size() < 10) {
        throw std::invalid_argument(
                "CDC line needs at least 10 columns, got " + std::to_string(tx.size()));
    }
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTm(tx[0]);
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
    if (transactionType == viban_purchase) {
        toCurrencyType = tx[4];
        toAmount = std::stold(tx[5]);
    }
    if (transactionTypeString == "crypto_exchange" && !tx[4].empty() && !tx[5].empty()) {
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

//! Curve amounts use the comma as thousands separator ("1,234.56").
static long double parseCurveAmount(const std::string &s) {
    return std::stold(removeAllOccurrences(s, ','));
}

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

    return txData;
}

bool BaseTransaction::CurveColumns::fromHeader(const std::string &header, CurveColumns &out) {
    const auto names = splitCsvLine(header, ',');
    CurveColumns c;
    c.date = c.time = c.merchant = c.fundAmount = c.fundCurrency = -1;
    c.foreignAmount = c.foreignCurrency = c.cardName = c.cardLast4 = -1;
    c.type = c.category = c.notes = -1;
    auto starts = [](const std::string &s, const char *p) { return s.rfind(p, 0) == 0; };
    // Two columns for one role ("Date ..." twice) would stamp every row from
    // whichever comes last: such a header is not read.
    bool ambiguous = false;
    auto assign = [&ambiguous](int &slot, int idx) {
        if (slot >= 0) ambiguous = true;
        slot = idx;
    };
    for (size_t i = 0; i < names.size(); ++i) {
        const std::string &n = names[i];
        const int idx = static_cast<int>(i);
        if (starts(n, "Date")) assign(c.date, idx);
        else if (starts(n, "Time")) assign(c.time, idx);
        else if (n == "Merchant") assign(c.merchant, idx);
        else if (starts(n, "Txn Amount (Funding Card)")) assign(c.fundAmount, idx);
        else if (starts(n, "Txn Currency (Funding Card)")) assign(c.fundCurrency, idx);
        else if (starts(n, "Txn Amount (Foreign Spend)")) assign(c.foreignAmount, idx);
        else if (starts(n, "Txn Currency (Foreign Spend)")) assign(c.foreignCurrency, idx);
        else if (n == "Card Name") assign(c.cardName, idx);
        else if (starts(n, "Card Last 4")) assign(c.cardLast4, idx);
        else if (n == "Type") assign(c.type, idx);
        else if (n == "Category") assign(c.category, idx);
        else if (n == "Notes") assign(c.notes, idx);
    }
    if (ambiguous) {
        FileLog::w("BaseTransaction", "Curve header names one column role twice; not read as Curve");
        return false;
    }
    if (c.date < 0 || c.merchant < 0 || c.fundAmount < 0 || c.fundCurrency < 0 || c.type < 0) return false;
    c.count = names.size();
    out = c;
    return true;
}

void BaseTransaction::parseCurve(const std::string &txString, const CurveColumns &cols) {
    source = RowSourceTag::kCurve;
    auto tx = splitCsvLine(txString, ',');

    // splitCsvLine drops TRAILING empty fields, so a line ending in empty
    // columns (...,Groceries,,) splits short; its trailing commas pad them
    // back. A line short by more than its trailing commas is a broken row
    // (skipped by the caller).
    size_t trailingCommas = 0;
    while (trailingCommas < txString.size() && txString[txString.size() - 1 - trailingCommas] == ',') {
        ++trailingCommas;
    }
    if (tx.size() < cols.count && tx.size() + trailingCommas >= cols.count) {
        tx.resize(cols.count);
    }

    if (tx.size() != cols.count) {
        throw std::invalid_argument(
                "Curve line needs exactly " + std::to_string(cols.count) + " columns, got " +
                std::to_string(tx.size()));
    }
    auto field = [&](int i) { return i >= 0 ? tx[static_cast<size_t>(i)] : std::string(); };

    transactionId = nextTransactionId();
    std::string when = field(cols.date);
    const std::string time = field(cols.time);
    if (!time.empty() && when.find(' ') == std::string::npos) {
        when += " " + time + (time.size() == 5 ? ":00" : "");   // HH:MM -> HH:MM:SS
    }
    transactionDate = TimestampConverter::stringToTmCurve(when);
    description = field(cols.merchant);
    transactionTypeString = description;   // merchant-based wallet routing
    currencyType = field(cols.fundCurrency);
    amount = parseCurveAmount(field(cols.fundAmount));
    // Empty OR whitespace-only foreign spend means funding-only: the
    // funding amount is the native amount.
    const std::string foreign = field(cols.foreignAmount);
    nativeAmount = foreign.find_first_not_of(" \t") == std::string::npos ? amount
                                                                         : parseCurveAmount(foreign);
    toCurrencyType = field(cols.foreignCurrency);
    transactionHash = field(cols.cardName) + field(cols.cardLast4);
    transactionType = STRING;

    // Declined and refunded payments stay in the lists but apply no wallet
    // totals. Case-insensitive, and in German too ("Abgelehnte Zahlung",
    // "Erstattet"): the export names the status in the account's language.
    std::string type = field(cols.type);
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    excludedFromTotals = type.rfind("declined", 0) == 0 || type.rfind("refunded", 0) == 0 ||
                         type.rfind("abgelehnt", 0) == 0 || type.rfind("erstattet", 0) == 0 ||
                         type.find("ckerstattet") != std::string::npos;

    // Category + Notes are concatenated unconditionally (a trailing ": "
    // stays when Notes is empty).
    notes = field(cols.category) + ": " + field(cols.notes);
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
    transactionDate = TimestampConverter::stringToTm(tx[0]);
    description = tx[1];
    currencyType = tx[2];
    amount = std::stold(tx[3]);
    nativeAmount = std::stold(tx[7]);
    transactionTypeString = tx[1];
    transactionType = STRING;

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
}

void BaseTransaction::parseKraken(const std::string &txString) {
    source = RowSourceTag::kKraken;
    //"txid","ordertxid","pair","time","type","ordertype","price","cost","fee","vol","margin","misc","ledgers"
    //"T67CDX-SB6EI-XIRITS","O3VT22-PENXL-5BRYNG","XXBTZEUR","2023-06-19 13:34:05.4856","buy","limit",24300.00000,49.99992,0.13000,0.00205761,0.00000,"initiated","LUBMNQ-ZAVX6-IGKZMJ,LWLY4J-OZSCV-P4RHND"
    // Quote-aware split: the ledgers field contains commas.
    auto tx = splitCsvLine(txString, ',');

    // Guard the unbounded column accesses below (operator[] does not check).
    // Columns up to vol are required; the split drops empty trailing
    // fields, so a row with an empty misc and ledgers ends at margin.
    if (tx.size() < 10) {
        throw std::invalid_argument(
                "Kraken line needs at least 10 columns, got " + std::to_string(tx.size()));
    }
    const long double cost = std::stold(tx[7]);
    const long double fee = std::stold(tx[8]);
    const long double vol = std::stold(tx[9]);
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTm(tx[3]);
    description = tx[2] + "   " + (tx.size() > 11 ? tx[11] : std::string());
    transactionTypeString = tx[4];
    feeAmount = fee;
    const bool buy = tx[4] == "buy";
    // The base coin moves either way; cost and fee are in the quote.
    const auto [base, quote] = splitKrakenPair(tx[2]);
    if (!quote.empty() && !isFiatCurrency(quote)) {
        // A crypto quote ("XETHXXBT", "SOLUSDT") is a swap: one coin in, the
        // other out, no cash side. The fee is paid in the quote, on top of
        // the cost of a buy and out of the proceeds of a sale.
        transactionTypeString = "Swap";
        transactionType = STRING;
        if (buy) {
            currencyType = base;
            amount = vol;
            toCurrencyType = quote;
            toAmount = cost + fee;
        } else {
            currencyType = quote;
            amount = cost - fee;
            toCurrencyType = base;
            toAmount = vol;
        }
        return;
    }
    currencyType = base;
    // A non-EUR fiat cost is converted to EUR by the parser (the native
    // currency rides in notes, as on a CDC row).
    if (quote != "EUR" && !quote.empty()) notes = quote;
    // The fee is part of what a buy cost and comes out of what a sale
    // returns (the rule every source follows).
    nativeAmount = buy ? cost + fee : cost - fee;
    if (buy) {
        amount = vol;
        transactionType = crypto_purchase;
    } else {
        // A sale: the coin leaves, the proceeds arrive in cash (as a CDC sale).
        amount = -vol;
        transactionType = crypto_viban_exchange;
        toCurrencyType = quote;
        toAmount = cost - fee;
    }
}

bool BaseTransaction::KrakenLedgerColumns::fromHeader(const std::string &header, KrakenLedgerColumns &out) {
    const auto f = splitCsvLine(header, ',');
    auto at = [&](const char *name) {
        for (size_t i = 0; i < f.size(); ++i)
            if (f[i] == name) return static_cast<int>(i);
        return -1;
    };
    KrakenLedgerColumns c;
    c.txid = at("txid");
    c.time = at("time");
    c.type = at("type");
    c.subtype = at("subtype");
    c.asset = at("asset");
    c.amount = at("amount");
    c.fee = at("fee");
    if (c.txid < 0 || c.time < 0 || c.type < 0 || c.asset < 0 || c.amount < 0 || at("refid") < 0) return false;
    out = c;
    return true;
}

bool BaseTransaction::parseKrakenLedger(const std::string &txString, const KrakenLedgerColumns &c) {
    source = RowSourceTag::kKraken;
    auto tx = splitCsvLine(txString, ',');
    const int need = std::max({c.txid, c.time, c.type, c.subtype, c.asset, c.amount, c.fee});
    if (static_cast<int>(tx.size()) <= need) {
        throw std::invalid_argument(
                "Kraken ledger line needs " + std::to_string(need + 1) + " columns, got " + std::to_string(tx.size()));
    }
    auto col = [&](int i) { return i < 0 ? std::string() : tx[static_cast<size_t>(i)]; };
    const std::string type = col(c.type);
    const std::string asset = getKrakenCurrencyType(col(c.asset));
    const long double value = std::stold(col(c.amount));
    const long double fee = col(c.fee).empty() ? 0.0L : std::stold(col(c.fee));
    // Trades are booked from the trades history; spot <-> staking moves,
    // margin and adjustments move nothing the app tracks. Fiat deposits and
    // withdrawals stay out too: the trades path books no cash side for buys,
    // so deposited money would count twice (as cash and as the coins).
    // An "earn" row is income only as a reward: its allocation, deallocation,
    // autoallocation and migration rows move coins between the Spot and Earn
    // balances (the positive leg would count the moved coins again).
    const std::string subtype = col(c.subtype);
    const bool earnReward = type == "earn" && (subtype.empty() || subtype == "reward");
    const bool reward = (type == "staking" || earnReward || type == "reward" || type == "dividend") && value > 0;
    const bool move = (type == "deposit" || type == "withdrawal") && !isFiatCurrency(asset);
    if (!reward && !move) return false;
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTm(col(c.time));
    transactionHash = "krl:" + col(c.txid);
    description = "Kraken " + type + (subtype.empty() ? "" : " " + subtype);
    transactionTypeString = type;
    currencyType = asset;
    if (reward) {
        transactionType = crypto_earn_interest_paid;
        amount = value - fee;
    } else if (type == "deposit") {
        transactionType = crypto_deposit;
        amount = value - fee;
    } else {
        // The ledger's withdrawal amount is negative; the fee is on top.
        transactionType = crypto_withdrawal;
        amount = value - fee;
    }
    return true;
}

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

//! Check if a currency string represents a fiat currency (EUR, USD, etc.)
bool BaseTransaction::isFiatCurrency(const std::string &currency) {
    static const std::vector<std::string> fiatCurrencies = {
        "EUR", "USD", "GBP", "CHF", "JPY", "CNY", "CAD", "AUD", "NZD"
    };
    for (const auto &fiat: fiatCurrencies) {
        if (currency == fiat) return true;
    }
    return false;
}
