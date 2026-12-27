
#ifndef NF_TX_CORE_BASETRANSACTION_H
#define NF_TX_CORE_BASETRANSACTION_H


#include <string>
#include <string_view>
#include <ctime>
#include "../Enums.h"
#include "../Structs.h"
#include "TransactionStruct.h"

class BaseTransaction {

public:
    BaseTransaction();

    ~BaseTransaction();

    //! Parse the transaction string
    void parseCDC(const std::string &txString);

    //! Parse the card transaction string
    void parseCard(const std::string &txString);

    //! Where each field sits in a Curve export row. Curve has shipped more
    //! than one layout (11 columns, and 12 with a separate time column), so
    //! the parser maps the header by column NAME; the defaults are the
    //! 11-column layout for a file without a header row. -1 = absent.
    struct CurveColumns {
        int date = 0, time = -1, merchant = 1, fundAmount = 2, fundCurrency = 3,
            foreignAmount = 4, foreignCurrency = 5, cardName = 6, cardLast4 = 7,
            type = 8, category = 9, notes = 10;
        size_t count = 11;

        //! Maps a header row; false = not a Curve header (Date, Merchant,
        //! the funding amount + currency and Type are required, and no role
        //! may match two columns).
        static bool fromHeader(const std::string &header, CurveColumns &out);
    };

    //! Parse one Curve card export row laid out as [columns]
    void parseCurve(const std::string &txString, const CurveColumns &columns);

    //! The column positions of a Kraken trades export; without a header the order Kraken writes.
    struct KrakenTradeColumns {
        int pair = 2, time = 3, type = 4, cost = 7, fee = 8, vol = 9, margin = 10, misc = 11;
        static bool fromHeader(const std::string &header, KrakenTradeColumns &out);
    };

    void parseKraken(const std::string &txString);
    void parseKraken(const std::string &txString, const KrakenTradeColumns &c);

    //! The column positions of a Kraken ledger export (with or without "wallet").
    struct KrakenLedgerColumns {
        int txid = -1, time = -1, type = -1, subtype = -1, asset = -1, amount = -1, fee = -1;
        static bool fromHeader(const std::string &header, KrakenLedgerColumns &out);
    };

    //! One Kraken ledger export row; false = a row the app does not book
    //! (trades, internal moves, fiat), true = filled.
    bool parseKrakenLedger(const std::string &txString, const KrakenLedgerColumns &c);

    void parseBlockPit(const std::string &txString);

    //! Return the transaction id
    int getTransactionId() const;

    //! Set the transaction amount to the amount bonus
    void setAmountToAmountBonus();
    //! Set the amount bonus (a migration moves only a share of it)
    void setAmountBonus(long double bonus);

    //! Set the wallet id
    void setWalletId(int id);

    //! Set the from wallet id
    void setFromWalletId(int id);

    //! Return the from wallet id
    int getFromWalletId() const;

    //! Return the currency type
    std::string getCurrencyType() const;

    //! Return the transaction amount
    long double getAmount() const;

    //! Return the transaction native amount
    long double getNativeAmount() const;

    //! Return the fee amount (BlockPit: fee paid in this transaction)
    long double getFeeAmount() const;

    //! Return the fee asset (BlockPit: currency in which fee was paid)
    std::string getFeeAsset() const;

    //! Return the transaction type
    TransactionType getTransactionType() const;

    //! Return the transaction to currency type
    std::string getToCurrencyType() const;

    //! Return the transaction Type as a string
    std::string getTransactionTypeString() const;

    //! Return the wallet id
    [[nodiscard]] int getWalletId() const;

    //! Return the amount bonus
    [[nodiscard]] long double getAmountBonus() const;

    //! Return the toAmount
    [[nodiscard]] long double getToAmount() const;

    //! Return if the transaction is excluded from the wallet totals
    //! (kept in the lists; the row applies no balance/spend/bonus delta)
    [[nodiscard]] bool isExcludedFromTotals() const;

    void setExcludedFromTotals(bool excluded) { excludedFromTotals = excluded; }

    //! Return the transaction data
    TransactionData getTransactionData() const;

    //! Return the transaction hash (manual rows: "manual:<id>")
    const std::string &getTransactionHash() const { return transactionHash; }

    //! Return the transaction struct
    TransactionStruct getTransactionStruct();

    //! Fill the transaction from the transaction struct
    void fromTransactionStruct(const TransactionStruct &data);

    //! Set the transaction amount
    void setAmount(long double amount_);

    //! Set the transaction native amount
    void setNativeAmount(long double nativeAmount_);

    //! Set the currency type
    void setCurrencyType(const std::string &currencyType_);

    void setToCurrencyType(const std::string &toCurrencyType_);

    //! The free-text notes (a CDC row: its native currency; a Curve row:
    //! its category)
    const std::string &getNotes() const { return notes; }

    void setNotes(const std::string &notes_) { notes = notes_; }

    void setDescription(const std::string &description_) { description = description_; }

    void setTransactionHash(const std::string &hash_) { transactionHash = hash_; }

    void setTransactionTypeString(const std::string &type_) { transactionTypeString = type_; }

    void setTransactionDate(const std::tm &date_) { transactionDate = date_; }

    [[nodiscard]] const std::tm &getTransactionDate() const { return transactionDate; }

    //! Which export the row came from (RowSource.h); "" = not known yet.
    const std::string &getSource() const { return source; }

    void setSource(const std::string &source_) { source = source_; }

    //! A bank row's counterparty and account (MappedCsv::partyValue reads
    //! it); "" = none.
    const std::string &getParty() const { return party; }

    void setParty(const std::string &party_) { party = party_; }

    //! What this copy of the row stands for in its wallet.
    CopyRole getCopyRole() const { return copyRole; }
    void setCopyRole(CopyRole role) { copyRole = role; }

    //! The same coin and amounts: a wallet's copy that is the row as parsed.
    bool hasSameAmounts(const BaseTransaction &other) const {
        return currencyType == other.currencyType && amount == other.amount && toAmount == other.toAmount &&
               nativeAmount == other.nativeAmount && amountBonus == other.amountBonus;
    }

    //! Set the to amount
    void setToAmount(long double toAmount_);

    //! Set the transaction id counter
    static void setTxIdCounter(int txIdCounter_);

    //! Return the transaction id counter
    static int getTxIdCounter();

    //! A fresh process's counter (0), past the forward-only guard of
    //! setTxIdCounter: the tests emulate a process start with it.
    static void resetTxIdCounterForTests();

    //! Fill the transaction from the transaction data
    void setTransactionData(const TransactionStruct &txStruct);

    //! Set the transaction type String

private:
    //! The next id of a parsed row (the process-wide counter, post-increment).
    static int nextTransactionId();

    int transactionId{};
    int walletId = -1;
    int fromWalletId{};
    std::string description = {};
    std::tm transactionDate{};
    std::string currencyType = {};
    std::string toCurrencyType = {};
    std::string feeAsset = {};
    long double amount{};
    long double toAmount{};
    long double nativeAmount{};   // Amount in native currency: USD, EUR, etc.
    long double amountBonus{};
    long double feeAmount{};
    TransactionType transactionType = NONE;
    std::string transactionTypeString = {};

    std::string transactionHash = {};
    bool isOutsideTransaction = false;
    bool excludedFromTotals = false;   // wallet totals skip this row
    std::string notes = {};
    std::string source = {};
    std::string party = {};
    CopyRole copyRole = CopyRole::Row;

public:
    //! Check if a currency string represents a fiat currency
    static bool isFiatCurrency(std::string_view currency);


};


#endif //NF_TX_CORE_BASETRANSACTION_H
