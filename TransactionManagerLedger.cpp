// TransactionManager: wallet creation, the per-exchange wallet booking, the
// ledgers and the wallet balances.

#include <unordered_set>
#include <stdexcept>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include "TransactionManager.h"
#include "RowSource.h"
#include "FileLog.h"
#include "Util/Date.h"
#include "ParseBudget.h"
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>
#include <limits>
#include <tuple>
#include "Util/Util.h"

void TransactionManager::createWallets() {
    if (hasTxData) createCDCWallets();
    if (hasCardTxData) createCardWallets();
}

void TransactionManager::createCDCWallets() {
    for (auto &currency: currencies) {
        FileLog::i("TransactionManager", "Creating wallets for " + currency);
        // create wallets
        Wallet wallet(currency);
        Wallet outWallet(currency);
        outWallet.setIsOutWallet(true);
        // add wallet to map
        wallets.insert(std::pair<std::string, Wallet>(currency, wallet));
        outWallets.insert(std::pair<std::string, Wallet>(currency, outWallet));
    }
}

void TransactionManager::createCardWallets() {
    /*for (auto &txType: cardTxTypes) {
        FileLog::i("TransactionManager", "Creating wallets for " + txType);
        // create wallets
        Wallet wallet(txType);
        // add wallet to map
        cardWallets.insert(std::pair<std::string, Wallet>(txType, wallet));
    }*/
    Wallet wallet("EUR -> EUR");
    cardWallets.insert(std::pair<std::string, Wallet>("EUR -> EUR", wallet));
}

void TransactionManager::addTransactionsToWallets() {
    if (ParseBudget::exceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: aborting wallet build");
        // Every row was parsed; the AGGREGATION stopped (the report keeps
        // the count at 0 - a row count would be a lie here).
        ParseBudget::markCut(0);
        return;
    }
    if (hasTxData) {
        if (currentMode == Mode::BlockPit || currentMode == Mode::BitpandaCsv) {
            addBlockPitTransactionsToWallets(0, transactions.size());
        } else {
            addCDCTransactionsToWallets(0, transactions.size());
        }
    }

    if (hasCardTxData) addCardTransactionsToWallets(0, cardTransactions.size());
}

void TransactionManager::addCardTransactionsToWallets(size_t begin, size_t count) {
    // [begin, end): the rows assigned in THIS pass - the full bucket after
    // an init, only the freshly appended rows on the multi-file append (the
    // per-row assignment below is row-local; re-running it over existing rows
    // would credit their ledger deltas a second time).
    const size_t end = std::min(begin + count, cardTransactions.size());
    for (size_t i = begin; i < end; ++i) {
        auto &tx = cardTransactions[i];
        std::string tt = tx.getTransactionTypeString();
        if (tt == "EUR -> EUR") {
            getOrCreateWallet(cardWallets, "EUR -> EUR").addTransaction(tx);
            continue;
        }
        auto *wallet = getNonStrictWallet(tt);
        if (wallet == nullptr) continue;
        wallet->addTransaction(tx);
    }
}

// A disposal row: the coin and its cost leave, whatever sign the source
// gives them (a CDC sale: amount negative, native positive; a Trade
// Republic sale: both negative).
static LedgerDelta sellDelta(const BaseTransaction &tx) {
    return {-std::fabs(tx.getAmount()), -std::fabs(tx.getNativeAmount()), 0.0L};
}

// The cash side of a CDC sale: the EUR proceeds arrive; "spent" keeps the
// native as the cash wallet always booked it.
static LedgerDelta proceedsDelta(const BaseTransaction &tx) {
    return {std::fabs(tx.getNativeAmount()), tx.getNativeAmount(), 0.0L};
}

//! The second and the account a token migration's legs share. BlockPit
//! names no partner leg: two migrations in one second of one account
//! still share a cost slot.
static std::string migrationStamp(const BaseTransaction &tx) {
    const TransactionData data = tx.getTransactionData();
    const std::tm t = data.transactionDate;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%d-%d-%d %d:%d:%d", t.tm_year, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    return std::string(buf) + ";" + data.description;
}

//! A token migration's debit before its credit (one second; the file order
//! is no guarantee).
static void debitLegsFirst(std::vector<size_t> &order, const std::vector<BaseTransaction> &rows) {
    for (size_t k = 1; k < order.size(); ++k) {
        for (size_t j = k; j > 0; --j) {
            const auto &prev = rows[order[j - 1]];
            const auto &cur = rows[order[j]];
            if (cur.getTransactionType() != crypto_wallet_swap_debited ||
                prev.getTransactionType() != crypto_wallet_swap_credited || migrationStamp(prev) != migrationStamp(cur))
                break;
            std::swap(order[j - 1], order[j]);
        }
    }
}

//! What a migration's debit took out of the old coin, waiting for its credit.
struct MigratedShare {
    long double cost = 0.0L;
    long double rewards = 0.0L;   // in old coins
    long double amount = 0.0L;    // the old coins that left
};

//! Books one leg of a token migration: the old coin's cost and reward
//! share move to the new coin on the wallet copies; the row keeps its
//! value. A credit without a debit keeps the cost the export names and is
//! no reward.
static void bookMigrationLeg(Wallet &wallet, const BaseTransaction &tx,
                             std::map<std::string, MigratedShare> &migrated) {
    const std::string stamp = migrationStamp(tx);
    BaseTransaction copy = tx;
    if (tx.getTransactionType() == crypto_wallet_swap_debited) {
        const long double held = wallet.getBalance();
        const long double amount = std::fabs(tx.getAmount());
        const long double share = held > 0.0L ? std::min(1.0L, amount / held) : 0.0L;
        const long double cost = std::max(0.0L, wallet.getMoneySpent()) * share;
        // The rewards of a coin outlive its sales: what moves can hold no
        // more of them than its own amount.
        const long double rewards = std::min(amount, std::max(0.0L, wallet.getBonusBalance()) * share);
        copy.setNativeAmount(-cost);
        copy.setAmountBonus(-rewards);
        auto &moved = migrated[stamp];
        moved.cost += cost;
        moved.rewards += rewards;
        moved.amount += amount;
    } else if (const auto it = migrated.find(stamp); it != migrated.end()) {
        const MigratedShare &moved = it->second;
        copy.setNativeAmount(moved.cost);
        if (moved.amount > 0.0L) copy.setAmountBonus(tx.getAmount() * (moved.rewards / moved.amount));
        migrated.erase(it);
    }
    wallet.addTransaction(copy);
}

std::vector<size_t> TransactionManager::oldestFirst(size_t begin, size_t end) const {
    // The sort keys once: getTransactionData() copies the whole row.
    std::vector<std::pair<std::tuple<int, int, int, int, int, int>, size_t>> keyed;
    keyed.reserve(end - begin);
    for (size_t i = begin; i < end; ++i) {
        const std::tm t = transactions[i].getTransactionData().transactionDate;
        keyed.push_back({{t.tm_year, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec}, i});
    }
    std::stable_sort(keyed.begin(), keyed.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    std::vector<size_t> order;
    order.reserve(keyed.size());
    for (const auto &k: keyed) order.push_back(k.second);
    return order;
}

void TransactionManager::addCDCTransactionsToWallets(size_t begin, size_t count) {
    const size_t end = std::min(begin + count, transactions.size());
    if (begin == 0) krakenCash.clear();
    else rebuildKrakenCash();
    // Oldest first: a Kraken buy draws only the cash its EARLIER sales left,
    // so the file's order (newest first, or a buy listed before the sale
    // that funded it) must not decide what counts as new money.
    std::vector<size_t> order = oldestFirst(begin, end);
    debitLegsFirst(order, transactions);
    std::map<std::string, MigratedShare> migrated;
    for (size_t i: order) {
        auto &tx = transactions[i];
        FileLog::v("TransactionManager", "Adding transaction to wallet: " + tx.getCurrencyType());
        // add transaction to wallet
        auto &walletRef = getOrCreateWallet(wallets, tx.getCurrencyType());
        auto *wallet = &walletRef;
        tx.setWalletId(wallet->getWalletId());
        tx.setFromWalletId(wallet->getWalletId());

        switch (tx.getTransactionType()) {
            case dust_conversion_credited:
            case stock_split:
                wallet->addTransaction(tx);
                break;
            case crypto_purchase:
                wallet->addTransaction(tx);
                if (tx.getTransactionTypeString() == "buy") drawExchangeCash(tx);
                break;
            case supercharger_deposit:
            case crypto_earn_program_created:
            case lockup_lock:
            case supercharger_withdrawal:
            case crypto_earn_program_withdrawn:
            case rewards_platform_deposit_credited:
                break; // do nothing

            case supercharger_reward_to_app_credited:
            case crypto_earn_interest_paid:
            case referral_card_cashback:
            case reimbursement:
            case card_cashback_reverted:
            case admin_wallet_credited:
            case crypto_airdrop_credited:
            case crypto_bounty_credited:
            case crypto_gift_received:
                tx.setAmountToAmountBonus();
                wallet->addTransaction(tx);
                break;
            case crypto_wallet_swap_debited:
            case crypto_wallet_swap_credited:
                bookMigrationLeg(*wallet, tx, migrated);
                break;
            case viban_purchase:
                vibianPurchase(tx);
                break;
            case crypto_withdrawal: {
                // The native books on the OUTSIDE wallet only (the withdraw
                // below): a withdrawal leaves the exchange, and counting its
                // fiat value on the inner wallet as well would double the
                // "money spent" card. The inner row keeps its balance flow
                // and list membership with a zeroed native so the row-based
                // spent series agree with the wallet scalar.
                BaseTransaction innerTx = tx;
                innerTx.setNativeAmount(0.0L);
                wallet->addTransaction(innerTx);
                getOrCreateWallet(outWallets, tx.getCurrencyType()).withdraw(tx);
                break;
            }
            case crypto_deposit:
            case crypto_transfer: {
                // Incoming from the outside wallet: the same outside-only
                // native booking as crypto_withdrawal. A transfer to or from
                // another app user moves the coin the same way (its sign
                // says which direction).
                BaseTransaction innerTx = tx;
                innerTx.setNativeAmount(0.0L);
                wallet->addTransaction(innerTx);
                getOrCreateWallet(outWallets, tx.getCurrencyType()).withdraw(tx);
                break;
            }
            case crypto_viban_exchange: {
                // The export's coin amount is negative, its native positive:
                // the coin leaves, the EUR proceeds (the native, EUR after
                // the import conversion) arrive in the cash wallet. A sale
                // with no EUR rate yet keeps its quote's code in the notes:
                // its proceeds stay in that currency's cash wallet.
                wallet->book(tx, sellDelta(tx));
                const std::string quote = leadingNotesCurrency(tx.getNotes());
                auto &cash = getOrCreateWallet(
                        wallets, BaseTransaction::isFiatCurrency(quote) ? quote : std::string("EUR"));
                tx.setWalletId(cash.getWalletId());
                cash.book(tx, proceedsDelta(tx));
                // The row itself stands under its coin, as a load reads it.
                tx.setWalletId(wallet->getWalletId());
                if (tx.getTransactionTypeString() == "sell")
                    krakenCash[cash.getCurrencyType()] += std::fabs(tx.getNativeAmount());
                break;
            }
            case dust_conversion_debited:
                wallet->book(tx, sellDelta(tx));
                break;
            case STRING:
                // A crypto-to-crypto trade (a Kraken pair quoted in a coin,
                // a CDC crypto_exchange).
                if (!tx.getToCurrencyType().empty() && tx.getToAmount() > 0) {
                    bookSwap(tx);
                    break;
                }
                FileLog::w("TransactionManager",
                           "Unknown transaction type: " + tx.getTransactionTypeString());
                // A Crypto.com kind without a name here still moves its coin,
                // like a transfer - except into or out of a lock.
                if (tx.getSource() == RowSourceTag::kCdc && !isCdcLockKind(tx.getTransactionTypeString())) {
                    BaseTransaction innerTx = tx;
                    innerTx.setNativeAmount(0.0L);
                    wallet->addTransaction(innerTx);
                    getOrCreateWallet(outWallets, tx.getCurrencyType()).withdraw(tx);
                }
                break;
            case NONE:
                FileLog::e("TransactionManager", "Transaction type is NONE");
                throw std::invalid_argument("Transaction type is NONE");
        }

    }
    if (begin > 0 && krakenRowsOlderThan(begin, end)) redrawKrakenCash();
}

namespace {

bool isKrakenSale(const BaseTransaction &tx) {
    return tx.getTransactionType() == crypto_viban_exchange && tx.getTransactionTypeString() == "sell";
}

bool isKrakenBuy(const BaseTransaction &tx) {
    return tx.getTransactionType() == crypto_purchase && tx.getTransactionTypeString() == "buy";
}

} // namespace

bool TransactionManager::krakenRowsOlderThan(size_t begin, size_t end) const {
    long long newestBooked = std::numeric_limits<long long>::min();
    long long oldestNew = std::numeric_limits<long long>::max();
    for (size_t i = 0; i < end; ++i) {
        if (!isKrakenSale(transactions[i]) && !isKrakenBuy(transactions[i])) continue;
        std::tm t = transactions[i].getTransactionData().transactionDate;
        const long long at = DateUtil::utcSeconds(t);
        if (i < begin) newestBooked = std::max(newestBooked, at);
        else oldestNew = std::min(oldestNew, at);
    }
    return oldestNew < newestBooked;
}

void TransactionManager::redrawKrakenCash() {
    // An older file came after a newer one: its buys must not have drawn on
    // later sales, and its sales fund the newer file's buys. Every draw is
    // taken back and made again in date order.
    for (auto &[currency, wallet]: wallets) {
        if (!BaseTransaction::isFiatCurrency(wallet.getCurrencyType())) continue;
        for (auto &row: wallet.getTransactions())
            if (isKrakenBuy(row) && row.getCurrencyType() != wallet.getCurrencyType()) wallet.removeTransaction(row);
    }
    krakenCash.clear();
    for (const size_t i: oldestFirst(0, transactions.size())) {
        const BaseTransaction &tx = transactions[i];
        if (isKrakenBuy(tx)) {
            drawExchangeCash(tx);
        } else if (isKrakenSale(tx)) {
            const std::string quote = leadingNotesCurrency(tx.getNotes());
            krakenCash[BaseTransaction::isFiatCurrency(quote) ? quote : std::string("EUR")] += std::fabs(tx.getNativeAmount());
        }
    }
}

void TransactionManager::drawExchangeCash(const BaseTransaction &tx) {
    // A Kraken trade-history buy is paid from the account's cash, which
    // only its sales fill (the ledger's fiat deposits stay out): the cash
    // there pays first, so reinvested proceeds are not counted twice. The
    // coin keeps its full cost. The quote is EUR, or the code of a cost
    // not converted yet. The cash wallet is shared with other exchanges'
    // proceeds: only what Kraken's own sales left pays.
    const std::string quote = leadingNotesCurrency(tx.getNotes());
    auto &cash = getOrCreateWallet(wallets, BaseTransaction::isFiatCurrency(quote) ? quote : std::string("EUR"));
    long double &left = krakenCash[cash.getCurrencyType()];
    const long double draw = std::min({std::max(cash.getBalance(), 0.0L), left, std::fabs(tx.getNativeAmount())});
    if (draw <= 0.0L) return;
    left -= draw;
    // A stored copy on the cash wallet, like a BlockPit trade's fiat side
    // (the ledger rebuild reads it the same way).
    BaseTransaction cashTx = tx;
    cashTx.setCopyRole(CopyRole::FiatSide);
    cashTx.setAmount(draw);
    cashTx.setNativeAmount(draw);
    cash.withdraw(cashTx);
}

void TransactionManager::rebuildKrakenCash() {
    // The cash wallets hold both halves as stored rows: a Kraken sale's
    // proceeds (type string "sell") and a buy's draw copy ("buy", its
    // amount = the draw). Only Kraken trade rows carry those type strings.
    krakenCash.clear();
    for (const auto &[currency, wallet]: wallets) {
        if (!BaseTransaction::isFiatCurrency(wallet.getCurrencyType())) continue;
        long double left = 0.0L;
        for (const auto &row: wallet.getTransactions()) {
            if (row.getTransactionType() == crypto_viban_exchange && row.getTransactionTypeString() == "sell")
                left += std::fabs(row.getNativeAmount());
            else if (row.getTransactionType() == crypto_purchase && row.getTransactionTypeString() == "buy")
                left -= std::fabs(row.getAmount());
        }
        if (left > 0.0L) krakenCash[wallet.getCurrencyType()] = left;
    }
}

void TransactionManager::upgradeLegacyRows() {
    for (auto &tx: transactions) upgradeLegacyRow(tx, false);
    for (auto &tx: cardTransactions) upgradeLegacyRow(tx, true);
    for (auto &[currency, wallet]: wallets) wallet.upgradeLegacyRows(false);
    for (auto &[currency, wallet]: outWallets) wallet.upgradeLegacyRows(false);
    for (auto &[currency, wallet]: cardWallets) wallet.upgradeLegacyRows(true);
}

void TransactionManager::bookSwap(BaseTransaction &tx) {
    // A credit on the incoming asset's wallet and a matching debit on the
    // outgoing asset's wallet. The swapped coins' share of the outgoing
    // wallet's cost moves with them: the copies carry it as their native
    // amount (the row itself stays as parsed), so a load replays it.
    auto *inWallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
    auto *outWallet = &getOrCreateWallet(wallets, tx.getToCurrencyType());
    tx.setWalletId(inWallet->getWalletId());
    tx.setFromWalletId(outWallet->getWalletId());
    const long double held = outWallet->getBalance();
    const long double share = held > 0.0L ? std::min(1.0L, tx.getToAmount() / held) : 0.0L;
    const long double cost = std::max(0.0L, outWallet->getMoneySpent()) * share;
    BaseTransaction credit = tx;   // stored copy for the incoming wallet
    credit.setNativeAmount(cost);
    inWallet->addTransaction(credit);
    BaseTransaction debit = tx;   // stored copy for the outgoing wallet
    debit.setCopyRole(CopyRole::SwapDebit);
    debit.setCurrencyType(tx.getToCurrencyType());
    debit.setAmount(-tx.getToAmount());
    debit.setToAmount(0);
    debit.setNativeAmount(-cost);
    outWallet->addTransaction(debit);   // sets debit.walletId
}

void TransactionManager::addBlockPitTransactionsToWallets(size_t begin, size_t count) {
    // Amounts are signed (see BaseTransaction::parseBlockPit): positive values
    // credit, negative values debit the wallet that owns the asset.
    const size_t end = std::min(begin + count, transactions.size());
    // Oldest first (BlockPit exports newest first): a swap moves the cost
    // the coins have at that day.
    std::vector<size_t> order = oldestFirst(begin, end);
    debitLegsFirst(order, transactions);
    std::map<std::string, MigratedShare> migrated;
    for (size_t i: order) {
        auto &tx = transactions[i];
        switch (tx.getTransactionType()) {
            case crypto_purchase: {
                // Fiat → crypto purchase (positive amount) or sale (negative
                // amount). The fiat side of the trade is the user's fiat
                // balance on the exchange, so it flows through the SAME
                // wallet map as the other fiat labels (Transfers In/Out,
                // Deposits, Withdrawals): purchases debit it, sales credit
                // it. nativeAmount stays 0 on the fiat row so "Money spent"
                // (summed over the inner wallets) still reflects only the
                // crypto wallets' purchase cost.
                auto *cryptoWallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(cryptoWallet->getWalletId());
                tx.setFromWalletId(cryptoWallet->getWalletId());
                cryptoWallet->addTransaction(tx);
                if (!tx.getToCurrencyType().empty() && tx.getToAmount() > 0) {
                    BaseTransaction fiatTx = tx;
                    fiatTx.setCopyRole(CopyRole::FiatSide);
                    fiatTx.setAmount(tx.getToAmount());
                    fiatTx.setNativeAmount(0.0L);
                    auto &fiatWallet = getOrCreateWallet(wallets, tx.getToCurrencyType());
                    if (tx.getAmount() >= 0) {
                        // Purchase: the fiat balance is spent
                        fiatWallet.withdraw(fiatTx);
                    } else {
                        // Sale: the fiat proceeds land in the balance
                        fiatWallet.addTransaction(fiatTx);
                    }
                }
                break;
            }

            case crypto_withdrawal: {
                // Signed negative amount: debits the asset wallet, credits outside
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                wallet->addTransaction(tx);
                // Fiat rows: the inner fiat wallet IS the "outside" view — no
                // separate bookkeeping wallet (it only double-counted the row
                // in the list).
                if (!BaseTransaction::isFiatCurrency(tx.getCurrencyType())) {
                    getOrCreateWallet(outWallets, tx.getCurrencyType()).withdraw(tx);
                }
                break;
            }

            case crypto_deposit: {
                // Incoming: credits the asset wallet, debits outside
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                wallet->addTransaction(tx);
                if (!BaseTransaction::isFiatCurrency(tx.getCurrencyType())) {
                    getOrCreateWallet(outWallets, tx.getCurrencyType()).withdraw(tx);
                }
                break;
            }

            case crypto_wallet_swap_debited:
            case crypto_wallet_swap_credited: {
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                bookMigrationLeg(*wallet, tx, migrated);
                break;
            }

            case crypto_transfer:
            case stock_split: {
                // Non-Taxable In (credited) / Non-Taxable Out (debited) — the
                // sign in amount already encodes the direction. A split's new
                // shares arrive the same way: balance up, nothing spent; so
                // do the legs of a token migration (no reward, no transfer).
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                wallet->addTransaction(tx);
                break;
            }

            case crypto_earn_interest_paid: {
                // Interest/Staking: a reward, like CDC earn and Kraken staking
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                tx.setAmountToAmountBonus();
                wallet->addTransaction(tx);
                break;
            }

            case crypto_airdrop_credited:
            case crypto_bounty_credited: {
                // Rewarded into the incoming asset as bonus
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                tx.setAmountToAmountBonus();
                wallet->addTransaction(tx);
                break;
            }

            case crypto_gift_received: {
                // A gift is a held position, not a reward: normal balance
                // credit. E.g. Kraken's 10,000 KFEE gift is spent on KFEE
                // fees, so the KFEE wallet has to balance.
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                wallet->addTransaction(tx);
                break;
            }

            case STRING: {
                // Swaps and unknown labels. Every transaction must end up in a
                // wallet, otherwise removeEmptyWallets() leaves it dangling.
                if (!tx.getToCurrencyType().empty() && tx.getToAmount() > 0) {
                    bookSwap(tx);
                } else if (!tx.getCurrencyType().empty()) {
                    auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                    tx.setWalletId(wallet->getWalletId());
                    tx.setFromWalletId(wallet->getWalletId());
                    wallet->addTransaction(tx);
                } else {
                    FileLog::w("TransactionManager",
                               "BlockPit line without usable asset: " + tx.getTransactionTypeString());
                }
                break;
            }

            case NONE:
                FileLog::e("TransactionManager", "Transaction type is NONE");
                throw std::invalid_argument("Transaction type is NONE");

            default:
                FileLog::w("TransactionManager",
                           "Unhandled BlockPit type: " + tx.getTransactionTypeString());
                break;
        }

        // Fees paid in a token that is not a side of the row (Kraken's KFEE
        // fee token) settle from that token's own balance; no fiat side of
        // the row is touched by such a fee.
        if (!tx.getFeeAsset().empty() && tx.getFeeAmount() > 0.0L &&
            tx.getFeeAsset() != tx.getCurrencyType() &&
            tx.getFeeAsset() != tx.getToCurrencyType()) {
            BaseTransaction feeTx = tx;
            feeTx.setCopyRole(CopyRole::Fee);
            feeTx.setCurrencyType(tx.getFeeAsset());
            feeTx.setToAmount(0.0L);
            feeTx.setNativeAmount(0.0L);
            feeTx.setAmount(tx.getFeeAmount());
            auto &feeWallet = getOrCreateWallet(wallets, tx.getFeeAsset());
            feeTx.setWalletId(feeWallet.getWalletId());
            feeWallet.withdraw(feeTx);
        }
    }
}

void TransactionManager::vibianPurchase(BaseTransaction &tx) {
    auto *toWallet = &getOrCreateWallet(wallets, tx.getToCurrencyType());
    auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());

    tx.setWalletId(toWallet->getWalletId());
    tx.setFromWalletId(wallet->getWalletId());
    toWallet->addToTransaction(tx);
    wallet->addTransaction(tx);
}

void TransactionManager::rebuildLedgers() {
    auto add = [](const BaseTransaction &tx) -> LedgerDelta {
        if (tx.isExcludedFromTotals()) return {};
        return {tx.getAmount(), tx.getNativeAmount(), tx.getAmountBonus()};
    };
    auto withdraw = [](const BaseTransaction &tx) -> LedgerDelta {
        return {-tx.getAmount(), -tx.getNativeAmount(), 0.0L};
    };
    auto addTo = [](const BaseTransaction &tx) -> LedgerDelta {
        return {tx.getToAmount(), tx.getNativeAmount(), tx.getAmountBonus()};
    };

    // The inner copies of every row id: a BlockPit trade's fiat side, a
    // swap's debit and a fee settled in a third token are stored copies of
    // ONE row, and the copy in the row's own wallet tells which one a copy is.
    struct Copy {
        std::string walletCurrency;
        long double amount;
    };
    std::unordered_map<int, std::vector<Copy>> innerCopies;
    for (const auto &[currency, wallet]: wallets) {
        for (const auto &tx: wallet.transactionsView()) {
            innerCopies[tx.getTransactionId()].push_back({currency, tx.getAmount()});
        }
    }
    auto copyIn = [&](int id, const std::string &walletCurrency) -> const Copy * {
        auto it = innerCopies.find(id);
        if (it == innerCopies.end()) return nullptr;
        for (const auto &copy: it->second) {
            if (copy.walletCurrency == walletCurrency) return &copy;
        }
        return nullptr;
    };

    auto innerDelta = [&](const BaseTransaction &tx, const std::string &c) -> LedgerDelta {
        const std::string &currency = tx.getCurrencyType();
        // Keeps the type of the row it was paid for.
        if (tx.getCopyRole() == CopyRole::Fee) return withdraw(tx);
        switch (tx.getTransactionType()) {
            case viban_purchase:
                if (currency != c && tx.getToCurrencyType() == c) return addTo(tx);
                return add(tx);
            case crypto_viban_exchange:
                return currency == c ? sellDelta(tx) : proceedsDelta(tx);
            case dust_conversion_debited:
                return sellDelta(tx);
            case crypto_purchase:
                if (currency != c) {
                    // The fiat side of a BlockPit trade: a purchase (crypto
                    // copy credited) spent the fiat, a sale received it.
                    const Copy *crypto = copyIn(tx.getTransactionId(), currency);
                    return crypto == nullptr || crypto->amount >= 0 ? withdraw(tx) : add(tx);
                }
                break;
            default:
                break;
        }
        return add(tx);
    };

    auto rebuild = [](std::map<std::string, Wallet> &target, const char *kind,
                      const std::function<LedgerDelta(const BaseTransaction &,
                                                      const std::string &)> &deltaOf) {
        for (auto &[key, wallet]: target) {
            const auto &txs = wallet.transactionsView();
            if (txs.empty()) continue;   // totals without rows: nothing to replay
            std::vector<LedgerDelta> deltas;
            deltas.reserve(txs.size());
            for (const auto &tx: txs) deltas.push_back(deltaOf(tx, wallet.getCurrencyType()));
            if (!wallet.restoreLedger(std::move(deltas))) {
                FileLog::w("TransactionManager",
                           std::string("Ledger rebuild does not match the saved totals of ") +
                                   kind + " wallet " + key + "; its series stay empty");
            }
        }
    };
    rebuild(wallets, "inner", innerDelta);
    rebuild(outWallets, "outside",
            [&](const BaseTransaction &tx, const std::string &) { return withdraw(tx); });
    rebuild(cardWallets, "card",
            [&](const BaseTransaction &tx, const std::string &) { return add(tx); });
}

namespace {

//! What a wallet held, cost and earned up to a moment.
struct Holding {
    long double balance = 0.0L, spent = 0.0L, rewards = 0.0L;

    void add(const LedgerDelta &d) {
        balance += d.balance;
        spent += d.spent;
        rewards += d.bonus;
    }
};

//! A stored row in the walk. Within one second: what comes in, then the
//! swaps, then a migration's new coin, then what goes out.
struct Step {
    enum Phase { In, Swap, Migrated, Out };
    long long time;
    Phase phase;
    int id;
    size_t wallet, row;

    bool operator<(const Step &o) const {
        return std::tie(time, phase, id, wallet, row) < std::tie(o.time, o.phase, o.id, o.wallet, o.row);
    }
};

} // namespace

void TransactionManager::redrawSwapCosts() {
    std::vector<Wallet *> all;
    for (auto &[currency, wallet]: wallets) all.push_back(&wallet);

    // A swap's credit names the coin it was paid with; its debit shares the id.
    std::unordered_map<int, std::pair<size_t, size_t>> credits;
    bool any = false;
    for (size_t w = 0; w < all.size(); ++w) {
        const auto &rows = all[w]->transactionsView();
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto type = rows[i].getTransactionType();
            any = any || type == crypto_wallet_swap_debited;
            // A coin swapped into itself (Kraken's staked ETH2.S is ETH) has both
            // copies in one wallet: plain rows, their cost cancels out.
            if (type == STRING && rows[i].getToAmount() > 0.0L && !rows[i].getToCurrencyType().empty() &&
                rows[i].getToCurrencyType() != rows[i].getCurrencyType())
                credits[rows[i].getTransactionId()] = {w, i};
        }
    }
    if (credits.empty() && !any) return;

    std::vector<Step> steps;
    std::vector<Holding> held(all.size());
    for (size_t w = 0; w < all.size(); ++w) {
        // A wallet without a ledger: no day of it is known, its swaps keep their cost.
        if (!all[w]->hasLedger()) continue;
        const auto &rows = all[w]->transactionsView();
        for (size_t i = 0; i < rows.size(); ++i) {
            const BaseTransaction &tx = rows[i];
            const auto type = tx.getTransactionType();
            const int id = tx.getTransactionId();
            Step::Phase phase = all[w]->deltaAt(i).balance < 0.0L ? Step::Out : Step::In;
            const auto credit = type == STRING ? credits.find(id) : credits.end();
            if (tx.isExcludedFromTotals()) {
                phase = Step::In;
            } else if (tx.getCopyRole() == CopyRole::Fee) {
                // Keeps the type of the row it was paid for, but is only a fee: it goes out.
            } else if (type == crypto_wallet_swap_debited) {
                phase = Step::Swap;
            } else if (type == crypto_wallet_swap_credited) {
                phase = Step::Migrated;
            } else if (credit != credits.end() && all[credit->second.first]->hasLedger()) {
                // The credit is booked with its debit.
                if (credit->second == std::make_pair(w, i)) continue;
                if (credit->second.first != w && tx.getCopyRole() == CopyRole::SwapDebit) phase = Step::Swap;
            }
            std::tm date = tx.getTransactionDate();
            steps.push_back({DateUtil::utcSeconds(date), phase, id, w, i});
        }
    }
    std::sort(steps.begin(), steps.end());

    const auto setCost = [&](size_t w, size_t row, long double native, long double bonus) {
        const LedgerDelta &old = all[w]->deltaAt(row);
        const auto same = [](long double a, long double b) {
            return std::fabs(a - b) <= 1e-9L * std::max({1.0L, std::fabs(a), std::fabs(b)});
        };
        // Equal but for the save's rounding: untouched, so a load changes nothing.
        if (!same(old.spent, native) || !same(old.bonus, bonus)) all[w]->setRowCost(row, native, bonus);
        held[w].add(all[w]->deltaAt(row));
    };
    std::map<std::string, MigratedShare> migrated;
    for (size_t k = 0; k < steps.size(); ++k) {
        if (steps[k].phase == Step::Swap) {
            // Two swaps of one second, the second paid with what the first
            // brought: the one whose coins are there goes first.
            for (size_t j = k; j < steps.size() && steps[j].time == steps[k].time && steps[j].phase == Step::Swap; ++j) {
                const long double needs = std::fabs(all[steps[j].wallet]->transactionsView()[steps[j].row].getAmount());
                if (held[steps[j].wallet].balance < needs * (1.0L - 1e-9L)) continue;
                std::rotate(steps.begin() + static_cast<long>(k), steps.begin() + static_cast<long>(j),
                            steps.begin() + static_cast<long>(j) + 1);
                break;
            }
        }
        const Step s = steps[k];
        const BaseTransaction &tx = all[s.wallet]->transactionsView()[s.row];
        if (s.phase == Step::Swap) {
            const Holding &from = held[s.wallet];
            const long double amount = std::fabs(tx.getAmount());
            const long double share = from.balance > 0.0L ? std::min(1.0L, amount / from.balance) : 0.0L;
            const long double cost = std::max(0.0L, from.spent) * share;
            if (tx.getTransactionType() == crypto_wallet_swap_debited) {
                const long double rewards = std::min(amount, std::max(0.0L, from.rewards) * share);
                auto &moved = migrated[migrationStamp(tx)];
                moved.cost += cost;
                moved.rewards += rewards;
                moved.amount += amount;
                setCost(s.wallet, s.row, -cost, -rewards);
            } else {
                const auto [wallet, row] = credits.at(s.id);
                setCost(s.wallet, s.row, -cost, tx.getAmountBonus());
                setCost(wallet, row, cost, all[wallet]->deltaAt(row).bonus);
            }
            continue;
        }
        if (s.phase == Step::Migrated) {
            // A credit without a debit keeps the cost the export names.
            if (const auto it = migrated.find(migrationStamp(tx)); it != migrated.end()) {
                const MigratedShare moved = it->second;
                migrated.erase(it);
                setCost(s.wallet, s.row, moved.cost,
                        moved.amount > 0.0L ? tx.getAmount() * (moved.rewards / moved.amount) : tx.getAmountBonus());
                continue;
            }
        }
        held[s.wallet].add(all[s.wallet]->deltaAt(s.row));
    }
}

std::vector<BaseTransaction> TransactionManager::getTaxRows() {
    std::vector<BaseTransaction> rows = transactions;
    // The save keeps no fee fields: the copy booked on the fee coin's wallet tells the fee.
    for (const auto &[currency, wallet]: wallets) {
        if (BaseTransaction::isFiatCurrency(wallet.getCurrencyType())) continue;
        for (const auto &tx: wallet.transactionsView()) {
            if (tx.getCopyRole() != CopyRole::Fee) continue;
            TransactionStruct data = tx.getTransactionData().getTransactionStruct();
            data.transactionType = STRING;
            data.transactionTypeString = "Fee";
            data.copyRole = CopyRole::Row;
            data.toCurrencyType.clear();
            data.amount = -tx.getAmount();
            BaseTransaction fee;
            fee.setTransactionData(data);
            rows.push_back(std::move(fee));
        }
    }
    return rows;
}

namespace {

//! One stored copy as the guess below needs it.
struct CopyShape {
    std::string wallet;
    std::string currency;
    TransactionType type;
    long double amount, toAmount, native;
    int walletId, fromWalletId;
};

//! What [copy] stands for among [copies], all of one row id in the inner wallets.
CopyRole roleOf(const CopyShape &copy, const std::vector<CopyShape> &copies) {
    if (copies.size() < 2) return CopyRole::Row;
    if (copy.type == crypto_purchase && copy.currency != copy.wallet && BaseTransaction::isFiatCurrency(copy.wallet))
        return CopyRole::FiatSide;
    if (copy.toAmount != 0.0L) return CopyRole::Row;
    if (copy.type == STRING && copy.amount < 0.0L &&
        std::any_of(copies.begin(), copies.end(), [](const CopyShape &c) { return c.toAmount > 0.0L; }))
        return CopyRole::SwapDebit;
    // The row a fee was paid for looks alike (a deposit, a reward) but sits in its own from-wallet.
    if (copy.native == 0.0L && copy.amount > 0.0L && copy.walletId != copy.fromWalletId && copy.currency == copy.wallet &&
        std::any_of(copies.begin(), copies.end(), [&](const CopyShape &c) { return c.wallet != copy.wallet; }))
        return CopyRole::Fee;
    return CopyRole::Row;
}

} // namespace

void TransactionManager::guessCopyRoles(std::vector<WalletStruct> &stored) {
    std::unordered_map<int, std::vector<CopyShape>> copies;
    const auto shapeOf = [](const WalletStruct &w, const TransactionStruct &tx) {
        return CopyShape{w.currencyType, tx.currencyType, tx.transactionType, tx.amount, tx.toAmount, tx.nativeAmount,
                         tx.walletId, tx.fromWalletId};
    };
    for (const auto &w: stored)
        if (!w.isOutsideWallet)
            for (const auto &tx: w.transactions) copies[tx.transactionId].push_back(shapeOf(w, tx));
    for (auto &w: stored)
        if (!w.isOutsideWallet)
            for (auto &tx: w.transactions) tx.copyRole = roleOf(shapeOf(w, tx), copies[tx.transactionId]);
}

void TransactionManager::guessCopyRoles() {
    std::unordered_map<int, std::vector<CopyShape>> copies;
    const auto shapeOf = [](const std::string &wallet, const BaseTransaction &tx) {
        return CopyShape{wallet, tx.getCurrencyType(), tx.getTransactionType(), tx.getAmount(), tx.getToAmount(),
                         tx.getNativeAmount(), tx.getWalletId(), tx.getFromWalletId()};
    };
    for (const auto &[currency, wallet]: wallets)
        for (const auto &tx: wallet.transactionsView()) copies[tx.getTransactionId()].push_back(shapeOf(currency, tx));
    for (auto &[currency, wallet]: wallets) {
        const auto &rows = wallet.transactionsView();
        for (size_t i = 0; i < rows.size(); ++i)
            wallet.setRowRole(i, roleOf(shapeOf(currency, rows[i]), copies[rows[i].getTransactionId()]));
    }
}

void TransactionManager::removeEmptyWallets() {
    // A wallet whose own transaction list is empty is only removable when
    // no stored transaction references its id - transactions may carry a
    // walletId of a wallet they were never added to (e.g. special type
    // handling in addCDCTransactionsToWallets), and consumers of the data
    // (the app's wallet lists, the save format) require the referenced
    // wallets to exist.
    // Wallet ids come from one forward-only counter, so they are unique
    // across all three maps and can be collected in a single set.
    std::unordered_set<int> referencedIds;
    for (const auto &tx: transactions) referencedIds.insert(tx.getWalletId());
    for (const auto &tx: cardTransactions) referencedIds.insert(tx.getWalletId());

    // A restore can hold wallets with totals but no rows: those are holdings.
    const auto holdsNothing = [](const Wallet &wallet) {
        return std::fabs(wallet.getBalance()) < 1e-6L && std::fabs(wallet.getMoneySpent()) < 0.005L &&
               std::fabs(wallet.getBonusBalance()) < 1e-6L;
    };
    for (auto *map: {&wallets, &outWallets, &cardWallets}) {
        for (auto it = map->begin(); it != map->end();) {
            const Wallet &wallet = it->second;
            const bool empty = wallet.transactionsView().empty() && !referencedIds.count(wallet.getWalletId()) &&
                               holdsNothing(wallet);
            it = empty ? map->erase(it) : std::next(it);
        }
    }
}

void TransactionManager::removeUnusedTransactions() {
    for (auto &tx: transactions) {
        if (tx.getWalletId() == -1) {
            FileLog::w("TransactionManager",
                       "Unused transaction: " + tx.getTransactionTypeString());
        }
    }

}

void TransactionManager::calculateWalletBalances() {

    //for each wallet add the currency Type to the vector if it is not already in there
    for (auto &wallet: wallets) {
        if (std::find(currencies.begin(), currencies.end(), wallet.second.getCurrencyType()) ==
            currencies.end())
            currencies.push_back(wallet.second.getCurrencyType());
    }

    walletBalanceMap.clear();
    cardWalletBalanceMap.clear();
    walletsBalance.reset();
    cardWalletsBalance.reset();
    checkTransactionManagerState();
    if (hasTxData)
        for (auto &walletRef: wallets) {
            auto walletBalance = std::make_unique<WalletBalance>();
            walletBalance->fillFromWallet(&walletRef.second);
            long double nativeBal = walletBalance->balance *
                    assetValue.getPrice(walletBalance->currencyType);
            walletBalance->nativeBalance = nativeBal;
            walletBalance->nativeBonusBalance =
                    assetValue.getPrice(walletBalance->currencyType) *
                    walletBalance->bonusBalance;
            walletBalanceMap.insert(
                    std::pair<std::string, WalletBalance>(walletRef.first, *walletBalance));
        }
    walletsBalance.fillFromWalletBalanceMap(walletBalanceMap);

    if (hasCardTxData)
        for (auto &[txType, wallet]: cardWallets) {
            auto walletBalance = std::make_unique<WalletBalance>();
            walletBalance->fillFromWallet(&wallet);
            if (walletBalance->nativeBalance == 0 && walletBalance->balance != 0) {
                walletBalance->nativeBalance =
                        assetValue.getPrice(walletBalance->currencyType) * walletBalance->balance;
                walletBalance->nativeBonusBalance =
                        assetValue.getPrice(walletBalance->currencyType) *
                        walletBalance->bonusBalance;
            }
            cardWalletBalanceMap.insert(
                    std::pair<std::string, WalletBalance>(txType, *walletBalance));
        }
    // A bank account's wallet keeps its per-wallet balance but stays out
    // of the card figures: its credits (salary) are no card refunds.
    std::map<std::string, WalletBalance> cardOnly;
    for (const auto &[name, balance]: cardWalletBalanceMap)
        if (!isBankWallet(name)) cardOnly.emplace(name, balance);
    cardWalletsBalance.fillFromWalletBalanceMap(cardOnly);

}
