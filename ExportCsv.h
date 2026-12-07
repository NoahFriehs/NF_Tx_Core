// The core-owned CSV export of the full core state (the user's data
// archive): ONE consolidated, canonical file - the complete transaction
// table of every wallet (the crypto inner, outside and card maps) plus
// the user-owned balance-sheet section plus a trailing export stamp.
//
// The state's owner builds the dump from its OWN state, so the wallet
// names, the wallet-kind partition, the transaction vocabulary and the
// free text are inherited verbatim (faithful by construction - an
// app-side serializer could only mirror them and drift). The app
// transports the resulting bytes and owns no part of the format.
//
// File contract (byte-frozen by the core-suite fixture), format v3:
//   line 1        the exact header (kHeaderLine; v2 = kHeaderLineV2, the
//                 first twelve columns; v1 = kHeaderLineV1, the first nine)
//   one row each  every transaction of every wallet, then every bucket
//                 row no wallet holds (wallet = its currency, kind
//                 "unbooked" / "unbooked-card", zero deltas), sorted by
//                 wallet name, then transaction date (exact ties keep the
//                 stored row order)
//   one marker    kBalanceSheetMarker (always, before the sheet lines)
//   zero or more  the balance-sheet lines - the sheet's own line serde,
//                 every collection in stored order (the L lines carry
//                 the core-computed ;bal; trailer AT THE EXPORT TIME)
//   one trailer   "# exported <YYYY-MM-DDTHH:MM:SS> by cdcsvparser"
//                 (the wall-clock local time of the export; the file's
//                 only metadata - the timestamp VALUE is the only line
//                 that is not byte-stable between two exports)
// Every line - including the last - ends with '\n'. The single escape
// rule of the sheet serde (';' -> ';;') applies to every free-text
// column (wallet, tx_kind, description); a line break inside one of them
// goes out as %0D / %0A (nothing else is percent-encoded in the head).
//
// v2 appends what each row did to its wallet (the wallet ledger:
// balance_delta;bonus_delta;spent, shortest exact form), which makes the
// file a full restore (TransactionManager::restoreOwnExport). Rows the
// core mirrors from the sheet's manual entries are left out: the sheet
// section carries them as T lines and re-mirrors them.
//
// v3 appends the row itself, so a restore rebuilds it instead of
// inferring it from its delta: group (every wallet copy of one row
// shares it; numbered by first appearance in file order), type (the TransactionType ordinal, the same
// contract as the binary save), to_currency, to_amount, native_amount,
// amount_bonus, flags (1 = excluded from totals, 2 = outside), hash,
// notes (the Curve category, the CDC native currency) and primary (1 =
// this copy is the row the lists show; the swap debit, the fee leg or a
// transfer's inner copy is 0). The time column carries seconds when the
// row has them (HH:MM:SS). The tail's free text (to_currency, hash,
// notes) is percent-encoded (% ; CR LF), so it never holds a raw ';'.

#ifndef NF_TX_CORE_EXPORTCSV_H
#define NF_TX_CORE_EXPORTCSV_H

#include <ctime>
#include <string>

class BalanceSheet;
class TransactionManager;

namespace CsvExport {

//! The exact 22-column v3 header line (part of the byte contract).
extern const char *kHeaderLine;
//! The 12-column v2 header (files written before the row tail).
extern const char *kHeaderLineV2;
//! The 9-column v1 header (files written before the ledger columns).
extern const char *kHeaderLineV1;
//! The balance-sheet section marker line (part of the byte contract).
extern const char *kBalanceSheetMarker;

//! The whole export file of the state of [tm] + [sheet] as of [now]:
//! [now] prices BOTH the liability balances (the ;bal; trailer) and the
//! trailing stamp, so the file is self-consistent at one instant.
std::string buildCsvFile(TransactionManager &tm, const BalanceSheet &sheet,
                         const std::tm &now);

//! The number of v3 columns after the twelve v2 ones.
inline constexpr size_t kTailColumns = 10;

//! One parsed v2/v3 row (free text unescaped).
struct Row {
    std::tm date{};          //!< wall clock; seconds only from a v3 file
    std::string wallet;
    std::string walletKind;  //!< "crypto", "outside" or "card"
    std::string txKind;
    long double amount = 0;
    std::string currency;
    std::string description;
    long double balanceDelta = 0;
    long double bonusDelta = 0;
    long double spent = 0;
    // v3 tail (hasTail false on a v2 row)
    bool hasTail = false;
    int group = 0;
    int typeOrdinal = 0;
    std::string toCurrency;
    long double toAmount = 0;
    long double nativeAmount = 0;
    long double amountBonus = 0;
    int flags = 0;
    std::string hash;
    std::string notes;
    bool primary = false;
};

//! Parse one v2 row, or a v3 row when [withTail]. The serde escape makes
//! an empty field next to a separator ambiguous (";;"), so the row is
//! anchored on its fixed columns from both ends and the three free-text
//! spans are rejoined; the v3 tail is cut off by its column count first.
bool parseRow(const std::string &line, Row &out, bool withTail = false);

} // namespace CsvExport

#endif //NF_TX_CORE_EXPORTCSV_H
