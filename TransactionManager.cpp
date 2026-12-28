// TransactionManager: construction, the parse budget, the queries and the
// wallet lookups.

#include <set>
#include <stdexcept>
#include <algorithm>
#include "TransactionManager.h"
#include "FileLog.h"
#include "Util/Util.h"
#include "RowSource.h"
#include <cmath>
#include <map>

TransactionManager::TransactionManager() = default;

TransactionManager::TransactionManager(std::vector<BaseTransaction> &transactions) {
    std::lock_guard<std::mutex> lock(mutex);
    if (transactions.empty()) throw std::invalid_argument("Transactions is empty");

    this->transactions = transactions;
}

TransactionManager::~TransactionManager() = default;

void TransactionManager::processTransactions() {
    std::lock_guard<std::mutex> lock(mutex);
    getCurrenciesFromTxs();
    FileLog::i("TransactionManager", "Found " + std::to_string(currencies.size()) + " currencies");

    createWallets();

    addTransactionsToWallets();
    redrawSwapCosts();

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

template <typename Balance>
static bool isUncoveredCash(const std::string &currency, const Balance &balance) {
    return balance.nativeBalance < 0 && BaseTransaction::isFiatCurrency(currency);
}

double TransactionManager::getTotalValueOfAssetsIncludingBuffer() const {
    // The SAME priced wallet state as walletsBalance, minus the "EUR"
    // skip: the buffer is tracked cash, part of the net worth. A NEGATIVE
    // buffer is cash the export shows spent but never arriving (funded
    // from outside the export) - not a debt, so it counts as 0, in any currency.
    long double sum = 0.0;
    for (const auto &pair: walletBalanceMap) {
        if (isUncoveredCash(pair.first, pair.second)) continue;
        sum += pair.second.nativeBalance;
    }
    return static_cast<double>(sum);
}

std::map<std::string, double> TransactionManager::getWalletValues() const {
    std::map<std::string, double> out;
    for (const auto &[currency, balance]: walletBalanceMap) {
        if (isUncoveredCash(currency, balance)) continue;
        out[currency] = balance.nativeBalance;
    }
    return out;
}

std::set<std::string> TransactionManager::getUnpricedHeld() const {
    std::set<std::string> out;
    for (const auto &[currency, balance]: walletBalanceMap)
        if (currency != "EUR" && std::fabs(static_cast<double>(balance.balance)) > 1e-9 &&
            !(assetValue.getPrice(balance.currencyType) > 0))
            out.insert(currency);
    return out;
}

bool TransactionManager::renameCardWallet(const std::string &from, const std::string &to) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto at = cardWallets.find(from);
    if (at == cardWallets.end() || from == to) return false;
    const bool taken = std::any_of(cardWallets.begin(), cardWallets.end(), [&](const auto &entry) {
        return entry.first == to || (entry.first != from && entry.second.getCurrencyType() == to);
    });
    if (taken) {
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

const WalletBalance *TransactionManager::findBalance(int walletId, const char *caller) const {
    for (const auto *map: {&walletBalanceMap, &cardWalletBalanceMap})
        for (const auto &item: *map)
            if (item.second.walletId == walletId) return &item.second;
    FileLog::w(caller, "No wallet found for id: " + std::to_string(walletId));
    return nullptr;
}

double TransactionManager::getValueOfAssets(int walletId) {
    const WalletBalance *b = findBalance(walletId, "TransactionsManager:getValueOfAssets");
    return b != nullptr ? static_cast<double>(b->nativeBalance) : 0.0;
}

const std::map<std::string, Wallet> & TransactionManager::getWallets() {
    return wallets;
}

const std::map<std::string, Wallet> & TransactionManager::getOutWallets() {
    return outWallets;
}

double TransactionManager::getTotalBonus(int walletId) {
    const WalletBalance *b = findBalance(walletId, "TransactionsManager:getTotalBonus");
    return b != nullptr ? static_cast<double>(b->nativeBonusBalance) : 0.0;
}

double TransactionManager::getMoneySpent(int walletId) {
    const WalletBalance *b = findBalance(walletId, "TransactionsManager:getMoneySpent");
    return b != nullptr ? static_cast<double>(b->moneySpent) : 0.0;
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
    // An account's or a mapped file's wallet carries its own name.
    const auto namedByFile = [](const Wallet &w) {
        const auto &rows = w.transactionsView();
        if (rows.empty()) return false;
        const std::string source = rows.front().getSource();
        return source == RowSourceTag::kBank || source == RowSourceTag::kMapped || source == RowSourceTag::kTradeRepublic;
    };
    for (auto &[name, w]: cardWallets) {
        if (name == "EUR -> EUR" || namedByFile(w)) continue;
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
    if (const auto taken = cardWallets.find(modifiedTT); taken != cardWallets.end() && namedByFile(taken->second))
        modifiedTT += " (card)";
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

bool TransactionManager::isBankWallet(const std::string &cardWalletName) const {
    const auto it = cardWallets.find(cardWalletName);
    if (it == cardWallets.end()) return false;
    const auto &rows = it->second.transactionsView();
    return !rows.empty() && rows.front().getSource() == RowSourceTag::kBank;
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
