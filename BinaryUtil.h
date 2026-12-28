// Native binary persistence (writes kVersionCurrent; every version since v2 is readable).
//
// The portable layout (v3/v4) is an explicit byte layout:
//   * all integers   : fixed width, little-endian
//   * all money      : 8-byte IEEE-754 double (the app never produces
//                      sub-double precision, so no ABI-dependent
//                      long double is ever stored)
//   * all strings    : u32 byte length + UTF-8 bytes
//   * all lists      : u32 element count + elements
//   * all dates      : wall-clock fields (y/m/d/h/min/s), no time zone,
//                      exactly as displayed
//
// Every file starts with the 5-byte header "CWCP" + version. The header
// carries no ABI data, so the format is portable between architectures,
// compilers and endiannesses.
//
// Version history (the reader accepts 2 to kVersionCurrent; writes are always the latter):
//   v2 - raw memory dumps of fixed-size C structs. Reading requires the
//        writing machine's long double ABI (checked via the v2 header);
//        a v2 file from another ABI is rejected.
//   v3 - the first portable layout; the transaction record carries ONE
//        flag byte (isOutsideTransaction). This is the layout the
//        pre-Curve device builds wrote, so it must keep reading.
//   v4 - the transaction record gained the excludedFromTotals flag byte
//        after isOutsideTransaction. The bump exists because the change
//        sits MID-RECORD: under a shared version number an old v3 file
//        would not be distinguishable and its strings would misparse
//        instead of the layout being selected by version.
//   v5 - the STATE file gained one ADDITIVE section at the end - the
//        user-owned balance-sheet text (the core-serialized sheet, all
//        collections in one line-based section). The transaction and
//        wallet layout are UNCHANGED from v4. Legacy v3/v4 state files
//        read with an empty sheet (the in-memory upgrade).
//   v6 - the STATE file gained a second additive tail after the
//        sheet text: a flag byte (bit 0 = the store was built from the
//        app's own export, so appends compare at export precision) and
//        the parse-bucket rows no wallet books (crypto, then card; the
//        v4 record layout). Without them a store load lost those rows
//        from the lists until a re-parse. v5 and older read with no
//        unbooked rows and the flag off.
//   v7 - the transaction record gained a trailing string, the row's
//        source (RowSource.h). Older rows read with an empty source and
//        TransactionManager::upgradeLegacyRows guesses it on load.
//   v8 - a second trailing string, a bank row's party (the
//        counterparty IBAN, SEPA mandate + creditor, the own account;
//        MappedCsv::partyValue). Older rows read with an empty party; only
//        a re-import of the bank file fills it.
//   v9 - one more byte, what a copy of a row stands for in its
//        wallet (CopyRole). TransactionManager::guessCopyRoles fills it for
//        older rows on load.
//   v10 - current: each of the three files ends with the number of the save
//        it belongs to (i64), so files of two saves side by side are told
//        from one save. A v9 file has none; beside a v10 one it is stale.
//
// Legacy v2 to v9 files are READ (so user data survives an app update) and
// re-saved in v10 on the next store. A wallet store that fails MID-RECORD
// reads as UNREADABLE (0 + an error log; the loader treats the store as
// absent) - never as a silent half-state. The app's guarded re-import is
// the recovery (the fast-start re-parse).
//
// Writes are atomic: data goes to "<name>.tmp" (synced to disk) and is
// renamed over the target, so a crash mid-save can never corrupt the
// previous file. A save of several files stages them all before the first
// rename, so a failed write leaves the whole previous set in place.

#ifndef NF_TX_CORE_BINARYUTIL_H
#define NF_TX_CORE_BINARYUTIL_H

#include <initializer_list>
#include <string>
#include <vector>

#include "BinaryCodec.h"
#include "BinaryIO.h"
#include "BinaryLegacyV2.h"
#include "Structs.h"

namespace BinaryUtil {

//! Renames each staged "<path>.tmp" over its target; false if any rename failed.
bool commitStaged(std::initializer_list<std::string> paths);

//! Removes the staged "<path>.tmp" files.
void discardStaged(std::initializer_list<std::string> paths);

//! Atomic writes in the current version. [stageOnly] stops before the
//! rename (commitStaged does it).
bool writeWalletStore(const std::string &path, const std::vector<WalletStruct> &in, bool stageOnly = false,
                      int64_t saveNumber = 0);

bool writeStateFile(const std::string &path, const TransactionManagerState &st, bool stageOnly = false);

// Returns the version that was read (2 to kVersionCurrent) or 0 (missing/invalid, or a
// MID-RECORD failure -> out empty).
//! [saveNumber] gets the number of the save the file belongs to, 0 before v10.
int readWalletStore(const std::string &path, std::vector<WalletStruct> &out, int64_t *saveNumber = nullptr);

// Returns the version that was read (2 to kVersionCurrent) or 0 (out left default).
int readStateFile(const std::string &path, TransactionManagerState &st);

} // namespace BinaryUtil

#endif //NF_TX_CORE_BINARYUTIL_H
