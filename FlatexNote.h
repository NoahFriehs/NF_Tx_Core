// flatex's notes: the trade confirmation (Wertpapierabrechnung), one order per
// PDF, and the tax note of an accumulating fund (Ertragsmitteilung), as
// the text a PDF text extractor yields in content order: the page footer
// comes first and two label columns can share a line, so every field is
// found by its label, never by its position. Pure.

#ifndef NF_TX_CORE_FLATEXNOTE_H
#define NF_TX_CORE_FLATEXNOTE_H

#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace FlatexNote {

//! The transaction hash a booked note carries: "flx:<order number>".
inline constexpr const char *kTag = "flx:";

//! ... and of a fund's tax note: "flx:tax:<transaction number>". The row moves
//! no unit and no money put in; the KESt stands in its notes (notesWithheld).
inline constexpr const char *kTaxTag = "flx:tax:";

//! True for a row booked from a flatex note.
inline bool isFlatexHash(const std::string &hash) { return hash.rfind(kTag, 0) == 0; }

//! True for the KESt row of an accumulating fund.
inline bool isTaxHash(const std::string &hash) { return hash.rfind(kTaxTag, 0) == 0; }

struct Note {
    bool buy = true;
    std::tm date{};            //!< the trade day and execution time
    std::string order;         //!< "Auftragsnummer", unique per execution
    std::string isin;
    std::string name;
    double quantity = 0;
    double price = 0;          //!< "Kurs", EUR
    double value = 0;          //!< "Kurswert", EUR
    double fees = 0;           //!< commission + own + third-party fees
    double tax = 0;            //!< the KESt withheld
    double total = 0;          //!< "Endbetrag", signed: + into the cash account
};

//! The KESt flatex withheld on what an accumulating fund earned.
struct Accumulation {
    std::tm date{};            //!< the day the income counts as received ("Zuflusstag")
    std::string number;        //!< the transaction number, unique per note
    std::string isin;
    std::string name;
    double tax = 0;            //!< EUR, > 0
};

//! True when [lines] read like the tax note of an accumulating fund.
bool looksLikeAccumulation(const std::vector<std::string> &lines);

//! The tax note, or nullopt with the reason in [error]. The figures must add up: units x income per
//! unit = the gross income, the taxable income at its rate x 27.5 % = the tax = the amount debited.
//! The tax pass reads the income back from the tax, so another rate must not be booked.
std::optional<Accumulation> parseAccumulation(const std::vector<std::string> &lines, std::string *error = nullptr);

//! True when [lines] read like one of flatex's notes the app books.
bool looksLikeNote(const std::vector<std::string> &lines);

//! The note, or nullopt with the reason in [error]: a missing field, a
//! currency other than EUR, a second order in the file, or figures that do not add up (quantity x price
//! = value, value -/+ fees and tax = the total) - a layout the parser
//! misreads must not book a wrong position.
std::optional<Note> parse(const std::vector<std::string> &lines, std::string *error = nullptr);

//! The number of the cash account the note settles over ("Ihr Konto Nr.",
//! 11 digits: the end of its IBAN); "" = the note names none.
std::string accountOf(const std::vector<std::string> &lines);

} // namespace FlatexNote

#endif //NF_TX_CORE_FLATEXNOTE_H
