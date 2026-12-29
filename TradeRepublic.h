// Trade Republic's account statement (Kontoauszug), as the text a PDF text
// extractor yields in content order: per row the day, month and year, the
// type, the description lines, the amount and the running balance. And its
// transaction export (Transaktionsexport.csv): one row per booking with the
// gross amount, fee and tax in columns, read into the same rows. Pure.

#ifndef NF_TX_CORE_TRADEREPUBLIC_H
#define NF_TX_CORE_TRADEREPUBLIC_H

#include <ctime>
#include <string>
#include <vector>

namespace TrStatement {

//! The transaction hash a booked row carries: its source. Statement rows
//! "trs:", export rows "trc:<transaction id>".
inline constexpr const char *kStatementTag = "trs:";
inline constexpr const char *kExportTag = "trc:";

//! True for a row booked from a Trade Republic statement or export.
inline bool isTradeRepublicHash(const std::string &hash) {
    return hash.rfind(kStatementTag, 0) == 0 || hash.rfind(kExportTag, 0) == 0;
}

//! A security trade read from a "Handel" description (or the export's columns).
struct Trade {
    bool buy = true;
    std::string isin;
    std::string name;
    double quantity = 0;
    //! The other separator's reading of a quantity both readings fit
    //! ("1.000", "1,000"); 0 when the text is unambiguous.
    double altQuantity = 0;
    //! The export's asset class ("FUND", "STOCK"; "" = a statement trade).
    std::string assetClass;
};

struct Row {
    std::tm date{};
    std::string type;          //!< "Überweisung", "Handel", "Zinsen", ...
    std::string description;
    double amount = 0;         //!< signed: + into the cash account
    double balance = 0;        //!< the running balance after the row
    //! The export's transaction id ("" = a statement row).
    std::string id;
    //! false = a position leg only: the export's private-market buy, which
    //! its pre-payments already paid for.
    bool cashLeg = true;
    //! The export's trade, from its columns (a statement trade is read from
    //! the description).
    bool hasTrade = false;
    Trade trade;
    //! The trade's EUR value; < 0 = the cash amount's.
    double value = -1;
    //! The export's order fee in EUR, inside [value] (0 = none shown).
    double fee = 0;
    //! The shares a private-market order paid for ("" = no such order): its
    //! [fee] belongs to their cost, which another export may hold.
    std::string orderedIsin;
    //! What the export writes for every card payment, when [description] is
    //! the shop its name column holds ("" = the same).
    std::string genericText;
};

struct Statement {
    double opening = 0;        //!< the cash account's opening balance
    std::vector<Row> rows;
    size_t failed = 0;         //!< rows whose amount does not explain the balance (statement) or that do not parse (export)
};

//! True when [description] carries an ISIN (a trade the parser may have missed).
bool mentionsIsin(const std::string &description);

//! True when [lines] start like a Trade Republic statement.
bool looksLikeStatement(const std::vector<std::string> &lines);

//! True when [lines] start with the transaction export's header.
bool looksLikeCsv(const std::vector<std::string> &lines);

//! The transaction export's rows, oldest first. Income comes gross with its
//! tax as a row of its own: "Zinsen (brutto)" / "Ertrag (brutto)" +
//! "Steuern"; a fund's deemed-distribution tax is an "Ertrag" debit as on
//! the statement; a trade's cash is amount + fee (its tax a "Steuern" row).
Statement parseCsv(const std::vector<std::string> &lines);

//! The statement's rows; the sign of each amount comes from the running
//! balance (the PDF's in/out columns do not survive text extraction).
Statement parseStatement(const std::vector<std::string> &lines);

//! The IBANs of the user's cash account the statement names: the one in its
//! head and an earlier one deposits went to ("... auf <IBAN>"). The export
//! CSV names none.
std::vector<std::string> accountsOf(const std::vector<std::string> &lines);

//! A buy / savings-plan / sell description with an ISIN and a quantity.
bool parseTrade(const std::string &description, Trade &out);

//! True when [t]'s other reading fits better: the label's reading puts its
//! unit price ([value] / quantity) 100x or more off [referenceUnit] - the
//! unit price of another trade of the asset - and the other reading is
//! within 10x of it.
bool preferAlternate(const Trade &t, double value, double referenceUnit);

//! The coin of a Trade Republic crypto ISIN ("XF000BTC0017" -> "BTC"),
//! "" for a security.
std::string cryptoSymbolOf(const std::string &isin);

} // namespace TrStatement

#endif //NF_TX_CORE_TRADEREPUBLIC_H
