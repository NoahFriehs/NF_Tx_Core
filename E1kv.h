// The Austrian E1kv (Beilage zur Einkommensteuererklärung für Einkünfte aus
// Kapitalvermögen): the Kennzahlen the tax overview's figures go into, per
// tax year. Informational, not tax advice. The table follows the official
// BMF forms (formulare.bmf.gv.at): E1kv 2021 (Version vom 27.10.2021), 2022
// (12.04.2023), 2023 (11.03.2024), 2024 (02.10.2024), 2025 (27.06.2025),
// 2026 (26.06.2026) -
// the same Kennzahlen for every figure this app computes, except that 2021
// has no crypto point (1.3.5). The old regime's crypto speculation income
// goes on the E1 (2021 / 2022: point 20.2, KZ 801), listed here too.

#ifndef NF_TX_CORE_E1KV_H
#define NF_TX_CORE_E1KV_H

#include <map>
#include <string>
#include <vector>

namespace E1kv {

//! The first and the last form year the table was checked against.
constexpr int kFirstFormYear = 2021;
//! The first form year with the crypto point 1.3.5 (171-176).
constexpr int kFirstCryptoFormYear = 2022;
//! § 31 Abs. 3 EStG: speculation income of a year up to this is tax-free.
constexpr double kSpeculationFreigrenze = 440.0;
constexpr int kLastFormYear = 2026;
//! The first form with the box under 1.3.4 for deemed distributions the OeKB did not publish.
constexpr int kFirstOwnProofYear = 2026;

//! The usual treaty rate of creditable foreign withholding tax on dividends.
constexpr double kCreditableWhtRate = 0.15;

//! The E1kv lines of every year in [taxLines] (Tax::compute's output);
//! [foreignWht] = year -> the entered foreign withholding tax (EUR). Lines:
//!   "KZ;<year>;<code>;<amount>;<ref>" a Kennzahl with a non-zero amount;
//!       ref = the Tax drill-down ref of its rows ("SSELL:2024", "-" = none)
//!       (982 / 995 and 895 / 896 = the derivatives' gains and losses, point
//!       1.3.3; 984 / 998 = the creditable foreign tax)
//!   "KN;<year>;<code>;<arg>" a note: FORM (the year is past the newest
//!       checked form: placed per form <arg>), NOFORM (before the first
//!       checked form: no numbers), WITHHELD (the "mit KESt-Abzug" figures
//!       are final unless the broker used flat values - only for a loss
//!       offset; <arg> = the KESt in KZ 899 on bank interest, which takes no
//!       part in one, "-" = none), LOSS_OFFSET (<arg> = self-declared losses
//!       that could bring back KESt withheld on other income), FOREIGN_WHT (foreign dividends
//!       without an entered withholding tax), WHT_CAPPED (the entry was
//!       capped at 15 % of the foreign dividends, <arg> = the entry),
//!       WHT_LOSS (the same, because losses used up a part of the dividends),
//!       WHT_GROSS (<arg> = the part of the entry on dividends shown gross at
//!       a provider that withholds: in no Kennzahl),
//!       CRYPTO_INCOME (rewards at 0 cost: taxed on sale, KZ 172 needs
//!       lending interest only), FREIGRENZE (all capital income is at most
//!       22 EUR, known in full, and no loss could bring tax back: nothing
//!       needs declaring), and the Tax warnings
//!       INCOMPLETE / DEEMED / NETSALE / UNCOVERED for the year; for the
//!       old regime: SPEC (E1 KZ 801 holds speculation income, taxed at the
//!       progressive rate with the other income), SPEC_FREI (the year's
//!       speculation income is at most 440 EUR: tax-free, <arg> = it),
//!       SPEC_LOSS (a net speculation loss: not offsettable, <arg> = it),
//!       and the Tax warnings OPT2022 / OPT2022ON / OLDREWARD /
//!       LEFTOUT (then never FREIGRENZE: the income is not known in full).
//!       OWN_PROOF (deemed distributions are on the form: from 2026 on it asks
//!       whether they rest on proofs the OeKB did not publish),
//!       NOTAXROW (<arg> = gains at a withholding provider whose file names no
//!       KESt: KZ 899 lacks it).
//!   "KZ;<year>;801;..." the E1 line (speculation income), a positive net.
std::vector<std::string> compute(const std::vector<std::string> &taxLines,
                                 const std::map<int, double> &foreignWht = {});

//! The Kennzahl a taxed security sale of [year] goes into (point 1.3.2 / 1.3.3);
//! 0 = the year is before the first checked form.
int securitySaleKennzahl(int year, bool withheld, bool derivative, double gain);

} // namespace E1kv

#endif //NF_TX_CORE_E1KV_H
