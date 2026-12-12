// What the portfolio really holds: every position's current EUR value
// spread over its fund's composition (country, region, sector, top
// holdings). The compositions come from the caller (the app fetches the
// issuers' holdings files); a manual split per fund and dimension (sheet
// kind "FS") always wins. Single stocks count under their own ISIN's
// country; crypto and cash are slices of their own.

#ifndef NF_TX_CORE_LOOKTHROUGH_H
#define NF_TX_CORE_LOOKTHROUGH_H

#include <map>
#include <set>
#include <string>
#include <vector>

namespace LookThrough {

//! key -> weight in percent of one fund in one dimension.
using Weights = std::map<std::string, double>;
//! isin -> dimension -> weights.
using Compositions = std::map<std::string, std::map<std::string, Weights>>;

//! The region of an ISO 3166 alpha-2 country: NORTH_AMERICA, EUROPE,
//! JAPAN, ASIA_PACIFIC, LATIN_AMERICA, MIDDLE_EAST_AFRICA or OTHER.
std::string regionOf(const std::string &country);

//! Parses "FC;<isin>;<dimension>;<key>;<weight>" lines ('|'-joined).
Compositions parseFetched(const std::string &lines);

//! The look-through of [values] (currency -> EUR, the priced wallets) in
//! [dimension] (COUNTRY, REGION, SECTOR or HOLDING). REGION falls back to
//! the COUNTRY weights mapped by regionOf(). A fund's weights above 100 %
//! are scaled down, below 100 % the rest is OTHER. Lines:
//!   "LT;<key>;<eur>;<percent>" per slice, the largest first; besides the
//!       dimension's keys: CASH (fiat), CRYPTO, UNKNOWN (a fund without a
//!       composition in the dimension), OTHER
//!   "LF;<isin>;<eur>;<MANUAL|FETCHED|NONE|DIRECT>" per security: where its
//!       split came from (DIRECT = a single stock, counted as itself)
//!   "LS;<isin>;<percent>" per fund whose weights summed above 100.5 %
//!       (scaled down; issuer rounding below that is not worth a note)
//!   "LU;<currency>" per held wallet in [unpriced]: in no slice and not
//!       in the total, so the caller can say why the total is short
//!   "LTOT;<eur>" the total
std::vector<std::string> compute(const std::string &dimension, const std::map<std::string, double> &values,
                                 const Compositions &fetched, const Compositions &manual,
                                 const std::set<std::string> &unpriced = {});

} // namespace LookThrough

#endif //NF_TX_CORE_LOOKTHROUGH_H
