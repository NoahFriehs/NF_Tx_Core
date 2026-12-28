#ifndef NF_TX_CORE_BITPANDA_H
#define NF_TX_CORE_BITPANDA_H

#include <map>
#include <set>
#include <string>
#include <vector>
#include "BaseTransaction.h"

//! Bitpanda's own transaction export: a few lines about the account, then
//! a header row, then one row per movement. The columns are found by name
//! (Bitpanda has shipped 16- and 18-column layouts; short rows lack the
//! last ones).
namespace Bitpanda {

//! The hash prefix of a row: "bpa:" + Bitpanda's transaction id without
//! its leading T / F, the form other exports of the account carry.
inline constexpr const char *kHashPrefix = "bpa:";

//! In the notes of shares booked as a gift that may be a 2:1 split.
inline constexpr const char *kUnclearSplit = "Split unclear";

//! True when one of the first lines is the export's header row.
bool looksLikeExport(const std::vector<std::string> &lines);

struct Result {
    std::vector<BaseTransaction> rows;
    size_t failed = 0;     //!< lines that could not be read
    size_t internal = 0;   //!< legs of moves into or out of staking, not booked
};

//! Reads the export. The lines above the header (name, e-mail) are
//! dropped, never stored or logged. Times become UTC.
//!  - buy / sell: a trade against cash; the fee is inside the fiat amount.
//!  - a sale and a purchase of coins in one second for the same money: one
//!    coin swap.
//!  - an incoming coin "transfer" is something Bitpanda gave (an airdrop, a
//!    bonus); an outgoing one a fee paid in a coin or a coin taken back.
//!  - an outgoing and an incoming one of different coins in one second: a
//!    coin migration.
//!  - shares arriving as a whole multiple of those held: a split. As many as
//!    held is a 2:1 split only when the price halved around that day.
Result parse(const std::vector<std::string> &lines);

//! True for a row of a Bitpanda account: its own export, or BlockPit's copy.
bool holdsRow(const TransactionData &d);

//! Shares given ("bpa:" hash -> kind) that are a split of those held before
//! them, by all of [rows]: one export may hold the split and an earlier one
//! the shares.
enum class GivenShares {
    Split,        //!< a whole multiple of those held, two or more
    AsManyAsHeld  //!< a 2:1 split or a gift: only the price could tell, no row keeps it
};
std::map<std::string, GivenShares> splitsIn(const std::vector<BaseTransaction> &rows);

//! The tickers in [rows] that are shares, ETFs or metals at Bitpanda and no
//! coins: by the asset class its export names (kept in the row's notes), a
//! share split, BlockPit's comment on given shares, or a metal's code.
//! BlockPit names no class: a share it only shows as traded is not found.
std::set<std::string> nonCoins(const std::vector<BaseTransaction> &rows);

} // namespace Bitpanda

#endif //NF_TX_CORE_BITPANDA_H
