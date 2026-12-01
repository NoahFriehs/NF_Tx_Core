// Trade Republic's account statement (Kontoauszug), as the text a PDF text
// extractor yields in content order: per row the day, month and year, the
// type, the description lines, the amount and the running balance. Pure.

#ifndef NF_TX_CORE_TRADEREPUBLIC_H
#define NF_TX_CORE_TRADEREPUBLIC_H

#include <ctime>
#include <string>
#include <vector>

namespace TrStatement {

struct Row {
    std::tm date{};
    std::string type;          //!< "Überweisung", "Handel", "Zinsen", ...
    std::string description;
    double amount = 0;         //!< signed: + into the cash account
    double balance = 0;        //!< the running balance after the row
};

struct Statement {
    double opening = 0;        //!< the cash account's opening balance
    std::vector<Row> rows;
    size_t failed = 0;         //!< rows whose amount does not explain the balance
};

//! A security trade read from a "Handel" description.
struct Trade {
    bool buy = true;
    std::string isin;
    std::string name;
    double quantity = 0;
};

//! True when [description] carries an ISIN (a trade the parser may have missed).
bool mentionsIsin(const std::string &description);

//! True when [lines] start like a Trade Republic statement.
bool looksLikeStatement(const std::vector<std::string> &lines);

//! The statement's rows; the sign of each amount comes from the running
//! balance (the PDF's in/out columns do not survive text extraction).
Statement parseStatement(const std::vector<std::string> &lines);

//! A buy / savings-plan / sell description with an ISIN and a quantity.
bool parseTrade(const std::string &description, Trade &out);

//! The coin of a Trade Republic crypto ISIN ("XF000BTC0017" -> "BTC"),
//! "" for a security.
std::string cryptoSymbolOf(const std::string &isin);

} // namespace TrStatement

#endif //NF_TX_CORE_TRADEREPUBLIC_H
