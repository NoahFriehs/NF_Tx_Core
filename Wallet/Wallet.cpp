
#include "Wallet.h"
#include "../RowSource.h"
#include "../TradeRepublic.h"
#include "../FileLog.h"

#include <utility>
#include <memory>
#include <algorithm>
#include <cmath>


Wallet::Wallet() {
    walletId = walletIdCounter.fetch_add(1);
}

Wallet::~Wallet() = default;

Wallet::Wallet(std::string currencyType) : Wallet() {
    FileLog::v("Wallet", "Creating wallet with currency type: " + currencyType);
    this->currencyType = std::move(currencyType);
}

void Wallet::setWalletIdCounter(int counter) {
    // Forward-only: raising the counter is allowed, resetting it would re-use
    // wallet ids. Use a CAS loop so concurrent initializers do not lose ids.
    int current = walletIdCounter.load();
    while (counter > current &&
           !walletIdCounter.compare_exchange_weak(current, counter)) {
    }
}

int Wallet::getWalletIdCounter() {
    return walletIdCounter.load();
}

void Wallet::setIsOutWallet(bool isOut) {
    isOutsideWallet = isOut;
}

bool Wallet::addTransaction(BaseTransaction &transaction) {
    transaction.setWalletId(walletId);
    transactions.push_back(transaction);
    if (transaction.isExcludedFromTotals()) {
        // Excluded row (Curve REFUNDED / Declined parity): it stays in the
        // transaction list but applies no totals. The ZERO ledger entry
        // keeps ledger parallel to transactions (removeTransaction and the
        // daily-series size check depend on that) while contributing no
        // flow to the replayed series.
        ledger.push_back({0.0L, 0.0L, 0.0L});
        return true;
    }
    balance += transaction.getAmount();
    moneySpent += transaction.getNativeAmount();
    bonusBalance += transaction.getAmountBonus();
    ledger.push_back({transaction.getAmount(), transaction.getNativeAmount(),
                      transaction.getAmountBonus()});
    return true;
}

int Wallet::getWalletId() const {
    return walletId;
}

bool Wallet::withdraw(BaseTransaction &transaction) {
    transactions.push_back(transaction);
    balance -= transaction.getAmount();
    moneySpent -= transaction.getNativeAmount();
    ledger.push_back({-transaction.getAmount(), -transaction.getNativeAmount(), 0.0L});
    return true;
}

void Wallet::book(BaseTransaction &transaction, const LedgerDelta &delta) {
    transactions.push_back(transaction);
    balance += delta.balance;
    moneySpent += delta.spent;
    bonusBalance += delta.bonus;
    ledger.push_back(delta);
}

std::vector<BaseTransaction> Wallet::getTransactions() const {
    return transactions;
}

long double Wallet::getNativeBalance() const {
    return nativeBalance;
}

long double Wallet::getBonusBalance() const {
    return bonusBalance;
}

long double Wallet::getMoneySpent() const {
    return moneySpent;
}

std::string Wallet::getCurrencyType() const {
    return currencyType;
}

long double Wallet::getBalance() const {
    return balance;
}

void Wallet::addToTransaction(BaseTransaction &transaction) {
    transactions.push_back(transaction);
    balance += transaction.getToAmount();
    moneySpent += transaction.getNativeAmount();
    bonusBalance += transaction.getAmountBonus();
    ledger.push_back({transaction.getToAmount(), transaction.getNativeAmount(),
                      transaction.getAmountBonus()});
}

std::unique_ptr<WalletData> Wallet::getWalletData() const {
    WalletData walletData = {};
    walletData.walletId = walletId;
    walletData.currencyType = currencyType;
    walletData.balance = balance;
    walletData.nativeBalance = nativeBalance;
    walletData.bonusBalance = bonusBalance;
    walletData.moneySpent = moneySpent;
    walletData.isOutsideWallet = isOutsideWallet;
    walletData.notes = notes;
    return std::make_unique<WalletData>(walletData);
}

void Wallet::setCurrencyType(std::string currencyType_) {
    currencyType = std::move(currencyType_);
}

std::unique_ptr<WalletStruct> Wallet::getWalletStruct() {
    auto data = std::make_unique<WalletStruct>();
    data->walletId = walletId;
    for (auto &transaction: transactions) {
        data->transactions.push_back(transaction.getTransactionStruct());
    }
    data->currencyType = currencyType;
    data->balance = balance;
    data->nativeBalance = nativeBalance;
    data->bonusBalance = bonusBalance;
    data->moneySpent = moneySpent;
    data->isOutsideWallet = isOutsideWallet;
    data->notes = notes;
    return data;
}

void Wallet::setWalletData(const WalletStruct &data) {
    walletId = data.walletId;
    transactions.clear();
    for (auto &transactionData: data.transactions) {
        BaseTransaction transaction;
        transaction.fromTransactionStruct(transactionData);
        transactions.push_back(transaction);
    }
    currencyType = data.currencyType;
    balance = data.balance;
    nativeBalance = data.nativeBalance;
    bonusBalance = data.bonusBalance;
    moneySpent = data.moneySpent;
    isOutsideWallet = data.isOutsideWallet;
    notes = data.notes;
}

bool Wallet::getIsOutWallet() const {
    return isOutsideWallet;
}

void Wallet::updateTransaction(BaseTransaction &transaction) {
    int id = transaction.getTransactionId();
    const bool parallel = ledger.size() == transactions.size();
    for (size_t i = 0; i < transactions.size(); i++) {
        BaseTransaction &tx = transactions[i];
        if (tx.getTransactionId() != id) continue;
        // The new EUR value moves the total the way the old one was booked
        // (added, withdrawn, or not counted at all).
        const long double before = tx.getNativeAmount();
        const long double after = transaction.getNativeAmount();
        long double sign = 0.0L;
        if (parallel) {
            if (ledger[i].spent == before) sign = 1.0L;
            else if (ledger[i].spent == -before) sign = -1.0L;
        } else if (isOutsideWallet) {
            sign = -1.0L;
        } else if (!tx.isExcludedFromTotals()) {
            sign = 1.0L;
        }
        moneySpent += sign * (after - before);
        if (parallel) ledger[i].spent += sign * (after - before);
        tx = transaction;
        return;
    }
}

bool Wallet::removeTransaction(BaseTransaction &transaction) {
    int id = transaction.getTransactionId();
    // Plain index scan: erase-remove with a capture referencing the loop
    // element is invalid, and erasing invalidates iterators and references.
    for (size_t i = 0; i < transactions.size(); i++) {
        if (transactions[i].getTransactionId() == id) {
            // Undo what the apply path actually booked (a withdraw booked
            // the negation, an excluded row nothing). A wallet restored
            // from a save has no ledger: there the side decides - an
            // outside wallet only ever withdraws, an inner one adds.
            const bool parallel = ledger.size() == transactions.size();
            const auto &tx = transactions[i];
            LedgerDelta delta;
            if (parallel) {
                delta = ledger[i];
            } else if (isOutsideWallet) {
                delta = {-tx.getAmount(), -tx.getNativeAmount(), 0.0L};
            } else if (!tx.isExcludedFromTotals()) {
                delta = {tx.getAmount(), tx.getNativeAmount(), tx.getAmountBonus()};
            }
            balance -= delta.balance;
            moneySpent -= delta.spent;
            bonusBalance -= delta.bonus;
            transactions.erase(transactions.begin() + static_cast<long>(i));
            if (parallel) ledger.erase(ledger.begin() + static_cast<long>(i));
            return true;
        }
    }
    return false;
}

std::vector<LedgerDelta> Wallet::getLedger() const {
    return ledger;
}

void Wallet::setRowCost(size_t row, long double native, long double bonus) {
    LedgerDelta &delta = ledger[row];
    moneySpent += native - delta.spent;
    bonusBalance += bonus - delta.bonus;
    delta.spent = native;
    delta.bonus = bonus;
    transactions[row].setNativeAmount(native);
    transactions[row].setAmountBonus(bonus);
}

bool Wallet::restoreLedger(std::vector<LedgerDelta> deltas) {
    if (deltas.size() != transactions.size()) return false;
    LedgerDelta sum, gross;
    for (const auto &delta: deltas) {
        gross.balance += std::fabs(delta.balance);
        gross.spent += std::fabs(delta.spent);
        gross.bonus += std::fabs(delta.bonus);
        sum.balance += delta.balance;
        sum.spent += delta.spent;
        sum.bonus += delta.bonus;
    }
    // The saved totals were accumulated (and edited) in another order than
    // this sum, so they agree up to rounding, never exactly. The rounding is
    // that of the amounts that moved, not of what is left of them.
    auto close = [](long double a, long double b, long double moved) {
        const long double scale = std::max({1.0L, std::fabs(a), std::fabs(b), moved});
        return std::fabs(a - b) <= 1e-9L * scale;
    };
    if (!close(sum.balance, balance, gross.balance) || !close(sum.spent, moneySpent, gross.spent) ||
        !close(sum.bonus, bonusBalance, gross.bonus)) {
        return false;
    }
    ledger = std::move(deltas);
    return true;
}

void Wallet::restoreRow(BaseTransaction &transaction, const LedgerDelta &delta, int ownerId) {
    transaction.setWalletId(ownerId >= 0 ? ownerId : walletId);
    transactions.push_back(transaction);
    balance += delta.balance;
    moneySpent += delta.spent;
    bonusBalance += delta.bonus;
    ledger.push_back(delta);
}

void upgradeLegacyRow(BaseTransaction &tx, bool card) {
    if (tx.getSource().empty())
        tx.setSource(guessRowSource(tx.getTransactionHash(), tx.getNotes(), tx.getTransactionTypeString(), card));
    std::tm date = tx.getTransactionData().transactionDate;
    // TR statement rows only: they never hold a time. A flatex note usually
    // holds its execution time, so a stored 12:00 there may be a real trade.
    if (tx.getTransactionHash().rfind(TrStatement::kStatementTag, 0) == 0 && date.tm_hour == 12 && date.tm_min == 0 &&
        date.tm_sec == 0) {
        date.tm_hour = 0;
        tx.setTransactionDate(date);
    }
}

void Wallet::upgradeLegacyRows(bool card) {
    for (auto &tx: transactions) upgradeLegacyRow(tx, card);
}
