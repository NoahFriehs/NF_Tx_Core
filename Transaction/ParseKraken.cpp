// BaseTransaction: the Kraken trades and ledger CSV rows.

#include <algorithm>
#include "BaseTransaction.h"
#include "../RowSource.h"
#include "../Util/Util.h"

void BaseTransaction::parseKraken(const std::string &txString) {
    parseKraken(txString, KrakenTradeColumns());
}

void BaseTransaction::parseKraken(const std::string &txString, const KrakenTradeColumns &c) {
    source = RowSourceTag::kKraken;
    //"txid","ordertxid","pair","time","type","ordertype","price","cost","fee","vol","margin","misc","ledgers"
    //"T67CDX-SB6EI-XIRITS","O3VT22-PENXL-5BRYNG","XXBTZEUR","2023-06-19 13:34:05.4856","buy","limit",24300.00000,49.99992,0.13000,0.00205761,0.00000,"initiated","LUBMNQ-ZAVX6-IGKZMJ,LWLY4J-OZSCV-P4RHND"
    // Quote-aware split: the ledgers field contains commas.
    auto tx = splitCsvLine(txString, ',');

    // Guard the unbounded column accesses below (operator[] does not check).
    // Columns up to vol are required; the split drops empty trailing
    // fields, so a row with an empty misc and ledgers ends at margin.
    const int need = std::max({c.pair, c.time, c.type, c.cost, c.fee, c.vol});
    if (static_cast<int>(tx.size()) <= need) {
        throw std::invalid_argument(
                "Kraken line needs at least " + std::to_string(need + 1) + " columns, got " + std::to_string(tx.size()));
    }
    auto col = [&](int i) {
        return i < 0 || i >= static_cast<int>(tx.size()) ? std::string() : tx[static_cast<size_t>(i)];
    };
    const std::string margin = col(c.margin), type = col(c.type), pair = col(c.pair);
    const long double cost = std::stold(col(c.cost));
    const long double fee = std::stold(col(c.fee));
    const long double vol = std::stold(col(c.vol));
    // A margin trade opens or closes a loaned position: no coin is bought.
    if (!margin.empty() && std::stold(margin) > 0.0L)
        throw std::invalid_argument("Kraken margin trade: not booked");
    transactionId = nextTransactionId();
    transactionDate = TimestampConverter::stringToTmOrThrow(col(c.time));
    description = pair + "   " + col(c.misc);
    transactionTypeString = type;
    feeAmount = fee;
    const bool buy = type == "buy";
    // The base coin moves either way; cost and fee are in the quote.
    const auto [base, quote] = splitKrakenPair(pair);
    if (isFiatCurrency(base) && !quote.empty() && !isFiatCurrency(quote)) {
        // "EURUSDT": selling the fiat buys the coin, buying it sells the coin.
        // The same trade as USDTEUR seen from the other side; the fee is in the coin.
        if (base != "EUR") notes = base;
        nativeAmount = vol;
        feeAmount = cost > 0.0L ? fee * vol / cost : 0.0L;
        if (buy) {
            transactionTypeString = "sell";
            transactionType = crypto_viban_exchange;
            currencyType = quote;
            amount = -(cost + fee);
            toCurrencyType = base;
            toAmount = vol;
            notes = withNotesFee(base, static_cast<double>(feeAmount));
        } else {
            transactionTypeString = "buy";
            transactionType = crypto_purchase;
            currencyType = quote;
            amount = cost - fee;
        }
        return;
    }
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
    // returns (the rule every source follows); the tax reads it off the tag.
    if (!buy) notes = withNotesFee(notes.empty() ? "EUR" : notes, static_cast<double>(fee));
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

namespace {

int columnOf(const std::vector<std::string> &header, const char *name) {
    for (size_t i = 0; i < header.size(); ++i)
        if (header[i] == name) return static_cast<int>(i);
    return -1;
}

} // namespace

bool BaseTransaction::KrakenTradeColumns::fromHeader(const std::string &header, KrakenTradeColumns &out) {
    const auto f = splitCsvLine(header, ',');
    KrakenTradeColumns c;
    c.pair = columnOf(f, "pair");
    c.time = columnOf(f, "time");
    c.type = columnOf(f, "type");
    c.cost = columnOf(f, "cost");
    c.fee = columnOf(f, "fee");
    c.vol = columnOf(f, "vol");
    c.margin = columnOf(f, "margin");
    c.misc = columnOf(f, "misc");
    // Without "margin" a trade cannot be told from a loaned position.
    if (std::min({c.pair, c.time, c.type, c.cost, c.fee, c.vol, c.margin}) < 0 || columnOf(f, "ordertxid") < 0) return false;
    out = c;
    return true;
}

bool BaseTransaction::KrakenLedgerColumns::fromHeader(const std::string &header, KrakenLedgerColumns &out) {
    const auto f = splitCsvLine(header, ',');
    auto at = [&](const char *name) { return columnOf(f, name); };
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
    transactionDate = TimestampConverter::stringToTmOrThrow(col(c.time));
    transactionHash = "krl:" + col(c.txid);
    description = "Kraken " + type + (subtype.empty() ? "" : " " + subtype);
    transactionTypeString = type;
    currencyType = asset;
    // Kraken's opt-in (".M") and yield (".B") balances are lent out, not staked.
    const std::string held = col(c.asset);
    if (reward && held.size() > 2 && (held.ends_with(".M") || held.ends_with(".B")))
        transactionTypeString = kKrakenLendingType;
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
