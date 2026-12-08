// The Austrian E1kv (Beilage zur Einkommensteuererklärung für Einkünfte aus
// Kapitalvermögen): the Kennzahlen the tax overview's figures go into, per
// tax year. Informational, not tax advice. The table follows the official
// BMF forms (formulare.bmf.gv.at): E1kv 2023 (Version vom 11.03.2024),
// 2024 (02.10.2024), 2025 (27.06.2025) - the same Kennzahlen for every
// figure this app computes.

#ifndef NF_TX_CORE_E1KV_H
#define NF_TX_CORE_E1KV_H

#include <map>
#include <string>
#include <vector>

namespace E1kv {

//! The first and the last form year the table was checked against.
constexpr int kFirstFormYear = 2023;
constexpr int kLastFormYear = 2025;

//! The usual treaty rate of creditable foreign withholding tax on dividends.
constexpr double kCreditableWhtRate = 0.15;

//! The E1kv lines of every year in [taxLines] (Tax::compute's output);
//! [foreignWht] = year -> the entered foreign withholding tax (EUR). Lines:
//!   "KZ;<year>;<code>;<amount>;<ref>" a Kennzahl with a non-zero amount;
//!       ref = the Tax drill-down ref of its rows ("SSELL:2024", "-" = none)
//!   "KN;<year>;<code>;<arg>" a note: FORM (the year is past the newest
//!       checked form: placed per form <arg>), NOFORM (before the first
//!       checked form: no numbers), WITHHELD (the "mit KESt-Abzug" figures
//!       are final - only for a loss offset), FOREIGN_WHT (foreign dividends
//!       without an entered withholding tax), WHT_CAPPED (the entry was
//!       capped at 15 % of the foreign dividends, <arg> = the entry),
//!       CRYPTO_INCOME (rewards at 0 cost: taxed on sale, KZ 172 needs
//!       lending interest only), FREIGRENZE (the self-declared total is at
//!       most 22 EUR: nothing needs declaring), and the Tax warnings
//!       INCOMPLETE / DEEMED / NETSALE / UNCOVERED for the year.
std::vector<std::string> compute(const std::vector<std::string> &taxLines,
                                 const std::map<int, double> &foreignWht = {});

} // namespace E1kv

#endif //NF_TX_CORE_E1KV_H
