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

//! The place an integration name of a BlockPit export stands for ("" = "blockpit").
std::string ofIntegration(const std::string &name);

//! "DEP;<depot>;<coin>;<balance>;<rows>;<first day>;<last day>" per place and
//! coin, a balance of 0 too (the place was left). The balances of a coin sum
//! to its wallet; a wallet whose rows carry no deltas is one line with the
//! place "-" (unknown).
std::vector<std::string> lines(const std::map<std::string, Wallet> &wallets);

} // namespace Depot

#endif //NF_TX_CORE_DEPOT_H
