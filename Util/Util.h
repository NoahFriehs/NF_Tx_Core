
#ifndef NF_TX_CORE_UTIL_H
#define NF_TX_CORE_UTIL_H

#include <string>
#include <iostream>
#include <sstream>
#include <ctime>
#include <utility>
#include <vector>
#include "../Enums.h"


// Function to convert a string to TransactionType
TransactionType ttConverter(const std::string &s);

//! Utility function to split a string by a delimiter
std::vector<std::string> splitString(const std::string &input, char delimiter);

//! Split a CSV line with RFC-4180 quote handling: a quoted field keeps
//! embedded delimiters, doubled quotes inside a quoted field are an
//! escaped quote, and quotes not at the start of a field are literals.
//! For lines without quotes the result is identical to splitString.
std::vector<std::string> splitCsvLine(const std::string &input, char delimiter);

//! Rejoins physical lines into CSV records: a quoted field may hold a line
//! break (a BlockPit comment, a CDC description), so a line that ends inside
//! quotes continues on the next one, joined with '\n' (a trailing '\r' of
//! each physical line is dropped). Quote rules as splitCsvLine: a quote only
//! opens a field at its start. A record still open after [maxContinuation]
//! further lines, at the end, or at a line that starts like most records do
//! (the same first-field shape, e.g. a timestamp) is malformed: its lines
//! stay as they were, so a stray quote cannot swallow the next row.
std::vector<std::string> joinQuotedRecords(const std::vector<std::string> &lines, char delimiter,
                                           size_t maxContinuation = 20);

class TimestampConverter {
public:
    //! Convert a string to a tm struct (YYYY-MM-DD HH:MM:SS)
    static std::tm stringToTm(const std::string &timestamp_str);

    //! Convert a string to a tm struct (DD.MM.YYYY HH:MM:SS for BlockPit)
    static std::tm stringToTmBlockPit(const std::string &timestamp_str);

    //! Convert a Curve card timestamp: "YYYY-MM-DD HH:MM:SS" first, with a
    //! fallback to the date-only "YYYY-MM-DD" (midnight) promised by the
    //! Curve export header
    static std::tm stringToTmCurve(const std::string &timestamp_str);

    //! Convert a tm struct to a string
    static std::string tmToString(const std::tm &timestamp_tm);
};

//! Utility function to remove a prefix from a string
std::string removePrefix(std::string string, const std::string &prefixToRemove);

std::string removeAllOccurrences(std::string str, char charToRemove);

//! Utility function to return thr Kraken currencyType
std::string getKrakenCurrencyType(const std::string &currencyType);

//! A Kraken pair's (base, quote) as app symbols ("XXBTZEUR" -> BTC, EUR).
std::pair<std::string, std::string> splitKrakenPair(const std::string &pair);

//! The native currency code an unconverted row keeps at the head of its
//! notes ("USD", "USD | Source: Kraken"), or "" when the notes lead with
//! anything else (a converted "EUR (USD -12.5)", a BlockPit "Source: ...",
//! a user's note). Only the text up to " | " counts, and only 3 capitals.
std::string leadingNotesCurrency(const std::string &notes);

#endif //NF_TX_CORE_UTIL_H
