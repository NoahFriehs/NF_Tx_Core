#ifndef NF_TX_CORE_BANK_H
#define NF_TX_CORE_BANK_H

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Transaction/BaseTransaction.h"

//! Bank accounts: the card-ledger wallets of rows tagged
//! RowSourceTag::kBank (a mapped statement). Pure: no TransactionManager
//! access.
namespace Bank {

//! A balance the user knows for an account on one day (sheet kind "BK").
struct Anchor {
    std::string account;
    std::string day;   // YYYY-MM-DD, the balance at the end of that day
    double eur = 0;
};

//! The EUR a bank row moves: its amount, or for a row in another currency
//! the value converted at its booking day's rate; nullopt without a rate.
std::optional<long double> eurOf(const TransactionData &d);

struct Account {
    std::string name;
    //! Without an anchor the statement's net flow (as if it opened at 0),
    //! else anchored: anchor - the flows up to its day + all flows.
    double balance = 0;
    //! The account's share of the spending views (Flow::spentByAccount).
    double spent = 0;
    double in = 0;
    double out = 0;
    bool anchored = false;
    std::string firstDay;
};

//! One entry per bank account (by name), rows without an EUR value left out; [spentByAccount]
//! = the classified spend per account (absent = 0).
std::vector<Account> accounts(const std::vector<BaseTransaction> &cardTransactions,
                              const std::vector<Anchor> &anchors,
                              const std::map<std::string, double> &spentByAccount = {});

//! The sum of the accounts' balances (the net-worth part).
double total(const std::vector<Account> &accounts);

//! BANK;<account>;<balance>;<spent>;<in>;<out>;<anchored 0|1>;<first day>
//! (the query appends CARDROWS;<card rows that are no bank rows>)
std::vector<std::string> lines(const std::vector<Account> &accounts);

//! BD;<YYYY-MM-DD>;<eur>: the end-of-day balance over all bank accounts,
//! one line per day with a movement (a stock series), anchored like
//! accounts(); an anchor older than the first movement adds the opening
//! balance on the anchor's day as the first line.
std::vector<std::string> series(const std::vector<BaseTransaction> &cardTransactions,
                                const std::vector<Anchor> &anchors);

} // namespace Bank

#endif //NF_TX_CORE_BANK_H
