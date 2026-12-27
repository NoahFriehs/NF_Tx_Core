// flatex's trade confirmation (Wertpapierabrechnung), one order per PDF, as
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

//! True for a row booked from a flatex trade confirmation.
inline bool isFlatexHash(const std::string &hash) { return hash.rfind(kTag, 0) == 0; }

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

//! True when [lines] read like a flatex trade confirmation.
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
