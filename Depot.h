#ifndef NF_TX_CORE_DEPOT_H
#define NF_TX_CORE_DEPOT_H

#include <map>
#include <string>
#include <vector>

#include "Structs.h"
#include "Wallet/Wallet.h"

//! Where a row's money or asset really sits: the exchange, broker or wallet,
//! not the file that told of it.
namespace Depot {

//! The place of an exchange-ledger row. A place the app imports itself is its
//! source tag ("kraken", "bitpanda", "cdc", "tr", "flatex"), also when a
//! BlockPit export names it ("Kraken _"); another BlockPit integration is its
//! name without the word "Depot" ("Binance"); a synced address its label; a
//! mapped file "mapped:<profile>"; else the source tag.
std::string keyOf(const TransactionData &d);

//! The place a trade's outgoing side left: keyOf, unless the row names
//! another one (notesPaidFrom).
std::string payerOf(const TransactionData &d);

//! The place an integration name of a BlockPit export stands for ("" = "blockpit").
std::string ofIntegration(const std::string &name);

//! The exchange or broker a depot belongs to ("Bitpanda Staking" ->
//! "bitpanda"); "" = a name only the user can place.
std::string exchangeOf(const std::string &depot);

//! Depot key -> the user's name for it (the sheet's "DP" lines).
using Names = std::map<std::string, std::string>;

//! The name [key] shows under. A name that is another depot's key follows
//! that one's name, so a joined depot renamed later takes its members along.
std::string named(const std::string &key, const Names &names);

//! "DN;<key>;<shown>" for every depot [wallets] name, also the unnamed ones.
std::vector<std::string> nameLines(const std::map<std::string, Wallet> &wallets, const Names &names);

//! "DEP;<depot>;<coin>;<balance>;<rows>;<first day>;<last day>" per place and
//! coin, a balance of 0 too (the place was left). The balances of a coin sum
//! to its wallet; a wallet whose rows carry no deltas is one line with the
//! place "-" (unknown).
std::vector<std::string> lines(const std::map<std::string, Wallet> &wallets, const Names &names = {});

//! One coin at one place: "DS;<balance>;<eur bought>;<eur sold>;<moved 0|1>",
//! then "DR;<transactionId>" per row, by the rule of [lines]: the balance is
//! its "DEP" line's. moved = something else than a trade against EUR changed
//! the balance (a transfer, a reward, a swap, a trade without a EUR rate):
//! the money is not the whole cost of what lies there. Empty = no such rows.
std::vector<std::string> rowsAt(const std::map<std::string, Wallet> &wallets, const std::string &coin,
                                const std::string &depot, const Names &names = {});

//! What the money at [depot] bought in the months [fromMonth]..[toMonth]
//! (year * 12 + month - 1): "FB;<coin>;<eur bought>;<eur sold>;<buys>;<sales>",
//! the largest net buy first. Only trades against money: a swap of two coins,
//! a reward or a transfer moves none. "FB;-;<n>" last = trades left out, in
//! another currency without a EUR rate. "FT;<eur>" = the KESt a note took out
//! of the cash there that no file books.
std::vector<std::string> buys(const std::vector<BaseTransaction> &ledger, const std::string &depot,
                              int fromMonth, int toMonth, const Names &names = {});

//! What the trades at [depot] did to its cash per day (YYYY-MM-DD), cents:
//! sales less buys less the taxes, by the rules of [buys].
std::map<std::string, long long> tradedByDay(const std::vector<BaseTransaction> &ledger, const std::string &depot,
                                             const Names &names = {});

//! The EUR rows a file books at [depot], per day; empty = no file books its cash.
std::map<std::string, long double> cashByDay(const std::map<std::string, Wallet> &wallets, const std::string &depot,
                                             const Names &names = {});

} // namespace Depot

#endif //NF_TX_CORE_DEPOT_H
