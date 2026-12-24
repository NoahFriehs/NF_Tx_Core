#ifndef NF_TX_CORE_TEXT_H
#define NF_TX_CORE_TEXT_H

#include <string>
#include <string_view>
#include <vector>

namespace TextUtil {

//! ASCII lower / upper case; bytes >= 0x80 (UTF-8) stay as they are.
std::string lower(std::string s);
std::string upper(std::string s);

//! [lower] plus the Latin-1 capitals of UTF-8 ("Ö", "É").
std::string lowerLatin(const std::string &s);

//! [word] stands in [text] with no letter or digit beside it (a UTF-8 byte
//! counts as a letter).
bool containsWord(std::string_view text, std::string_view word);

//! Every field between [sep]s, empty ones included ("a;;b;" -> a, "", b,
//! ""; "" -> one empty field). No escapes: the sheet's ';;' escape is
//! SheetSerde::splitLine.
std::vector<std::string> splitRaw(std::string_view s, char sep);

//! The no-break spaces PDF text extractors write (U+00A0, U+202F,
//! U+2009) as plain spaces.
std::string plainSpaces(std::string s);

//! A German-format number ("1.234,56", "-700,00"): '.' groups are dropped,
//! ',' is the decimal mark. Throws std::invalid_argument when no number
//! leads the text (std::stod).
double parseGermanDecimal(const std::string &s);

} // namespace TextUtil

#endif //NF_TX_CORE_TEXT_H
