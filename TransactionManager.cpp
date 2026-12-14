
#include <set>
#include <unordered_set>
#include <stdexcept>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <ctime>
#include <unordered_map>
#include <unordered_set>
#include "TransactionManager.h"
#include "RowSource.h"
#include "FileLog.h"
#include "BinaryUtil.h"
#include "ExportCsv.h"
#include "TradeRepublic.h"
#include "Util/Util.h"
#include <cmath>
#include <regex>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <tuple>

TransactionManager::TransactionManager() = default;

TransactionManager::TransactionManager(std::vector<BaseTransaction> &transactions) {
    std::lock_guard<std::mutex> lock(mutex);
    if (transactions.empty()) throw std::invalid_argument("Transactions is empty");

    this->transactions = transactions;
}

TransactionManager::~TransactionManager() = default;

thread_local long long TransactionManager::t_parseBudgetMs = 0;
thread_local std::chrono::steady_clock::time_point TransactionManager::t_parseDeadline{};
thread_local bool TransactionManager::t_lastParseCutByBudget = false;
thread_local int TransactionManager::t_lastParseUnprocessedRows = 0;

void TransactionManager::setParseBudgetMs(long long ms) {
    t_parseBudgetMs = ms;
    t_parseDeadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(std::max(0LL, ms));
    if (ms != 0) {
        // A positive budget (or the negative "already expired" test hook)
        // starts a fresh parse unit: the result state must describe THIS
        // parse, never a previous one. The release call (0) that ends a
        // parse keeps the flags readable until the caller has consumed
        // them.
        t_lastParseCutByBudget = false;
        t_lastParseUnprocessedRows = 0;
    }
}

bool TransactionManager::parseBudgetExceeded() {
    return t_parseBudgetMs != 0 && std::chrono::steady_clock::now() > t_parseDeadline;
}

void TransactionManager::markLastParseCut(int unprocessedRows) {
    t_lastParseCutByBudget = true;
    t_lastParseUnprocessedRows = unprocessedRows;
}

bool TransactionManager::wasLastParseCutByBudget() {
    return t_lastParseCutByBudget;
}

int TransactionManager::lastParseUnprocessedRows() {
    return t_lastParseUnprocessedRows;
}

void TransactionManager::processTransactions() {
    std::lock_guard<std::mutex> lock(mutex);
    getCurrenciesFromTxs();
    FileLog::i("TransactionManager", "Found " + std::to_string(currencies.size()) + " currencies");

    createWallets();

    addTransactionsToWallets();

    // Both cleanup passes take ~0.10 ms together, once per import under the
    // parse budget - there is no performance mode in the core to gate them on.
    removeEmptyWallets();
    removeUnusedTransactions();

    isReadyFlag = true;
    FileLog::i("TransactionManager", "Finished processing transactions");
}

void TransactionManager::getCurrenciesFromTxs() {
    if (!transactions.empty()) {
        hasTxData = true;
        for (auto &item: transactions) {
            if (std::find(currencies.begin(), currencies.end(), item.getCurrencyType()) ==
                currencies.end())
                currencies.push_back(item.getCurrencyType());
        }
    }
    if (!cardTransactions.empty()) {
        hasCardTxData = true;
        for (auto &item: cardTransactions) {
            if (std::find(cardTxTypes.begin(), cardTxTypes.end(),
                          item.getTransactionTypeString()) ==
                cardTxTypes.end())
                cardTxTypes.push_back(item.getTransactionTypeString());
        }
    }
}

bool TransactionManager::isReady() const {
    return isReadyFlag;
}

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
    if (parseBudgetExceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: aborting wallet build");
        // Every row was parsed; the AGGREGATION stopped (the report keeps
        // the count at 0 - a row count would be a lie here).
        markLastParseCut(0);
        return;
    }
    if (hasTxData) {
        if (currentMode == Mode::BlockPit) {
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

void TransactionManager::addCDCTransactionsToWallets(size_t begin, size_t count) {
    const size_t end = std::min(begin + count, transactions.size());
    if (begin == 0) krakenCash.clear();
    else rebuildKrakenCash();
    // Oldest first: a Kraken buy draws only the cash its EARLIER sales left,
    // so the file's order (newest first, or a buy listed before the sale
    // that funded it) must not decide what counts as new money.
    std::vector<size_t> order;
    for (size_t i = begin; i < end; ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [this](size_t a, size_t b) {
        const auto &x = transactions[a].getTransactionData().transactionDate;
        const auto &y = transactions[b].getTransactionData().transactionDate;
        return std::tie(x.tm_year, x.tm_mon, x.tm_mday, x.tm_hour, x.tm_min, x.tm_sec) <
               std::tie(y.tm_year, y.tm_mon, y.tm_mday, y.tm_hour, y.tm_min, y.tm_sec);
    });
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
            case crypto_wallet_swap_credited:
            case crypto_airdrop_credited:
            case crypto_bounty_credited:
            case crypto_gift_received:
                tx.setAmountToAmountBonus();
                wallet->addTransaction(tx);
                break;
            case crypto_wallet_swap_debited:
                tx.setAmountToAmountBonus();
                wallet->addTransaction(tx);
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
                const std::string quote = tx.getNotes();
                auto &cash = getOrCreateWallet(
                        wallets, BaseTransaction::isFiatCurrency(quote) ? quote : std::string("EUR"));
                tx.setWalletId(cash.getWalletId());
                cash.book(tx, proceedsDelta(tx));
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
                break;
            case NONE:
                FileLog::e("TransactionManager", "Transaction type is NONE");
                throw std::invalid_argument("Transaction type is NONE");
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
    const std::string &quote = tx.getNotes();
    auto &cash = getOrCreateWallet(wallets, BaseTransaction::isFiatCurrency(quote) ? quote : std::string("EUR"));
    long double &left = krakenCash[cash.getCurrencyType()];
    const long double draw = std::min({std::max(cash.getBalance(), 0.0L), left, std::fabs(tx.getNativeAmount())});
    if (draw <= 0.0L) return;
    left -= draw;
    // A stored copy on the cash wallet, like a BlockPit trade's fiat side
    // (the ledger rebuild reads it the same way).
    BaseTransaction cashTx = tx;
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

void TransactionManager::fillMissingSources() {
    auto fill = [](std::vector<BaseTransaction> &rows, bool card) {
        for (auto &tx: rows) {
            if (tx.getSource().empty())
                tx.setSource(guessRowSource(tx.getTransactionHash(), tx.getNotes(), tx.getTransactionTypeString(), card));
        }
    };
    fill(transactions, false);
    fill(cardTransactions, true);
    for (auto &[currency, wallet]: wallets) wallet.fillMissingSources(false);
    for (auto &[currency, wallet]: outWallets) wallet.fillMissingSources(false);
    for (auto &[currency, wallet]: cardWallets) wallet.fillMissingSources(true);
}

void TransactionManager::bookSwap(BaseTransaction &tx) {
    // A credit on the incoming asset's wallet and a matching debit on the
    // outgoing asset's wallet.
    auto *inWallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
    auto *outWallet = &getOrCreateWallet(wallets, tx.getToCurrencyType());
    tx.setWalletId(inWallet->getWalletId());
    tx.setFromWalletId(outWallet->getWalletId());
    inWallet->addTransaction(tx);
    BaseTransaction debit = tx;   // stored copy for the outgoing wallet
    debit.setCurrencyType(tx.getToCurrencyType());
    debit.setAmount(-tx.getToAmount());
    debit.setToAmount(0);
    outWallet->addTransaction(debit);   // sets debit.walletId
}

void TransactionManager::addBlockPitTransactionsToWallets(size_t begin, size_t count) {
    // Amounts are signed (see BaseTransaction::parseBlockPit): positive values
    // credit, negative values debit the wallet that owns the asset.
    const size_t end = std::min(begin + count, transactions.size());
    for (size_t i = begin; i < end; ++i) {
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

            case crypto_transfer:
            case stock_split:
            case crypto_wallet_swap_credited:
            case crypto_wallet_swap_debited: {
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
        // A fee settled in a third token: its copy is booked on that token's
        // wallet with the token as its currency and no other leg (the save
        // drops the fee asset, so the copy in another wallet identifies it).
        // The row it was paid for looks alike (a deposit, a reward) but sits
        // in its own from-wallet.
        if (currency == c && isThirdTokenFeeCopy(tx)) {
            auto it = innerCopies.find(tx.getTransactionId());
            if (it != innerCopies.end()) {
                for (const auto &copy: it->second) {
                    if (copy.walletCurrency != c) return withdraw(tx);
                }
            }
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

bool TransactionManager::isThirdTokenFeeCopy(const BaseTransaction &tx) {
    return tx.getToAmount() == 0.0L && tx.getNativeAmount() == 0.0L && tx.getAmount() > 0.0L &&
           tx.getWalletId() != tx.getFromWalletId();
}

void TransactionManager::removeEmptyWallets() {
    // A wallet whose own transaction list is empty is only removable when
    // no stored transaction references its id - transactions may carry a
    // walletId of a wallet they were never added to (e.g. special type
    // handling in addCDCTransactionsToWallets), and consumers of the data
    // (Room, the save format) require the referenced wallets to exist.
    // Wallet ids come from one forward-only counter, so they are unique
    // across all three maps and can be collected in a single set.
    std::unordered_set<int> referencedIds;
    for (const auto &tx: transactions) referencedIds.insert(tx.getWalletId());
    for (const auto &tx: cardTransactions) referencedIds.insert(tx.getWalletId());

    for (auto it = wallets.begin(); it != wallets.end();) {
        auto &wallet = it->second;
        if (wallet.getTransactions().empty() && !referencedIds.count(wallet.getWalletId())) {
            it = wallets.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = outWallets.begin(); it != outWallets.end();) {
        auto &wallet = it->second;
        if (wallet.getTransactions().empty() && !referencedIds.count(wallet.getWalletId())) {
            it = outWallets.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = cardWallets.begin(); it != cardWallets.end();) {
        auto &wallet = it->second;
        if (wallet.getTransactions().empty()
            && !referencedIds.count(wallet.getWalletId())) {
            it = cardWallets.erase(it);
        } else {
            ++it;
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
        for (auto [txType, wallet]: cardWallets) {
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
    cardWalletsBalance.fillFromWalletBalanceMap(cardWalletBalanceMap);

}

const std::vector<std::string> & TransactionManager::getCurrencies() {
    return currencies;
}

void TransactionManager::setPrices(const std::vector<double> &prices) {
    assetValue.loadCacheWithData(currencies, prices);
}

const std::vector<BaseTransaction> & TransactionManager::getTransactions() {
    return transactions;
}

double TransactionManager::getTotalMoneySpent() const {
    return walletsBalance.moneySpent;
}

double TransactionManager::getTotalValueOfAssets() const {
    return walletsBalance.nativeBalance;
}

double TransactionManager::getTotalValueOfAssetsIncludingBuffer() const {
    // The SAME priced wallet state as walletsBalance, minus the "EUR"
    // skip: the buffer is tracked cash, part of the net worth. A NEGATIVE
    // buffer is EUR the export shows spent but never arriving (funded
    // from outside the export) - not a debt, so it counts as 0.
    long double sum = 0.0;
    for (const auto &pair: walletBalanceMap) {
        if (pair.first == "EUR" && pair.second.nativeBalance < 0) continue;
        sum += pair.second.nativeBalance;
    }
    return static_cast<double>(sum);
}

std::map<std::string, double> TransactionManager::getWalletValues() const {
    std::map<std::string, double> out;
    for (const auto &[currency, balance]: walletBalanceMap) {
        if (currency == "EUR" && balance.nativeBalance < 0) continue;
        out[currency] = balance.nativeBalance;
    }
    return out;
}

std::set<std::string> TransactionManager::getUnpricedHeld() const {
    std::set<std::string> out;
    for (const auto &[currency, balance]: walletBalanceMap)
        if (currency != "EUR" && std::fabs(static_cast<double>(balance.balance)) > 1e-9 && !(balance.nativeBalance > 0))
            out.insert(currency);
    return out;
}

bool TransactionManager::renameCardWallet(const std::string &from, const std::string &to) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto at = cardWallets.find(from);
    if (at == cardWallets.end() || from == to) return false;
    if (cardWallets.count(to) > 0) {
        FileLog::w("TransactionManager", "Card wallet rename refused: \"" + to + "\" is taken");
        return false;
    }
    Wallet wallet = std::move(at->second);
    cardWallets.erase(at);
    wallet.setCurrencyType(to);
    for (auto tx: wallet.getTransactions()) {
        if (tx.getTransactionTypeString() != from) continue;
        tx.setTransactionTypeString(to);
        wallet.updateTransaction(tx);
    }
    for (auto &tx: cardTransactions)
        if (tx.getTransactionTypeString() == from) tx.setTransactionTypeString(to);
    std::replace(cardTxTypes.begin(), cardTxTypes.end(), from, to);
    cardWallets.emplace(to, std::move(wallet));
    FileLog::i("TransactionManager", "Card wallet renamed with its mapping profile");
    return true;
}

double TransactionManager::getTotalBonus() const {
    return walletsBalance.nativeBonusBalance;
}

double TransactionManager::getValueOfAssets(int walletId) {
    for (const auto &item: walletBalanceMap) {
        if (item.second.walletId == walletId)
            return item.second.nativeBalance;
    }
    for (const auto &item: cardWalletBalanceMap) {
        if (item.second.walletId == walletId)
            return item.second.nativeBalance;
    }
    FileLog::w("TransactionsManager:getValueOfAssets",
               "No wallet found for id: " + std::to_string(walletId));
    return 0.0;
}

const std::map<std::string, Wallet> & TransactionManager::getWallets() {
    return wallets;
}

const std::map<std::string, Wallet> & TransactionManager::getOutWallets() {
    return outWallets;
}

double TransactionManager::getTotalBonus(int walletId) {
    for (const auto &item: walletBalanceMap) {
        if (item.second.walletId == walletId)
            return item.second.nativeBonusBalance;
    }
    for (const auto &item: cardWalletBalanceMap) {
        if (item.second.walletId == walletId)
            return item.second.nativeBonusBalance;
    }
    FileLog::w("TransactionsManager:getTotalBonus",
               "No wallet found for id: " + std::to_string(walletId));
    return 0.0;
}

double TransactionManager::getMoneySpent(int walletId) {
    for (const auto &item: walletBalanceMap) {
        if (item.second.walletId == walletId)
            return item.second.moneySpent;
    }
    for (const auto &item: cardWalletBalanceMap) {
        if (item.second.walletId == walletId)
            return item.second.moneySpent;
    }
    FileLog::w("TransactionsManager:getMoneySpent",
               "No wallet found for id: " + std::to_string(walletId));
    return 0.0;
}

void TransactionManager::setTransactions(std::vector<BaseTransaction> &transactions_, Mode mode) {
    std::lock_guard<std::mutex> lock(mutex);
    if (transactions_.empty()) throw std::invalid_argument("Transactions is empty");

    currentMode = mode;
    switch (mode) {
        case CDC:
        case Kraken:
        case BlockPit:
        case Default:
            transactions = transactions_;
            hasTxData = true;
            break;
        case Card:
        case CurveCard:
            cardTransactions = transactions_;
            hasCardTxData = true;
            break;
        case Custom:
            throw std::invalid_argument("Custom mode not implemented");
        case OwnExport:
        case TradeRepublic:
        case Flatex:
            // Imported through their own restore / statement paths, never set here.
            break;
    }

    // The append contract's bookkeeping mirrors the bucket content: a
    // REPLACE rebuilds exactly this bucket's key set (the other bucket's
    // bookkeeping stays), so a later append dedups against what the manager
    // actually holds - and the single-file import path (a fresh manager) is
    // untouched, its rows are never filtered.
    if (mode == Mode::Card || mode == Mode::CurveCard) {
        appendCardKeys_.clear();
        registerAppendKeys(true, transactions_);
    } else {
        appendCryptoKeys_.clear();
        registerAppendKeys(false, transactions_);
    }
}

std::string TransactionManager::withoutTrailingIsin(const std::string &text) {
    static const std::regex isin("(^| )[A-Z]{2}[A-Z0-9]{9}[0-9]$");
    std::smatch m;
    if (!std::regex_search(text, m, isin)) return text;
    return text.substr(0, static_cast<size_t>(m.position(0)));
}

TransactionManager::AppendKey TransactionManager::appendKeyOf(const BaseTransaction &tx, bool exportPrecision) {
    const TransactionData d = tx.getTransactionData();
    AppendKey k;
    const std::tm &t = d.transactionDate;
    k.time = (((((static_cast<long long>(t.tm_year) * 12) + t.tm_mon) * 31 + t.tm_mday) * 24
               + t.tm_hour) * 60 + t.tm_min) * 60 + (exportPrecision ? 0 : t.tm_sec);
    k.description = d.description;
    // A mapped row's text may carry the ISIN the import appends to income
    // rows (older imports did not): the key reads the text without it, so
    // both match.
    const std::string &hash = tx.getTransactionHash();
    if (hash.rfind("mp:", 0) == 0 || hash.rfind("mpd:", 0) == 0) k.description = withoutTrailingIsin(k.description);
    const long double amount = tx.getAmount();
    k.amount = (amount != amount) ? 0.0L : amount;   // NaN guard: total ordering
    if (exportPrecision) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.10g", static_cast<double>(k.amount));
        k.amount = std::strtold(buf, nullptr);
    }
    k.currency = tx.getCurrencyType();
    return k;
}

bool TransactionManager::hasAppendKey(bool isCard, const BaseTransaction &tx) const {
    const auto &keys = isCard ? appendCardKeys_ : appendCryptoKeys_;
    return keys.count(appendKeyOf(tx, restoredBase_)) > 0;
}

void TransactionManager::registerAppendKeys(bool isCard, const std::vector<BaseTransaction> &txs) {
    auto &keys = isCard ? appendCardKeys_ : appendCryptoKeys_;
    for (const auto &tx: txs) keys.insert(appendKeyOf(tx, restoredBase_));
}

size_t TransactionManager::appendTransactions(std::vector<BaseTransaction> &txs, Mode mode, bool dedup) {
    std::lock_guard<std::mutex> lock(mutex);
    if (txs.empty()) return 0;
    if (mode == Mode::Custom) throw std::invalid_argument("Custom mode not implemented");
    // Checked before the bucket changes: rows added but never booked would
    // still count as duplicates on the next import of the same file.
    if (parseBudgetExceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: append not booked");
        markLastParseCut(lastParseUnprocessedRows() + static_cast<int>(txs.size()));
        return 0;
    }
    const bool card = (mode == Mode::Card || mode == Mode::CurveCard);
    auto &bucket = card ? cardTransactions : transactions;

    // Exact-tuple dedup at append time: a row identical to one already in
    // this bucket is a counted skip - never an invisible double account
    // (overlapping selections stay honest; exact only, never fuzzy).
    std::vector<BaseTransaction> fresh;
    size_t duplicates = 0;
    for (auto &tx: txs) {
        if (dedup && hasAppendKey(card, tx)) {
            ++duplicates;
            continue;
        }
        fresh.push_back(tx);
    }
    if (dedup && !card) duplicates += dropBlockPitOverlaps(fresh, mode == Mode::BlockPit);
    appendedDuplicateSkips_ += duplicates;
    if (fresh.empty()) {
        FileLog::i("TransactionManager",
                   "Append: all " + std::to_string(duplicates) +
                   " row(s) are duplicates of existing rows, nothing added");
        return 0;
    }

    const size_t begin = bucket.size();
    bucket.insert(bucket.end(), fresh.begin(), fresh.end());
    if (card) {
        hasCardTxData = true;
    } else {
        hasTxData = true;
    }
    registerAppendKeys(card, fresh);

    // Incremental wallet build over the NEW rows only (see the range
    // comment on addCardTransactionsToWallets): getCurrenciesFromTxs and
    // createWallets are additive/idempotent, removeEmptyWallets only removes
    // wallets that are still empty and unreferenced.
    getCurrenciesFromTxs();
    createWallets();
    if (card) {
        addCardTransactionsToWallets(begin, fresh.size());
    } else if (mode == Mode::BlockPit) {
        addBlockPitTransactionsToWallets(begin, fresh.size());
    } else {
        addCDCTransactionsToWallets(begin, fresh.size());
    }
    removeEmptyWallets();
    FileLog::i("TransactionManager", "Append: added " + std::to_string(fresh.size()) +
             " row(s), skipped " + std::to_string(duplicates) + " duplicate(s)");
    return fresh.size();
}

namespace {

// A BlockPit row: its parser keeps the source in the notes (after a
// currency code when the row was in another fiat).
bool isBlockPitRow(const BaseTransaction &tx) {
    return tx.getNotes().find("Source: ") != std::string::npos &&
           tx.getTransactionHash().rfind("manual:", 0) != 0;
}

struct Leg {
    std::string coin;
    long double amount;
    long long time;
};

// The coin movements of a row (fiat sides left out): the row's own coin,
// and the to-side of a swap (out) or a fiat purchase into a coin (in).
std::vector<Leg> coinLegs(const BaseTransaction &tx) {
    std::tm date = tx.getTransactionData().transactionDate;
    const long long time = static_cast<long long>(timegm(&date));
    std::vector<Leg> legs;
    if (!BaseTransaction::isFiatCurrency(tx.getCurrencyType()) && tx.getAmount() != 0.0L)
        legs.push_back({tx.getCurrencyType(), tx.getAmount(), time});
    const std::string &to = tx.getToCurrencyType();
    if (!to.empty() && !BaseTransaction::isFiatCurrency(to) && tx.getToAmount() > 0.0L) {
        if (tx.getTransactionType() == STRING) legs.push_back({to, -tx.getToAmount(), time});
        else if (tx.getTransactionType() == viban_purchase) legs.push_back({to, tx.getToAmount(), time});
    }
    return legs;
}

bool sameLeg(const Leg &a, const Leg &b) {
    const long double tolerance = std::max(1e-8L, std::fabs(a.amount) * 1e-6L);
    return a.coin == b.coin && std::llabs(a.time - b.time) <= 60 && std::fabs(a.amount - b.amount) <= tolerance;
}

} // namespace

size_t TransactionManager::dropBlockPitOverlaps(std::vector<BaseTransaction> &fresh, bool freshIsBlockPit) {
    // BlockPit gathers the exchanges' rows: next to an exchange's own
    // export every trade would count twice. An exchange row goes when
    // every coin leg of it has a BlockPit leg of the same coin and signed
    // amount within a minute (each BlockPit leg matches once); a row only
    // partly matched stays whole.
    std::vector<Leg> blockPit;
    for (const auto &tx: freshIsBlockPit ? fresh : transactions)
        if (freshIsBlockPit || isBlockPitRow(tx))
            for (const auto &leg: coinLegs(tx)) blockPit.push_back(leg);
    if (blockPit.empty()) return 0;
    std::vector<bool> used(blockPit.size(), false);
    auto covered = [&](const BaseTransaction &tx) {
        const auto legs = coinLegs(tx);
        if (legs.empty()) return false;
        std::vector<size_t> taken;
        for (const auto &leg: legs) {
            size_t hit = blockPit.size();
            for (size_t i = 0; i < blockPit.size(); ++i) {
                if (used[i] || std::find(taken.begin(), taken.end(), i) != taken.end()) continue;
                if (sameLeg(leg, blockPit[i])) {
                    hit = i;
                    break;
                }
            }
            if (hit == blockPit.size()) return false;
            taken.push_back(hit);
        }
        for (size_t i: taken) used[i] = true;
        return true;
    };
    size_t dropped = 0;
    if (freshIsBlockPit) {
        std::set<int> ids;
        for (const auto &tx: transactions)
            if (!isBlockPitRow(tx) && covered(tx)) ids.insert(tx.getTransactionId());
        if (!ids.empty()) {
            dropped = removeTransactionsWhere(
                    [&](const BaseTransaction &tx) { return ids.count(tx.getTransactionId()) > 0; },
                    "already in the BlockPit export");
        }
    } else {
        const auto before = fresh.size();
        fresh.erase(std::remove_if(fresh.begin(), fresh.end(), covered), fresh.end());
        dropped = before - fresh.size();
    }
    if (dropped > 0) {
        FileLog::i("TransactionManager", std::to_string(dropped) +
                                                 " exchange row(s) left out: the BlockPit export holds them");
    }
    return dropped;
}

size_t TransactionManager::removeTransactionsByHashPrefix(const std::string &prefix) {
    std::lock_guard<std::mutex> lock(mutex);
    return removeTransactionsWhere(
            [&](const BaseTransaction &tx) { return tx.getTransactionHash().compare(0, prefix.size(), prefix) == 0; },
            "with hash prefix " + prefix);
}

size_t TransactionManager::removeTransactionsWhere(const std::function<bool(const BaseTransaction &)> &matches,
                                                   const std::string &what) {
    std::vector<int> ids;
    size_t removed = 0;
    for (auto *bucket: {&transactions, &cardTransactions}) {
        for (const auto &tx: *bucket) {
            if (matches(tx)) ids.push_back(tx.getTransactionId());
        }
        const auto before = bucket->size();
        bucket->erase(std::remove_if(bucket->begin(), bucket->end(), matches), bucket->end());
        removed += before - bucket->size();
    }
    if (removed == 0) return 0;

    // A row can sit in more than one wallet (the outside wallet of a
    // transfer, the EUR side of an exchange): undo it in every map.
    for (auto *map: {&wallets, &outWallets, &cardWallets}) {
        for (auto &[name, wallet]: *map) {
            for (int id: ids) {
                BaseTransaction probe;
                TransactionStruct s;
                s.transactionId = id;
                probe.setTransactionData(s);
                wallet.removeTransaction(probe);
            }
        }
    }

    // The append bookkeeping mirrors the buckets again.
    appendCryptoKeys_.clear();
    appendCardKeys_.clear();
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);

    std::set<std::string> used;
    for (const auto &tx: transactions) used.insert(tx.getCurrencyType());
    for (const auto &[name, wallet]: wallets) {
        if (!wallet.getTransactions().empty()) used.insert(name);
    }
    currencies.erase(std::remove_if(currencies.begin(), currencies.end(),
                                    [&](const std::string &c) { return !used.count(c); }),
                     currencies.end());
    removeEmptyWallets();
    if (transactions.empty()) hasTxData = false;
    if (cardTransactions.empty()) hasCardTxData = false;
    FileLog::i("TransactionManager", "Removed " + std::to_string(removed) + " row(s) " + what);
    return removed;
}

std::string TransactionManager::checkCardTxTypes(const std::string &tt, const std::string &txType) {
    auto it = std::find(cardTxTypes.begin(), cardTxTypes.end(), tt);
    if (it != cardTxTypes.end()) {
        cardTxTypes.erase(it);
    }
    cardTxTypes.push_back(txType);
    return txType;
}

std::string TransactionManager::checkForRefund(std::string &tt) {
    if (tt.find("Refund: ") != std::string::npos) {
        tt = checkCardTxTypes(tt, tt.substr(8));
    }
    if (tt.find("Refund reversal: ") != std::string::npos) {
        tt = checkCardTxTypes(tt, tt.substr(17));
    }
    return tt;
}

Wallet *TransactionManager::getNonStrictWallet(std::string &tt) {
    std::string modifiedTT = checkForRefund(tt);
    modifiedTT = removePrefix(modifiedTT, "Crv*");

    // An empty needle would match (and rename) the first wallet.
    const size_t spacePos = modifiedTT.find_first_of(' ');
    const std::string prefix = spacePos == std::string::npos ? std::string() : modifiedTT.substr(0, spacePos);
    // A payment joins a wallet whose name starts with the same WORD: a part
    // of a word ("SPAR" in "SPARKASSE") is another merchant, and the top-up
    // wallet is never a merchant's.
    const auto firstWord = [](const std::string &s) { return s.substr(0, s.find(' ')); };
    for (auto &[name, w]: cardWallets) {
        if (name == "EUR -> EUR") continue;
        if (!prefix.empty()) {
            if (firstWord(w.getCurrencyType()) == prefix) {
                // The save keys card wallets by this name: two wallets
                // renamed to one name would lose one on the next load.
                for (auto &[otherName, other]: cardWallets) {
                    if (&other != &w && other.getCurrencyType() == prefix) {
                        checkCardTxTypes(modifiedTT, prefix);
                        return &other;
                    }
                }
                w.setCurrencyType(prefix);
                checkCardTxTypes(modifiedTT, prefix);
                return &w;
            }
        } else if (!modifiedTT.empty() && firstWord(w.getCurrencyType()) == modifiedTT) {
            return &w;
        }
    }

    //if no Wallet found, create new one
    modifiedTT = checkCardTxTypes(tt, modifiedTT);
    Wallet wallet(modifiedTT);
    cardWallets.insert(std::pair<std::string, Wallet>(modifiedTT, wallet));
    return &getOrCreateWallet(cardWallets, modifiedTT);
}

Wallet &TransactionManager::getOrCreateWallet(std::map<std::string, Wallet> &target,
                                              const std::string &key) {
    auto it = target.find(key);
    if (it != target.end()) return it->second;
    return target.emplace(key, Wallet(key)).first->second;
}

const std::map<std::string, Wallet> & TransactionManager::getCardWallets() {
    return cardWallets;
}

const std::vector<BaseTransaction> & TransactionManager::getCardTransactions() {
    return cardTransactions;
}

double TransactionManager::getTotalValueOfAssetsCard() const {
    return cardWalletsBalance.nativeBalance;
}

double TransactionManager::getTotalBonusCard() const {
    return cardWalletsBalance.nativeBonusBalance;
}

double TransactionManager::getTotalMoneySpentCard() const {
    return cardWalletsBalance.moneySpent;
}

Wallet *TransactionManager::getWallet(int walletId) {
    if (hasTxData)
        for (auto &[txType, wallet]: wallets) {
            if (wallet.getWalletId() == walletId)
                return &wallet;
        }
    if (hasCardTxData)
        for (auto &[txType, wallet]: cardWallets) {
            if (wallet.getWalletId() == walletId)
                return &wallet;
        }
    FileLog::e("TransactionsManager:getWallet",
               "No wallet found for id: " + std::to_string(walletId));
    return nullptr;
}

Wallet *TransactionManager::getCardWallet(int walletId) {
    if (hasCardTxData)
        for (auto &[txType, wallet]: cardWallets) {
            if (wallet.getWalletId() == walletId)
                return &wallet;
        }
    FileLog::e("TransactionsManager", "No card wallet found for id: " + std::to_string(walletId));
    return nullptr;
}

//! Returns the number of active modes (1 = Crypto, 2 = Card, 3 = Crypto + Card)
int TransactionManager::getActiveModes() const {
    int activeModes = 0;
    if (hasTxData) activeModes++;
    if (hasCardTxData) activeModes += 2;
    return activeModes;
}
