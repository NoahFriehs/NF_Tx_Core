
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
#include "FileLog.h"
#include "BinaryUtil.h"
#include "ExportCsv.h"
#include "TradeRepublic.h"
#include "Util/Util.h"
#include <cmath>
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
    if (parseBudgetExceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: aborting wallet build");
        // Every row was parsed; the AGGREGATION stopped (the report keeps
        // the count at 0 - a row count would be a lie here).
        markLastParseCut(0);
        return;
    }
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
    if (parseBudgetExceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: aborting wallet build");
        // Every row was parsed; the AGGREGATION stopped (the report keeps
        // the count at 0 - a row count would be a lie here).
        markLastParseCut(0);
        return;
    }
    const size_t end = std::min(begin + count, transactions.size());
    for (size_t i = begin; i < end; ++i) {
        auto &tx = transactions[i];
        FileLog::v("TransactionManager", "Adding transaction to wallet: " + tx.getCurrencyType());
        // add transaction to wallet
        auto &walletRef = getOrCreateWallet(wallets, tx.getCurrencyType());
        auto *wallet = &walletRef;
        tx.setWalletId(wallet->getWalletId());
        tx.setFromWalletId(wallet->getWalletId());

        switch (tx.getTransactionType()) {
            case dust_conversion_credited:
            case crypto_purchase:
                wallet->addTransaction(tx);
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
            case crypto_deposit: {
                // Incoming from the outside wallet: the same outside-only
                // native booking as crypto_withdrawal.
                BaseTransaction innerTx = tx;
                innerTx.setNativeAmount(0.0L);
                wallet->addTransaction(innerTx);
                getOrCreateWallet(outWallets, tx.getCurrencyType()).withdraw(tx);
                break;
            }
            case crypto_viban_exchange: {
                // The export's coin amount is negative, its native positive:
                // the coin leaves, the EUR proceeds (the native, EUR after
                // the import conversion) arrive in the cash wallet.
                wallet->book(tx, sellDelta(tx));
                auto &eur = getOrCreateWallet(wallets, "EUR");
                tx.setWalletId(eur.getWalletId());
                eur.book(tx, proceedsDelta(tx));
                break;
            }
            case dust_conversion_debited:
                wallet->book(tx, sellDelta(tx));
                break;
            case crypto_transfer:
            case crypto_airdrop_credited:
            case crypto_bounty_credited:
            case crypto_gift_received:
                // Parsed (the tax overview reads them) but not booked into a wallet.
                break;
            case STRING:
                FileLog::w("TransactionManager",
                           "Unknown transaction type: " + tx.getTransactionTypeString());
                break;
            case NONE:
                FileLog::e("TransactionManager", "Transaction type is NONE");
                throw std::invalid_argument("Transaction type is NONE");
        }

    }
}

void TransactionManager::addBlockPitTransactionsToWallets(size_t begin, size_t count) {
    if (parseBudgetExceeded()) {
        FileLog::e("TransactionManager", "Parse budget exceeded: aborting wallet build");
        // Every row was parsed; the AGGREGATION stopped (the report keeps
        // the count at 0 - a row count would be a lie here).
        markLastParseCut(0);
        return;
    }
    // Amounts are signed (see BaseTransaction::parseBlockPit): positive values
    // credit, negative values debit the wallet that owns the asset.
    const size_t end = std::min(begin + count, transactions.size());
    for (size_t i = begin; i < end; ++i) {
        auto &tx = transactions[i];
        // Splits a crypto-to-crypto swap into a credit on the incoming asset's
        // wallet and a matching debit on the outgoing asset's wallet.
        auto addSwap = [this](BaseTransaction &tx) {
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
        };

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

            case crypto_transfer: {
                // Non-Taxable In (credited) / Non-Taxable Out (debited) — the
                // sign in amount already encodes the direction.
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
                wallet->addTransaction(tx);
                break;
            }

            case crypto_earn_interest_paid: {
                // Interest/Staking: incoming credit
                auto *wallet = &getOrCreateWallet(wallets, tx.getCurrencyType());
                tx.setWalletId(wallet->getWalletId());
                tx.setFromWalletId(wallet->getWalletId());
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
                    addSwap(tx);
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
        for (const auto &tx: wallet.getTransactions()) {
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
        if (currency == c && tx.getToAmount() == 0.0L &&
            tx.getNativeAmount() == 0.0L && tx.getAmount() > 0.0L) {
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
            const auto txs = wallet.getTransactions();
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

size_t TransactionManager::restoreOwnExport(const std::vector<std::string> &lines,
                                            std::string &sheetSection) {
    std::lock_guard<std::mutex> lock(mutex);
    sheetSection.clear();
    if (lines.empty()) return 0;
    std::string header = lines[0];
    if (header.rfind("\xEF\xBB\xBF", 0) == 0) header.erase(0, 3);
    while (!header.empty() && (header.back() == '\r' || header.back() == '\n')) header.pop_back();
    const bool v3 = header == CsvExport::kHeaderLine;
    const bool v2 = v3 || header == CsvExport::kHeaderLineV2;
    if (!v2 && header != CsvExport::kHeaderLineV1) return 0;

    // Same-row copies: one crypto row booked into two wallets (a transfer
    // in the inner AND the outside wallet, a viban purchase in both of its
    // currencies) keeps one id, so the row list shows it once. Identical
    // rows in the SAME wallet are separate rows.
    struct PairKey {
        std::string kind, description, currency;
        long long minute;
        long double amount;
        bool operator<(const PairKey &o) const {
            return std::tie(kind, description, currency, minute, amount) <
                   std::tie(o.kind, o.description, o.currency, o.minute, o.amount);
        }
    };
    struct Unpaired {
        std::string wallet;   // kind + name
        size_t index;         // in `transactions`
    };
    std::multimap<PairKey, Unpaired> unpaired;

    auto close = [](long double a, long double b) {
        return std::fabs(a - b) <= 1e-9L * std::max({1.0L, std::fabs(a), std::fabs(b)});
    };

    // v3: the exported row id -> the restored one, and whether the group's
    // row is in the bucket yet (a group without a primary copy falls back
    // to its first copy).
    struct Group {
        int id;
        bool inBucket;
        bool card;
        BaseTransaction first;
    };
    std::map<int, Group> groups;

    size_t restored = 0;
    size_t failed = 0;
    bool inSheet = false;
    for (size_t i = 1; i < lines.size(); ++i) {
        std::string line = lines[i];
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        if (line == CsvExport::kBalanceSheetMarker) {
            inSheet = true;
            continue;
        }
        if (line.rfind("# exported ", 0) == 0) continue;
        if (inSheet) {
            if (!sheetSection.empty()) sheetSection += '\n';
            sheetSection += line;
            continue;
        }
        if (!v2) {
            // v1 rows carry no ledger: not restorable; counted, so the
            // import reports them as skipped.
            ++failed;
            continue;
        }
        CsvExport::Row row;
        if (!CsvExport::parseRow(line, row, v3)) {
            ++failed;
            continue;
        }
        if (v3) {
            // The row is exported whole: no inference from its delta.
            const bool card = row.walletKind == "card" || row.walletKind == "unbooked-card";
            auto [it, fresh] = groups.try_emplace(row.group);
            Group &group = it->second;
            if (fresh) {
                group.id = BaseTransaction::getTxIdCounter();
                BaseTransaction::setTxIdCounter(group.id + 1);
                group.inBucket = false;
                group.card = card;
            }
            TransactionStruct s;
            s.transactionId = group.id;
            s.transactionDate = row.date;
            s.description = row.description;
            s.currencyType = row.currency;
            s.toCurrencyType = row.toCurrency;
            s.amount = row.amount;
            s.toAmount = row.toAmount;
            s.nativeAmount = row.nativeAmount;
            s.amountBonus = row.amountBonus;
            s.transactionTypeString = row.txKind;
            s.transactionType = row.typeOrdinal >= 0 && row.typeOrdinal <= static_cast<int>(NONE)
                                        ? static_cast<TransactionType>(row.typeOrdinal)
                                        : ttConverter(row.txKind);
            s.transactionHash = row.hash;
            s.notes = row.notes;
            s.excludedFromTotals = (row.flags & 1) != 0;
            s.isOutsideTransaction = (row.flags & 2) != 0;
            BaseTransaction tx;
            tx.fromTransactionStruct(s);

            if (row.walletKind != "unbooked" && row.walletKind != "unbooked-card") {
                const bool outside = row.walletKind == "outside";
                std::map<std::string, Wallet> &target = card ? cardWallets : outside ? outWallets : wallets;
                Wallet &wallet = getOrCreateWallet(target, row.wallet);
                if (outside) wallet.setIsOutWallet(true);
                wallet.restoreRow(tx, {row.balanceDelta, row.spent, row.bonusDelta});
            }
            if (fresh) group.first = tx;
            if (row.primary && !group.inBucket) {
                (card ? cardTransactions : transactions).push_back(tx);
                group.inBucket = true;
            }
            ++restored;
            continue;
        }

        // The apply path the row went through, read back from its delta:
        // added (+amount), withdrawn (-amount) or credited with the to-side
        // amount; a row that booked nothing was excluded from the totals.
        TransactionStruct s;
        s.transactionDate = row.date;
        s.description = row.description;
        s.currencyType = row.currency;
        s.amount = row.amount;
        s.transactionTypeString = row.txKind;
        s.transactionType = ttConverter(row.txKind);
        s.amountBonus = row.bonusDelta;
        const bool booked = row.balanceDelta != 0.0L || row.bonusDelta != 0.0L || row.spent != 0.0L;
        if (!booked && row.amount != 0.0L) {
            s.excludedFromTotals = true;
        } else if (row.amount != 0.0L && close(row.balanceDelta, -row.amount) &&
                   !close(row.balanceDelta, row.amount)) {
            s.nativeAmount = -row.spent;
        } else {
            s.nativeAmount = row.spent;
            if (!close(row.balanceDelta, row.amount)) s.toAmount = row.balanceDelta;
        }
        s.isOutsideTransaction = row.walletKind == "outside";

        const long long minute =
                ((((static_cast<long long>(row.date.tm_year) * 12 + row.date.tm_mon) * 31 +
                   row.date.tm_mday) * 24 + row.date.tm_hour) * 60) + row.date.tm_min;
        const PairKey key{row.txKind, row.description, row.currency, minute, row.amount};
        const std::string walletId = row.walletKind + ";" + row.wallet;

        const bool card = row.walletKind == "card";
        const bool outside = row.walletKind == "outside";
        std::map<std::string, Wallet> &target = card ? cardWallets : outside ? outWallets : wallets;
        Wallet &wallet = getOrCreateWallet(target, row.wallet);
        if (outside) wallet.setIsOutWallet(true);

        auto paired = unpaired.end();
        if (!card) {
            for (auto [it, end] = unpaired.equal_range(key); it != end; ++it) {
                if (it->second.wallet != walletId) {
                    paired = it;
                    break;
                }
            }
        }
        if (paired != unpaired.end()) {
            s.transactionId = transactions[paired->second.index].getTransactionId();
        } else {
            s.transactionId = BaseTransaction::getTxIdCounter();
            BaseTransaction::setTxIdCounter(s.transactionId + 1);
        }
        BaseTransaction tx;
        tx.fromTransactionStruct(s);
        wallet.restoreRow(tx, {row.balanceDelta, row.spent, row.bonusDelta});

        if (card) {
            cardTransactions.push_back(tx);
        } else if (paired != unpaired.end()) {
            // The later copy wins, as on a load: the outside copy of a
            // transfer is the row as parsed (the inner one has its EUR value
            // zeroed).
            transactions[paired->second.index] = tx;
            unpaired.erase(paired);
        } else {
            unpaired.emplace(key, Unpaired{walletId, transactions.size()});
            transactions.push_back(tx);
        }
        ++restored;
    }

    for (auto &[exported, group]: groups) {
        if (group.inBucket) continue;
        (group.card ? cardTransactions : transactions).push_back(group.first);
    }

    hasTxData = !transactions.empty();
    hasCardTxData = !cardTransactions.empty();
    currencies.clear();
    for (const auto &entry: wallets) currencies.push_back(entry.first);
    cardTxTypes.clear();
    for (const auto &entry: cardWallets) cardTxTypes.push_back(entry.first);
    currentMode = Mode::OwnExport;
    restoredBase_ = true;
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);
    failedLines = failed;
    isReadyFlag = true;
    FileLog::i("TransactionManager",
               "Restored " + std::to_string(restored) + " row(s) from the app's own export (v" +
                       (v3 ? "3" : v2 ? "2" : "1") + "), " + std::to_string(failed) + " line(s) failed");
    return restored;
}

size_t TransactionManager::importTradeRepublic(const std::vector<std::string> &lines) {
    std::lock_guard<std::mutex> lock(mutex);
    const TrStatement::Statement st = TrStatement::parseStatement(lines);
    failedLines = st.failed;
    if (st.rows.empty()) return 0;

    // Duplicates are rows an EARLIER file booked (overlapping statements);
    // identical rows inside this statement are separate rows.
    const auto before = appendCryptoKeys_;
    auto make = [](const std::tm &date, const std::string &currency, long double amount, long double spent,
                   const std::string &kind, const std::string &description) {
        TransactionStruct s;
        s.transactionId = BaseTransaction::getTxIdCounter();
        BaseTransaction::setTxIdCounter(s.transactionId + 1);
        s.transactionDate = date;
        s.currencyType = currency;
        s.amount = amount;
        s.nativeAmount = spent;
        s.transactionTypeString = kind;
        s.transactionType = ttConverter(kind);
        s.description = description;
        s.notes = "EUR";
        BaseTransaction tx;
        tx.fromTransactionStruct(s);
        return tx;
    };

    std::vector<TrStatement::Row> rows = st.rows;
    if (std::fabs(st.opening) > 0.005) {
        TrStatement::Row opening;
        opening.date = rows.front().date;
        opening.type = "Opening balance";
        opening.description = "Trade Republic opening balance";
        opening.amount = st.opening;
        rows.insert(rows.begin(), opening);
    }

    size_t booked = 0;
    size_t duplicates = 0;
    // Private-market orders (an ELTIF) carry no ISIN or quantity: they wait
    // here until a sale of more than the statement holds names the asset.
    std::vector<const TrStatement::Row *> privateOrders;
    std::map<std::string, double> held;
    for (const auto &row: rows) {
        const std::string kind = "Trade Republic " + row.type;
        // Money put in or taken out moves "money spent"; earnings
        // (interest, dividends, bonuses) do not.
        const bool earning = row.type == "Zinsen" || row.type == "Ertrag" || row.type == "Bonus";
        BaseTransaction cash = make(row.date, "EUR", row.amount, earning ? 0.0 : row.amount, kind, row.description);
        if (before.count(appendKeyOf(cash, restoredBase_)) > 0) {
            ++duplicates;
            continue;
        }
        getOrCreateWallet(wallets, "EUR").addTransaction(cash);
        transactions.push_back(cash);
        appendCryptoKeys_.insert(appendKeyOf(cash, restoredBase_));
        ++booked;

        if (row.type == "Kartentransaktion") {
            BaseTransaction card = make(row.date, "EUR", row.amount, row.amount, "Trade Republic", row.description);
            getOrCreateWallet(cardWallets, "Trade Republic").addTransaction(card);
            cardTransactions.push_back(card);
            appendCardKeys_.insert(appendKeyOf(card, restoredBase_));
            hasCardTxData = true;
            continue;
        }

        TrStatement::Trade trade;
        if (row.type == "Handel" && row.amount < 0 && row.description.rfind("Private Markets", 0) == 0) {
            privateOrders.push_back(&row);
            continue;
        }
        if (row.type != "Handel" || !TrStatement::parseTrade(row.description, trade)) {
            // Only the cash leg was booked: name the row, so a missing
            // position can be traced to the statement line that carried it.
            if (row.type != "Ertrag" && row.type != "Steuern" && TrStatement::mentionsIsin(row.description))
                FileLog::w("TransactionManager", "Trade Republic row with an ISIN booked as cash only: " +
                                                 row.type + " | " + row.description.substr(0, 120));
            continue;
        }
        const double value = std::fabs(row.amount);
        // A coin books into its coin wallet, a security into a wallet of its
        // ISIN: every trade keeps its own date (the charts and returns read
        // the per-day quantity from the wallet ledger).
        const std::string crypto = TrStatement::cryptoSymbolOf(trade.isin);
        const std::string asset = crypto.empty() ? trade.isin : crypto;
        if (!trade.buy && held[asset] + 1e-9 < trade.quantity && !privateOrders.empty()) {
            // The sale names what the private-market orders bought: book
            // them as its buy, dated at the first order, at their summed cost.
            double cost = 0;
            for (const auto *order: privateOrders) cost += std::fabs(order->amount);
            const double quantity = trade.quantity - std::max(0.0, held[asset]);
            BaseTransaction buy = make(privateOrders.front()->date, asset, quantity, cost, "crypto_purchase",
                                       privateOrders.front()->description + " " + trade.isin + " " + trade.name);
            getOrCreateWallet(wallets, asset).addTransaction(buy);
            transactions.push_back(buy);
            held[asset] += quantity;
            privateOrders.clear();
        }
        held[asset] += trade.buy ? trade.quantity : -trade.quantity;
        BaseTransaction tx = trade.buy
                ? make(row.date, asset, trade.quantity, value, "crypto_purchase", row.description)
                : make(row.date, asset, -trade.quantity, -value, "crypto_viban_exchange", row.description);
        if (!trade.buy) {
            TransactionStruct s = tx.getTransactionStruct();
            s.toCurrencyType = "EUR";
            s.toAmount = value;
            tx.fromTransactionStruct(s);
        }
        getOrCreateWallet(wallets, asset).addTransaction(tx);
        transactions.push_back(tx);
        if (std::find(currencies.begin(), currencies.end(), asset) == currencies.end()) currencies.push_back(asset);
    }

    hasTxData = hasTxData || booked > 0;
    if (std::find(currencies.begin(), currencies.end(), "EUR") == currencies.end()) currencies.push_back("EUR");
    if (hasCardTxData && std::find(cardTxTypes.begin(), cardTxTypes.end(), "Trade Republic") == cardTxTypes.end())
        cardTxTypes.push_back("Trade Republic");
    appendedDuplicateSkips_ += duplicates;
    isReadyFlag = true;
    FileLog::i("TransactionManager", "Trade Republic statement: " + std::to_string(booked) + " row(s) booked, " +
                                             std::to_string(duplicates) + " already booked, " +
                                             std::to_string(st.failed) + " unreadable");
    return booked;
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

std::vector<std::string> TransactionManager::getMoneySpentSeries() const {
    std::map<std::string, long double> months;
    for (const auto &entry: wallets) {
        // Same rule as WalletsBalance::fillFromWalletBalanceMap: the inner
        // fiat (EUR) wallet balances the fiat side of trades but is not
        // part of the "money spent" card total.
        if (entry.first == "EUR") continue;
        for (const auto &tx: entry.second.getTransactions()) {
            const auto &date = tx.getTransactionData().transactionDate;
            if (date.tm_year <= 0) continue;
            std::ostringstream key;
            key << (date.tm_year + 1900) << '-'
                << std::setw(2) << std::setfill('0') << (date.tm_mon + 1);
            months[key.str()] += tx.getNativeAmount();
        }
    }
    std::vector<std::string> out;
    out.reserve(months.size());
    for (const auto &month: months) {
        out.push_back(month.first + ";" + std::to_string(static_cast<double>(month.second)));
    }
    return out;
}

namespace {
//! Date key "YYYY-MM-DD", lexicographically chronological.
std::string dayKey(const std::tm &date) {
    std::ostringstream key;
    key << (date.tm_year + 1900) << '-'
        << std::setw(2) << std::setfill('0') << (date.tm_mon + 1) << '-'
        << std::setw(2) << (date.tm_mday);
    return key.str();
}

bool tmBefore(const std::tm &a, const std::tm &b) {
    if (a.tm_year != b.tm_year) return a.tm_year < b.tm_year;
    if (a.tm_mon != b.tm_mon) return a.tm_mon < b.tm_mon;
    if (a.tm_mday != b.tm_mday) return a.tm_mday < b.tm_mday;
    if (a.tm_hour != b.tm_hour) return a.tm_hour < b.tm_hour;
    if (a.tm_min != b.tm_min) return a.tm_min < b.tm_min;
    return a.tm_sec < b.tm_sec;
}

std::string dailyValue(double v) {
    // A sale of the whole position leaves a float residue whose sign
    // depends on the summation order: below the printed precision it is 0.
    if (std::fabs(v) < 5e-7) v = 0.0;
    return std::to_string(v);
}

//! One active day of the inner-wallet replay: the spent flow and the
//! per-currency balance/bonus deltas applied on that calendar day.
struct DayState {
    long double spentFlow = 0.0L;
    std::map<std::string, long double> balanceDelta;
    std::map<std::string, long double> bonusDelta;
};

//! Fixed-slot key for sub-daily series: "YYYY-MM-DD HH:MM" (UTC) of the
//! slot START, the epoch of the transaction floored to [windowSeconds].
//! The fields of [date] are UTC wall-clock parts (the CSV timestamps are
//! UTC; stringToTm fills them verbatim), so timegm is the exact inverse
//! of those parts - no local-timezone conversion anywhere.
//! "YYYY-MM-DD HH:MM" (UTC) of the window STARTING at [startEpoch].
//! Both key producers share this writer (the tx-time path floors the
//! transaction epoch, the fromEpoch path is grid-aligned by contract).
std::string windowKeyFromEpoch(long long startEpoch) {
    const time_t startSec = static_cast<time_t>(startEpoch);
    const struct tm startUtc = *gmtime(&startSec);
    std::ostringstream key;
    key << (startUtc.tm_year + 1900) << '-'
        << std::setw(2) << std::setfill('0') << (startUtc.tm_mon + 1) << '-'
        << std::setw(2) << (startUtc.tm_mday) << ' '
        << std::setw(2) << startUtc.tm_hour << ':'
        << std::setw(2) << startUtc.tm_min;
    return key.str();
}

std::string windowKey(const std::tm &date, int windowSeconds) {
    std::tm utc = date; // timegm must not mutate the caller's struct
    const time_t epoch = timegm(&utc);
    if (epoch < 0) return dayKey(date); // no usable time - fall back to the day
    const long long start = (static_cast<long long>(epoch) / windowSeconds) * windowSeconds;
    return windowKeyFromEpoch(start);
}

//! Replay the per-wallet ledgers of the INNER wallets chronologically
//! into one state per key (day or fixed slot). A std::map over the keys
//! iterates chronologically (both key formats sort time-ordered).
//! Scope split (both sides documented on the header): by default the
//! inner fiat (EUR) wallet is EXCLUDED - the same scope as
//! WalletsBalance::fillFromWalletBalanceMap, the money-spent / asset-card
//! / 4-line total family. [includeEur] = true makes the EUR cash buffer a
//! first-class line (the per-wallet series family) so its daily state can
//! reach consumers that track the buffer-inclusive asset basis.
std::map<std::string, DayState> buildWindowState(
        const std::map<std::string, Wallet> &wallets,
        const std::function<std::string(const std::tm &)> &keyFn,
        bool includeEur = false, const std::set<std::string> *only = nullptr) {
    std::map<std::string, DayState> days;
    for (const auto &entry: wallets) {
        if (only && only->count(entry.first) == 0) continue;
        // The default keeps the pinned inner-wallet scope (the fiat buffer
        // excluded); only the per-wallet family opts the buffer in.
        if (entry.first == "EUR" && !includeEur) continue;
        const std::vector<LedgerDelta> ledger = entry.second.getLedger();
        const auto &txs = entry.second.getTransactions();
        if (ledger.size() != txs.size()) {
            FileLog::w("TransactionManager:buildWindowState",
                       "Ledger out of sync for wallet " + entry.first +
                       " (" + std::to_string(ledger.size()) + " vs " +
                       std::to_string(txs.size()) + ")");
            continue;
        }
        // Stable sort by transaction date: the file order must not decide
        // the running balance within a bucket.
        std::vector<size_t> order(txs.size());
        for (size_t i = 0; i < order.size(); i++) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return tmBefore(txs[a].getTransactionData().transactionDate,
                            txs[b].getTransactionData().transactionDate);
        });
        for (size_t index: order) {
            const auto &date = txs[index].getTransactionData().transactionDate;
            if (date.tm_year <= 0) continue; // no usable date
            const auto &delta = ledger[index];
            DayState &day = days[keyFn(date)];
            day.spentFlow += delta.spent;
            day.balanceDelta[entry.first] += delta.balance;
            day.bonusDelta[entry.first] += delta.bonus;
        }
    }
    return days;
}

std::map<std::string, DayState> buildDailyState(
        const std::map<std::string, Wallet> &wallets, bool includeEur = false,
        const std::set<std::string> *only = nullptr) {
    return buildWindowState(wallets, &dayKey, includeEur, only);
}

std::map<std::string, DayState> buildWindowState(
        const std::map<std::string, Wallet> &wallets, int windowSeconds,
        bool includeEur = false, const std::set<std::string> *only = nullptr) {
    return buildWindowState(wallets,
                            [windowSeconds](const std::tm &d) { return windowKey(d, windowSeconds); },
                            includeEur, only);
}

//! Epoch seconds of a "YYYY-MM-DD HH:MM" window key (UTC parts).
long long epochOfWindowKey(const std::string &key) {
    std::tm parts = {};
    std::istringstream ss(key);
    ss >> std::get_time(&parts, "%Y-%m-%d %H:%M");
    if (ss.fail()) return -1;
    return static_cast<long long>(timegm(&parts));
}
} // namespace

std::vector<std::string> TransactionManager::getDailySeries() const {
    const std::map<std::string, DayState> days = buildDailyState(wallets);

    // Carry the running totals over the days and emit the four series.
    std::vector<std::string> rows;
    std::map<std::string, long double> runningBalance;
    std::map<std::string, long double> runningBonus;
    long double spentSoFar = 0.0L;
    for (const auto &pair: days) {
        const std::string &key = pair.first;
        const DayState &day = pair.second;
        for (const auto &delta: day.balanceDelta) runningBalance[delta.first] += delta.second;
        for (const auto &delta: day.bonusDelta) runningBonus[delta.first] += delta.second;
        spentSoFar += day.spentFlow;

        double value = 0.0; // current prices, same source as the asset card
        for (const auto &bal: runningBalance)
            value += static_cast<double>(bal.second) * assetValue.getPrice(bal.first);
        double bonusValue = 0.0;
        for (const auto &bal: runningBonus)
            bonusValue += static_cast<double>(bal.second) * assetValue.getPrice(bal.first);

        rows.push_back("spent;" + key + ";" + dailyValue(static_cast<double>(day.spentFlow)));
        rows.push_back("value;" + key + ";" + dailyValue(value));
        rows.push_back("pl;" + key + ";"
                       + dailyValue(value - static_cast<double>(spentSoFar)));
        rows.push_back("bonus;" + key + ";" + dailyValue(bonusValue));
    }
    return rows;
}

std::vector<std::string> TransactionManager::getDailyWalletSeries() const {
    // Buffer-inclusive scope: the EUR wallet's daily state is a first-
    // class line here (the 4-line total above keeps the crypto-only scope).
    const std::map<std::string, DayState> days = buildDailyState(wallets, /*includeEur=*/true);
    std::vector<std::string> rows;
    std::map<std::string, long double> runningBalance;
    std::map<std::string, long double> runningBonus;
    for (const auto &pair: days) {
        const DayState &day = pair.second;
        // Currencies touched on this day (std::set: stable per-day order)
        std::set<std::string> touched;
        for (const auto &d: day.balanceDelta) touched.insert(d.first);
        for (const auto &d: day.bonusDelta) touched.insert(d.first);
        for (const auto &cur: touched) {
            const long double balDelta = day.balanceDelta.count(cur)
                    ? day.balanceDelta.at(cur) : 0.0L;
            const long double bonusDelta = day.bonusDelta.count(cur)
                    ? day.bonusDelta.at(cur) : 0.0L;
            if (balDelta == 0.0L && bonusDelta == 0.0L) continue; // no change
            runningBalance[cur] += balDelta;
            runningBonus[cur] += bonusDelta;
            // Running TOKEN amounts (unpriced): the consumer values each
            // point with the prices valid at its time (the daily series
            // above is priced with the current prices only).
            rows.push_back(cur + ";" + pair.first + ";"
                            + dailyValue(static_cast<double>(runningBalance[cur])) + ";"
                            + dailyValue(static_cast<double>(runningBonus[cur])));
        }
    }
    return rows;
}

std::vector<std::string> TransactionManager::getSpentSeriesOf(
        const std::set<std::string> &currencies, int windowSeconds) const {
    if (windowSeconds < 0) return {};
    const auto keys = windowSeconds == 0 ? buildDailyState(wallets, false, &currencies)
                                         : buildWindowState(wallets, windowSeconds, false, &currencies);
    std::vector<std::string> rows;
    for (const auto &pair: keys) {
        if (pair.second.spentFlow == 0.0L) continue; // no change
        rows.push_back(pair.first + ";" + dailyValue(static_cast<double>(pair.second.spentFlow)));
    }
    return rows;
}

std::vector<std::string> TransactionManager::getSubDailySpentSeries(
        int windowSeconds, long long fromEpoch) const {
    if (windowSeconds <= 0) return {};
    const auto windows = buildWindowState(wallets, windowSeconds);
    std::vector<std::string> rows;
    for (const auto &pair: windows) {
        if (pair.second.spentFlow == 0.0L) continue; // no change
        if (fromEpoch > 0 && epochOfWindowKey(pair.first) < fromEpoch) continue;
        rows.push_back(pair.first + ";" + dailyValue(static_cast<double>(pair.second.spentFlow)));
    }
    return rows;
}

//! One line per currency with a non-zero running position: the state
//! BEFORE the cut slot's own deltas, at the fromEpoch slot key. A limited
//! window needs this opening, because the changed-slot emission carries
//! running values, not deltas - without the opening a position held before
//! the window would be unrecoverable (the chart frames end at "now" for
//! every export, fresh or stale). Zero positions are not carried.
static void emitSubDailyOpeningState(
        const std::map<std::string, long double> &runningBalance,
        const std::map<std::string, long double> &runningBonus,
        const std::string &key,
        std::vector<std::string> &rows) {
    std::set<std::string> held; // stable alphabetical order
    for (const auto &d: runningBalance) held.insert(d.first);
    for (const auto &d: runningBonus) held.insert(d.first);
    for (const auto &cur: held) {
        const long double balance = runningBalance.count(cur) ? runningBalance.at(cur) : 0.0L;
        const long double bonus = runningBonus.count(cur) ? runningBonus.at(cur) : 0.0L;
        if (balance == 0.0L && bonus == 0.0L) continue;
        rows.push_back(cur + ";" + key + ";"
                        + dailyValue(static_cast<double>(balance)) + ";"
                        + dailyValue(static_cast<double>(bonus)));
    }
}

std::vector<std::string> TransactionManager::getSubDailyWalletSeries(
        int windowSeconds, long long fromEpoch) const {
    if (windowSeconds <= 0) return {};
    // Buffer-inclusive scope (the daily sibling above), incl. the
    // opening state of a limited window (it carries the EUR position).
    const auto windows = buildWindowState(wallets, windowSeconds, /*includeEur=*/true);
    std::vector<std::string> rows;
    std::map<std::string, long double> runningBalance;
    std::map<std::string, long double> runningBonus;
    bool openingEmitted = false;
    for (const auto &pair: windows) {
        // Skip emission (NOT accumulation): earlier slots still feed the
        // running totals, so the first EMITTED row carries the full state.
        const bool emit = fromEpoch <= 0 || epochOfWindowKey(pair.first) >= fromEpoch;
        if (!emit) {
            for (const auto &d: pair.second.balanceDelta) runningBalance[d.first] += d.second;
            for (const auto &d: pair.second.bonusDelta) runningBonus[d.first] += d.second;
            continue;
        }
        // The limited window opens with the state inherited from before the
        // cut, at the fromEpoch slot key itself (grid-aligned by contract -
        // the caller floors it), so a position carried in from before the
        // window stays visible even when no in-window slot matches it.
        if (fromEpoch > 0 && !openingEmitted) {
            openingEmitted = true;
            emitSubDailyOpeningState(runningBalance, runningBonus,
                                     windowKeyFromEpoch(fromEpoch), rows);
        }
        // Currencies touched in this slot (std::set: stable per-slot order)
        std::set<std::string> touched;
        for (const auto &d: pair.second.balanceDelta) touched.insert(d.first);
        for (const auto &d: pair.second.bonusDelta) touched.insert(d.first);
        for (const auto &cur: touched) {
            const long double balDelta = pair.second.balanceDelta.count(cur)
                    ? pair.second.balanceDelta.at(cur) : 0.0L;
            const long double bonusDelta = pair.second.bonusDelta.count(cur)
                    ? pair.second.bonusDelta.at(cur) : 0.0L;
            if (balDelta == 0.0L && bonusDelta == 0.0L) continue; // no change
            runningBalance[cur] += balDelta;
            runningBonus[cur] += bonusDelta;
            rows.push_back(cur + ";" + pair.first + ";"
                            + dailyValue(static_cast<double>(runningBalance[cur])) + ";"
                            + dailyValue(static_cast<double>(runningBonus[cur])));
        }
    }
    // Fully stale export: no slot at or after the cut, the opening state
    // stands alone (the caller carries it flat across the whole window).
    if (fromEpoch > 0 && !openingEmitted) {
        emitSubDailyOpeningState(runningBalance, runningBonus,
                                 windowKeyFromEpoch(fromEpoch), rows);
    }
    return rows;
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

TransactionManager::AppendKey TransactionManager::appendKeyOf(const BaseTransaction &tx, bool exportPrecision) {
    const TransactionData d = tx.getTransactionData();
    AppendKey k;
    const std::tm &t = d.transactionDate;
    k.time = (((((static_cast<long long>(t.tm_year) * 12) + t.tm_mon) * 31 + t.tm_mday) * 24
               + t.tm_hour) * 60 + t.tm_min) * 60 + (exportPrecision ? 0 : t.tm_sec);
    k.description = d.description;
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

size_t TransactionManager::removeTransactionsByHashPrefix(const std::string &prefix) {
    std::lock_guard<std::mutex> lock(mutex);
    auto matches = [&](const BaseTransaction &tx) {
        return tx.getTransactionHash().compare(0, prefix.size(), prefix) == 0;
    };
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
    FileLog::i("TransactionManager", "Removed " + std::to_string(removed) + " row(s) with hash prefix " + prefix);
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

    for (auto &[name, w]: cardWallets) {
        size_t spacePos = modifiedTT.find_first_of(' ');

        if (spacePos != std::string::npos) {
            std::string prefix = modifiedTT.substr(0, spacePos);
            if (w.getCurrencyType().find(prefix) != std::string::npos) {
                w.setCurrencyType(prefix);
                checkCardTxTypes(modifiedTT, prefix);
                return &w;
            }
        } else if (w.getCurrencyType().find(modifiedTT) != std::string::npos) {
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


bool TransactionManager::saveData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Saving data to dir: " + dirPath);
    saveDir_ = dirPath;   // the sheet auto-save target of later mutations

    std::vector<WalletStruct> walletStructVector;
    for (auto &[name, wallet]: wallets) {
        walletStructVector.push_back(*wallet.getWalletStruct());
    }
    for (auto &[name, wallet]: outWallets) {
        walletStructVector.push_back(*wallet.getWalletStruct());
    }
    std::vector<WalletStruct> cardWalletStructVector;
    for (auto &[name, wallet]: cardWallets) {
        cardWalletStructVector.push_back(*wallet.getWalletStruct());
    }

    auto state = getTransactionManagerState();
    state.restoredBase = restoredBase_;
    auto collectUnbooked = [](const std::vector<BaseTransaction> &bucket,
                              std::initializer_list<const std::map<std::string, Wallet> *> stores,
                              std::vector<TransactionStruct> &out) {
        std::unordered_set<int> booked;
        for (const auto *store: stores)
            for (const auto &[key, wallet]: *store)
                for (const auto &tx: wallet.getTransactions()) booked.insert(tx.getTransactionId());
        for (const auto &tx: bucket) {
            if (booked.count(tx.getTransactionId()) == 0) {
                BaseTransaction row = tx;
                out.push_back(row.getTransactionStruct());
            }
        }
    };
    collectUnbooked(transactions, {&wallets, &outWallets}, state.unbookedTransactions);
    collectUnbooked(cardTransactions, {&cardWallets}, state.unbookedCardTransactions);

    // The save layout writes <dirPath> + "wallets" | "cardWallets" | "state",
    // so the directory (with a trailing slash) must exist. Creating it here
    // (instead of relying on the caller) keeps every platform - including
    // Android, where the directory is never created otherwise - working.
    std::error_code ec;
    std::filesystem::create_directories(dirPath, ec);
    if (ec) {
        FileLog::e("TransactionManager", "Could not create save dir " + dirPath + ": " + ec.message());
        return false;
    }

    const bool ok = BinaryUtil::writeWalletStore(dirPath + "wallets", walletStructVector) &&
                    BinaryUtil::writeWalletStore(dirPath + "cardWallets", cardWalletStructVector) &&
                    BinaryUtil::writeStateFile(dirPath + "state", state);
    if (!ok) {
        FileLog::e("TransactionManager", "Saving data failed");
        return false;
    }
    if (upgradedLegacy_) {
        FileLog::i("TransactionManager",
                   "Legacy save files upgraded to format v" +
                           std::to_string(BinaryUtil::kVersionCurrent));
        upgradedLegacy_ = false;
    }
    FileLog::i("TransactionManager", "Finished saving data");
    return true;
}

void TransactionManager::loadData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Loading data from dir: " + dirPath);
    saveDir_ = dirPath;   // a loaded store becomes the auto-save target
    clearAll();           // resets import state; the sheet transport survives it
    upgradedLegacy_ = false;

    std::vector<WalletStruct> walletStructVector;
    std::vector<WalletStruct> cardWalletStructVector;
    TransactionManagerState state;

    // v3/v4 files are read as-is (the record layout follows each file's
    // own version byte); legacy v2 files (same long double ABI) are
    // converted, and any pre-v4 store is re-saved in v4 on the next store.
    const int stateVersion = BinaryUtil::readStateFile(dirPath + "state", state);
    const int walletVersion = BinaryUtil::readWalletStore(dirPath + "wallets", walletStructVector);
    const int cardVersion = BinaryUtil::readWalletStore(dirPath + "cardWallets", cardWalletStructVector);

    // A healthy store has ALL THREE files read clean (saveData writes the
    // set atomically). Any other combination - a file missing, or a
    // MID-RECORD failure (the reader returns 0 + an error log) - is an
    // inconsistent store: treat it as absent instead of loading a
    // half-state. The app's guarded re-import is the recovery (Room
    // fallback + the fast-start re-parse).
    if (stateVersion == 0 || walletVersion == 0 || cardVersion == 0) {
        if (stateVersion > 0 || walletVersion > 0 || cardVersion > 0) {
            FileLog::e("TransactionManager",
                       "Save store inconsistent (versions state/wallets/cardWallets: " +
                       std::to_string(stateVersion) + "/" + std::to_string(walletVersion) +
                       "/" + std::to_string(cardVersion) + "); treating the store as absent");
        }
        setTransactionManagerState(TransactionManagerState());
        FileLog::i("TransactionManager", "No usable save store; continuing with empty state");
        return;
    }

    upgradedLegacy_ = stateVersion < BinaryUtil::kVersionCurrent ||
                      walletVersion < BinaryUtil::kVersionCurrent ||
                      cardVersion < BinaryUtil::kVersionCurrent;

    setTransactionManagerState(state);
    restoredBase_ = state.restoredBase;

    if (hasTxData) {
        // One row can sit in two wallets (a transfer in the inner and the
        // outside wallet, an exchange in both currencies): the bucket keeps
        // it once. The later copy wins - the outside wallets are stored
        // after the inner ones, and their copy is the row as parsed (the
        // inner copy of a transfer has its EUR value zeroed).
        std::unordered_map<int, size_t> indexById;
        for (auto &walletStruct: walletStructVector) {
            Wallet wallet;
            wallet.setWalletData(walletStruct);
            if (!wallet.getIsOutWallet())
                wallets.insert(std::pair<std::string, Wallet>(walletStruct.currencyType, wallet));
            else
                outWallets.insert(
                        std::pair<std::string, Wallet>(walletStruct.currencyType, wallet));

            for (auto &tx: wallet.getTransactions()) {
                auto [it, fresh] = indexById.emplace(tx.getTransactionId(), transactions.size());
                if (fresh) {
                    transactions.push_back(tx);
                } else {
                    transactions[it->second] = tx;
                }
            }
        }
    }

    if (hasCardTxData)
        for (auto &walletStruct: cardWalletStructVector) {
            Wallet wallet;
            wallet.setWalletData(walletStruct);
            cardWallets.insert(std::pair<std::string, Wallet>(walletStruct.currencyType, wallet));
            auto txs = wallet.getTransactions();
            cardTransactions.insert(cardTransactions.end(), txs.begin(), txs.end());
        }

    // Rows no wallet books (lockups, Earn program events, card types
    // without a wallet) exist only in the bucket; the state file keeps
    // them so the lists and the export do not lose them on a load.
    auto restoreUnbooked = [](std::vector<BaseTransaction> &bucket,
                              const std::vector<TransactionStruct> &rows) {
        for (const auto &row: rows) {
            BaseTransaction tx;
            tx.fromTransactionStruct(row);
            bucket.push_back(tx);
        }
    };
    if (hasTxData) restoreUnbooked(transactions, state.unbookedTransactions);
    if (hasCardTxData) restoreUnbooked(cardTransactions, state.unbookedCardTransactions);

    // Multi-file append contract: the restored rows ARE the seen keys, so an
    // append after a restore dedups against the restored content (this also
    // covers the v2 -> v3 upgrade path, which goes through the same load).
    registerAppendKeys(false, transactions);
    registerAppendKeys(true, cardTransactions);

    rebuildLedgers();

    FileLog::i("TransactionManager", "Finished loading data");
}

TransactionManagerState TransactionManager::getTransactionManagerState() {
    TransactionManagerState state;
    state.hasCardTxData = hasCardTxData;
    state.hasTxData = hasTxData;
    state.isReadyFlag = isReadyFlag;
    state.txIdCounter = BaseTransaction::getTxIdCounter();
    state.walletIdCounter = Wallet::getWalletIdCounter();
    state.currencies = currencies;
    state.cardTxTypes = cardTxTypes;
    state.balanceSheetText = balanceSheetText_;
    return state;
}

void TransactionManager::setBalanceSheetText(const std::string &text) {
    std::lock_guard<std::mutex> lock(mutex);
    balanceSheetText_ = text;
}

std::string TransactionManager::getBalanceSheetText() const {
    std::lock_guard<std::mutex> lock(mutex);
    return balanceSheetText_;
}

std::string TransactionManager::getSaveDir() const {
    std::lock_guard<std::mutex> lock(mutex);
    return saveDir_;
}

void TransactionManager::setTransactionManagerState(const TransactionManagerState &state) {
    BaseTransaction::setTxIdCounter(state.txIdCounter);
    Wallet::setWalletIdCounter(state.walletIdCounter);
    hasCardTxData = state.hasCardTxData;
    hasTxData = state.hasTxData;
    isReadyFlag = state.isReadyFlag;
    currencies = state.currencies;
    cardTxTypes = state.cardTxTypes;
    balanceSheetText_ = state.balanceSheetText;
}

bool TransactionManager::checkSavedData(const std::string &dirPath) {
    std::lock_guard<std::mutex> lock(mutex);
    // Must use the same dirPath prefix that saveData/loadData write to.
    return checkIfFileExists(dirPath + "wallets") &&
           checkIfFileExists(dirPath + "cardWallets") &&
           checkIfFileExists(dirPath + "state");
}

bool TransactionManager::checkIfFileExists(const std::string &file) {
    std::ifstream f(file);
    return f.good();
}

void TransactionManager::clearAll() {
    FileLog::i("TransactionManager", "Clearing all data");
    // Deliberately NOT touched here: balanceSheetText_ (the user-owned
    // sheet - the restore sequence runs through this reset and must not
    // wipe it) and saveDir_ (the auto-save target of the live store).
    hasTxData = false;
    hasCardTxData = false;

    transactions.clear();
    cardTransactions.clear();
    appendCryptoKeys_.clear();
    appendCardKeys_.clear();
    appendedDuplicateSkips_ = 0;
    restoredBase_ = false;
    wallets.clear();
    outWallets.clear();
    cardWallets.clear();
    currencies.clear();
    cardTxTypes.clear();
    isReadyFlag = false;
    walletBalanceMap.clear();
    cardWalletBalanceMap.clear();
    walletsBalance.reset();
    cardWalletsBalance.reset();

    FileLog::i("TransactionManager", "Cleared all data");
}

void TransactionManager::setWalletData(const std::vector<WalletData> &_wallets) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting wallet data");
    for (auto &walletData: _wallets) {
        Wallet wallet;
        wallet.setWalletData(walletData.getWalletStruct());
        if (!wallet.getIsOutWallet())
            wallets.insert(std::pair<std::string, Wallet>(walletData.currencyType, wallet));
        else outWallets.insert(std::pair<std::string, Wallet>(walletData.currencyType, wallet));

        auto txs = wallet.getTransactions();
        transactions.insert(transactions.end(), txs.begin(), txs.end());
    }
    rebuildLedgers();
}

void TransactionManager::setCardWalletData(const std::vector<WalletData> &_cardWallets) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting card wallet data");
    for (auto &walletData: _cardWallets) {
        Wallet wallet;
        wallet.setWalletData(walletData.getWalletStruct());
        cardWallets.insert(std::pair<std::string, Wallet>(walletData.currencyType, wallet));
        auto txs = wallet.getTransactions();
        cardTransactions.insert(cardTransactions.end(), txs.begin(), txs.end());
    }
    rebuildLedgers();
}

void TransactionManager::setTransactionData(const std::vector<TransactionData> &txData) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting transaction data");
    for (auto &tx: txData) {
        BaseTransaction transaction;
        transaction.setTransactionData(tx.getTransactionStruct());
        transactions.push_back(transaction);
    }
}

void TransactionManager::setCardTransactionData(const std::vector<TransactionData> &txData) {
    std::lock_guard<std::mutex> lock(mutex);
    FileLog::i("TransactionManager", "Setting card transaction data");
    for (auto &tx: txData) {
        BaseTransaction transaction;
        transaction.setTransactionData(tx.getTransactionStruct());
        cardTransactions.push_back(transaction);
    }
}

// Unlocked helper: DataHolder serializes all TransactionManager access,
// and the TM mutex is already held by several TM methods, so locking
// again here would deadlock.
void TransactionManager::checkTransactionManagerState() {
    if (!wallets.empty() || !outWallets.empty() || !transactions.empty()) {
        hasTxData = true;
    }
    if (!cardWallets.empty() || !cardTransactions.empty()) {
        hasCardTxData = true;
    }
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
