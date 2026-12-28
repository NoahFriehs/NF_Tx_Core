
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

    //! EUR rates for CDC exports whose native currency is not EUR:
    //! "CUR;YYYY-MM-DD;eurPerUnit" lines replace the whole table (a
    //! malformed line or a non-positive rate is skipped; no lines = no
    //! rates). Process-wide runtime state, not saved: the next CDC parse
    //! converts with it. Returns the number of rates taken.
    static size_t setFxRates(const std::vector<std::string> &lines);

    //! EUR per unit of [currency] on [date]: the latest rate on or before
    //! the day within a week (FX closes skip weekends and holidays), else
    //! the earliest within a week after it; 0 = none.
    static double fxRateOn(const std::string &currency, const std::tm &date);

    //! Books a CDC row whose native currency is not EUR in EUR at the
    //! day's rate; the original native amount stays readable in the notes
    //! ("EUR (USD -12.5)"). false = no rate: the row stays in its native
    //! currency (notes = that currency) until a parse with a rate.
    static bool convertNativeToEur(BaseTransaction &tx);

private:
    std::vector<std::string> data;
    std::vector<BaseTransaction> transactions;
    bool hasData = false;
    size_t failedLines = 0;

    //! Runs every data row through [parseRow] (the cleaned line and the
    //! transaction to fill; false = the row is not booked). A row that throws
    //! counts as failed, a spent budget cuts the rest; [what] names a row in the log.
    template<typename ParseRow>
    void parseRows(const char *what, ParseRow parseRow);

    //! The summary of a file, whose lines are then dropped.
    void finishRows();

    void parseCDC();

    void parseCard();

    void parseCurveCard();

    void parseKraken();
    void parseKrakenLedgerRows(const BaseTransaction::KrakenLedgerColumns &columns);

    void parseBlockPit();

    void parseBitpanda();
};


#endif //NF_TX_CORE_TRANSACTIONPARSER_H
