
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
//! A Crypto.com kind that locks or unlocks coins: they stay the user's.
bool isCdcLockKind(const std::string &kind);

TransactionType ttConverter(const std::string &s);

//! Split a CSV line with RFC-4180 quote handling: a quoted field keeps
//! embedded delimiters, doubled quotes inside a quoted field are an
//! escaped quote, and quotes not at the start of a field are literals.
//! Trailing empty fields (a trailing delimiter) are dropped.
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
                                           size_t maxContinuation = 20,
                                           std::vector<size_t> *startLines = nullptr);

class TimestampConverter {
public:
    //! Convert a string to a tm struct (YYYY-MM-DD HH:MM:SS)
    static std::tm stringToTm(const std::string &timestamp_str);

    //! A file row: without a time it is a failed line, not a booking of the year 1900.
    static std::tm stringToTmOrThrow(const std::string &timestamp_str);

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

//! leadingNotesCurrency of a row: a hand-entered one has none, its notes are
//! the user's text ("DCA", "ETF", "USD").
std::string rowNotesCurrency(const std::string &hash, const std::string &notes);

//! True for the notes of a row converted to EUR at import: "EUR (USD -12.5)".
bool notesConvertedToEur(const std::string &notes);

//! The fee of an order that paid for shares booked later, kept with its cash
//! ("EUR | Order fee: LU3176111881 1"); a fee of 0 / "" = none.
std::string withNotesOrderFee(const std::string &notes, const std::string &isin, double fee);
std::pair<std::string, double> notesOrderFee(const std::string &notes);

//! A broker trade's order fee kept in its notes ("EUR | Fee: 1"): the tax
//! pass leaves it out of a security's cost and proceeds. 0 = none kept.
double notesFee(const std::string &notes);

//! [notes] with the order fee [fee] appended (unchanged when fee <= 0).
std::string withNotesFee(const std::string &notes, double fee);

//! The broker's own class of a security in a row's notes ("" = none).
std::string notesAssetClass(const std::string &notes);
//! [notes] with the class; unchanged without one.
std::string withNotesAssetClass(const std::string &notes, const std::string &cls);

//! The place that paid, for a trade whose sides sit at two places
//! ("| From: Bar"); "" = one place.
std::string notesPaidFrom(const std::string &notes);

//! The fee a row paid in one of its own coins, " | Own fee: BTC 0.0001": the
//! save and the export keep no fee field, and matching the exchange's own row
//! needs it. 0 = none in [coin].
long double notesOwnFee(const std::string &notes, const std::string &coin);
std::string withNotesOwnFee(const std::string &notes, const std::string &coin, long double fee);
//! [notes] with the paying place; unchanged without one.
std::string withNotesPaidFrom(const std::string &notes, const std::string &place);

//! The card row a Curve row stands for ("| Card: 2026-03-01T12:00:00 CRV*Shop"),
//! as [cardRowMark] names it; "" = none. The amount needs no place: both have the same.
std::string notesCardRow(const std::string &notes);
//! [notes] with the mark; it stays the last tag, whatever the user's own text before it holds.
std::string withNotesCardRow(const std::string &notes, const std::string &mark);
std::string cardRowMark(const std::tm &date, const std::string &description);

//! The KESt an export names on its row ("EUR | KESt: 22"), in the row's
//! fiat; negative = paid back. 0 = none kept.
double notesWithheld(const std::string &notes);

//! [notes] with the withheld KESt [tax] appended (unchanged when 0).
std::string withNotesWithheld(const std::string &notes, double tax);

#endif //NF_TX_CORE_UTIL_H
