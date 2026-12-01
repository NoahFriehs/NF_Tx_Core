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
// File contract (byte-frozen by the core-suite fixture), format v2:
//   line 1        the exact header (kHeaderLine; v1 = kHeaderLineV1, the
//                 first nine columns only)
//   one row each  every transaction of every wallet, sorted by wallet
//                 name, then transaction date (exact ties keep the
//                 wallet's stored row order)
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
// column (wallet, tx_kind, description).
//
// v2 appends what each row did to its wallet (the wallet ledger:
// balance_delta;bonus_delta;spent, shortest exact form), which makes the
// file a full restore (TransactionManager::restoreOwnExport). Rows the
// core mirrors from the sheet's manual entries are left out: the sheet
// section carries them as T lines and re-mirrors them.

#ifndef NF_TX_CORE_EXPORTCSV_H
#define NF_TX_CORE_EXPORTCSV_H

#include <ctime>
#include <string>

class BalanceSheet;
class TransactionManager;

namespace CsvExport {

//! The exact 12-column v2 header line (part of the byte contract).
extern const char *kHeaderLine;
//! The 9-column v1 header (files written before the ledger columns).
extern const char *kHeaderLineV1;
//! The balance-sheet section marker line (part of the byte contract).
extern const char *kBalanceSheetMarker;

//! The whole export file of the state of [tm] + [sheet] as of [now]:
//! [now] prices BOTH the liability balances (the ;bal; trailer) and the
//! trailing stamp, so the file is self-consistent at one instant.
std::string buildCsvFile(TransactionManager &tm, const BalanceSheet &sheet,
                         const std::tm &now);

//! One parsed v2 row (free text unescaped).
struct Row {
    std::tm date{};          //!< wall clock; seconds are not exported
    std::string wallet;
    std::string walletKind;  //!< "crypto", "outside" or "card"
    std::string txKind;
    long double amount = 0;
    std::string currency;
    std::string description;
    long double balanceDelta = 0;
    long double bonusDelta = 0;
    long double spent = 0;
};

//! Parse one v2 row. The serde escape makes an empty field next to a
//! separator ambiguous (";;"), so the row is anchored on its fixed
//! columns from both ends and the three free-text spans are rejoined.
bool parseRow(const std::string &line, Row &out);

} // namespace CsvExport

#endif //NF_TX_CORE_EXPORTCSV_H
