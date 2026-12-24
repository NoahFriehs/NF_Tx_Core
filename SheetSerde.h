#ifndef NF_TX_CORE_SHEETSERDE_H
#define NF_TX_CORE_SHEETSERDE_H

#include <ctime>
#include <string>
#include <vector>

// The line-format text helpers (the single escape rule, both directions).
namespace SheetSerde {

//! Escape a text field for the line format (';' -> ';;'). Leading ';' are
//! dropped, a text of nothing else is "-".
std::string escapeField(const std::string &s);

//! Split one line on its UNESCAPED field separators. A lone ';' ends the
//! field, a ';;' is a literal ';' inside it - the inverse of escaping.
std::vector<std::string> splitLine(const std::string &line);

//! Strict decimal parse: the WHOLE token must be a finite number.
bool parseDecimal(const std::string &s, double &out);

//! Strict wall-clock date parse (YYYY-MM-DD, real calendar day).
bool parseDate(const std::string &s, int &year, int &month, int &day);

//! Format wall-clock date (the inverse of parseDate).
std::string formatDate(int year, int month, int day);

//! Format a non-negative decimal for the line (10 significant digits:
//! hides the noise of a computed figure).
std::string formatDecimal(double v);

//! Format a non-negative value the user entered: 15 significant digits,
//! every one they typed comes back after a save + load.
std::string formatEntry(double v);

//! Format a SIGNED decimal for the line (same 10-significant-digit form,
//! no negative clamp - the net-worth values may legitimately be negative
//! (the tracked value and the net); non-finite input still formats as
//! "0").
std::string formatDecimalSigned(double v);

//! Strict wall-clock timestamp parse (YYYY-MM-DDTHH:MM:SS, a real
//! calendar day and clock time - the asset "updated" field).
bool parseTimestamp(const std::string &s, int &year, int &month, int &day,
                    int &hour, int &minute, int &second);

//! Format the inverse of parseTimestamp.
std::string formatTimestamp(int year, int month, int day, int hour,
                            int minute, int second);

//! A signed decimal rounded to cents, in the formatDecimalSigned form
//! (12.345 -> "12.35", 12.5 -> "12.5").
std::string formatCents(double v);

//! Strict whole-number parse (std::stoi over the WHOLE token) within
//! [lo, hi].
bool parseIntIn(const std::string &s, int lo, int hi, int &out);

//! Today as a wall-clock tm (the asOf the callers pass for "now").
std::tm todayWallClock();

} // namespace SheetSerde

#endif //NF_TX_CORE_SHEETSERDE_H
