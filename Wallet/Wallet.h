
#ifndef NF_TX_CORE_WALLET_H
#define NF_TX_CORE_WALLET_H


#include <vector>
#include <memory>
#include <atomic>
#include "../Transaction/BaseTransaction.h"
#include "WalletStruct.h"

//!
//! What one applied transaction actually did to the wallet's running
//! totals. Recorded alongside the stored transaction (see Wallet::ledger),
//! because the applied delta depends on the apply path (addTransaction /
//! withdraw / addToTransaction) and is not derivable from the stored
//! transaction alone.
struct LedgerDelta {
    long double balance = 0.0; // applied to balance
    long double spent = 0.0;   // applied to moneySpent
    long double bonus = 0.0;   // applied to bonusBalance
};

//! A row of an older save brought up to date: a missing source gets the
//! guessed one (RowSource.h); a Trade Republic statement row loses the
//! 12:00 earlier builds invented (no time is held: midnight).
void upgradeLegacyRow(BaseTransaction &tx, bool card);

class Wallet {
public:
    Wallet();

    explicit Wallet(std::string currencyType);

    ~Wallet();

    //! Set the wallet id counter, forward-only (never resets or throws)
    static void setWalletIdCounter(int counter);

    //! Current wallet id counter
    static int getWalletIdCounter();

    //! Add a transaction to the wallet
    bool addTransaction(BaseTransaction &transaction);

    //! Add a transaction to the wallet to withdraw
    bool withdraw(BaseTransaction &transaction);

    //! Add a transaction with an explicit effect (a row whose sign the
    //! export does not carry the way add/withdraw read it).
    void book(BaseTransaction &transaction, const LedgerDelta &delta);

    void updateTransaction(BaseTransaction &transaction);

    //! Takes one copy of the row out; false = the wallet holds none.
    bool removeTransaction(BaseTransaction &transaction);

    //! Return the wallet transactions (copy)
    std::vector<BaseTransaction> getTransactions() const;

    //! The wallet transactions without a copy; valid until the wallet changes.
    const std::vector<BaseTransaction> &transactionsView() const { return transactions; }

    //! Set is outside wallet
    void setIsOutWallet(bool isOut);

    //! Return the wallet id
    [[nodiscard]]
    int getWalletId() const;

    //! Return the native balance
    long double getNativeBalance() const;

    //! Return the bonus balance
    long double getBonusBalance() const;

    //! Return the money spent
    long double getMoneySpent() const;

    //! Return the balance
    long double getBalance() const;

    //! Return the currency type
    [[nodiscard]] std::string getCurrencyType() const;

    //! Add a to transaction
    void addToTransaction(BaseTransaction &transaction);

    //! The applied deltas, parallel to getTransactions() (same order).
    std::vector<LedgerDelta> getLedger() const;

    //! Whether every row has its applied delta (a wallet restored without
    //! matching rows has none).
    [[nodiscard]] bool hasLedger() const { return ledger.size() == transactions.size(); }
    [[nodiscard]] const LedgerDelta &deltaAt(size_t row) const { return ledger[row]; }

    //! Gives the row at [row], booked by addTransaction, another cost and
    //! reward share; the totals follow. Needs [hasLedger].
    void setRowCost(size_t row, long double native, long double bonus);

    //! What the stored copy [row] stands for (a guess for data that does not say it).
    void setRowRole(size_t row, CopyRole role) { transactions[row].setCopyRole(role); }

    //! The text of the stored copy [row], when its booked row takes another one.
    void setRowDescription(size_t row, const std::string &text) { transactions[row].setDescription(text); }

    //! Installs a ledger rebuilt for a wallet restored from a save (the save
    //! carries no ledger). Accepted only when it is parallel to the
    //! transactions and its deltas sum back to the restored totals;
    //! otherwise the wallet keeps no ledger and false is returned.
    bool restoreLedger(std::vector<LedgerDelta> deltas);

    //! Appends a row restored from the app's own export together with the
    //! delta it applied when it was first booked. [ownerId] = the wallet the
    //! row names when that is another one (an outside copy names its coin's).
    void restoreRow(BaseTransaction &transaction, const LedgerDelta &delta, int ownerId = -1);

    //! Return WalletData
    std::unique_ptr<WalletData> getWalletData() const;

    //! Return WalletStruct (unique ownership, caller owns the result)
    std::unique_ptr<WalletStruct> getWalletStruct();

    //! Fill from WalletStruct
    void setWalletData(const WalletStruct &data);

    //! Set the currency type
    void setCurrencyType(std::string currencyType_);

    //! Return if the wallet is outside
    [[nodiscard]]
    bool getIsOutWallet() const;

    //! Brings every stored row of an older save up to date (upgradeLegacyRow).
    void upgradeLegacyRows(bool card);

private:
    int walletId{};
    std::vector<BaseTransaction> transactions = {};
    std::string currencyType;
    long double balance{};
    long double nativeBalance{};
    long double bonusBalance{};
    long double moneySpent{};
    bool isOutsideWallet{};
    std::string notes;
    std::vector<LedgerDelta> ledger = {}; // parallel to `transactions`

    inline static std::atomic<int> walletIdCounter{0}; // shared across all wallets
};


#endif //NF_TX_CORE_WALLET_H
