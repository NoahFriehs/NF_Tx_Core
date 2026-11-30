
#ifndef NF_TX_CORE_TRANSACTIONPARSER_H
#define NF_TX_CORE_TRANSACTIONPARSER_H


#include <string>
#include "TransactionManager.h"
#include "Transaction/BaseTransaction.h"

class TransactionParser {

public:
    TransactionParser();

    explicit TransactionParser(const std::vector<std::string> &data);

    ~TransactionParser();

    //! Parse the data from the csv with the given mode
    void parseFromCsv(Mode mode);

    //! Return the transactions
    std::vector<BaseTransaction> &getTransactions();

    //! Number of lines that could not be parsed (skipped, like the
    //! Kotlin core's amountTxFailed)
    size_t getFailedLines() const { return failedLines; }

    //! The parse mode a file's content asks for, from its first lines:
    //! a distinctive header decides (BlockPit, Kraken, CurveCard); for the
    //! header Crypto.com shares between its crypto and card exports the
    //! first non-blank data line decides (card rows carry the plain kind
    //! "0"). -1 = unknown (the caller's selected mode applies).
    static int detectMode(const std::vector<std::string> &lines);

private:
    std::vector<std::string> data;
    std::vector<BaseTransaction> transactions;
    bool hasData = false;
    size_t failedLines = 0;

    void parseCDC();

    void parseCard();

    void parseCurveCard();

    void parseKraken();

    void parseBlockPit();
};


#endif //NF_TX_CORE_TRANSACTIONPARSER_H
