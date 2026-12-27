// See Spending.h for the contract.

#include "Spending.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "SheetSerde.h"
#include "FileLog.h"
#include "RowSource.h"
#include "Util/Date.h"
#include "Util/Text.h"

namespace Spending {

std::vector<SpendRow> rowsFrom(const std::vector<BaseTransaction> &cardTransactions, bool bankRows) {
    std::vector<SpendRow> rows;
    int undated = 0;
    for (const auto &tx: cardTransactions) {
        if (tx.isExcludedFromTotals()) continue;
        if (!bankRows && tx.getSource() == RowSourceTag::kBank) continue;
        const TransactionData d = tx.getTransactionData();
        if (d.transactionTypeString == "EUR -> EUR") continue;   // a card top-up
        // A row without a usable date (an empty timestamp parses as 1900)
        // would stretch the month history over a century of empty months.
        const int year = d.transactionDate.tm_year + 1900;
        if (year < kFirstSpendYear || year > kLastSpendYear) {
            ++undated;
            continue;
        }
        // Only a Curve row books the positive funding amount; every other
        // card source (CDC card, manual, mapped, Trade Republic) books its
        // signed cash, a payment negative. The row's source says which; a
        // row without one gets it from its marks.
        const std::string source = tx.getSource().empty()
                                   ? guessRowSource(d.transactionHash, d.notes, d.transactionTypeString, true)
                                   : tx.getSource();
        const bool curve = source == RowSourceTag::kCurve;
        // A Curve row's EUR is the funding amount (its "native" is the
        // foreign-spend amount, in the foreign currency).
        const auto value = static_cast<double>(curve ? d.amount : d.nativeAmount);
        if (!std::isfinite(value) || value == 0.0) continue;
        const double eur = curve ? value : -value;
        // A credit is a refund only when it says so; other credits (top-ups,
        // transfers, cashback) are not spending.
        if (eur < 0.0 && TextUtil::lower(d.description).rfind("refund", 0) != 0) continue;
        SpendRow row;
        row.merchant = d.description;
        row.key = merchantKey(d.description);
        row.year = year;
        row.month = d.transactionDate.tm_mon + 1;
        row.epochDay = DateUtil::epochDay(row.year, row.month, d.transactionDate.tm_mday);
        row.eur = eur;
        row.transactionId = tx.getTransactionId();
        if (curve) {
            const size_t sep = d.notes.find(": ");
            row.exportCategory = sep == std::string::npos ? d.notes : d.notes.substr(0, sep);
        }
        rows.push_back(std::move(row));
    }
    if (undated > 0) {
        FileLog::w("Spending", std::to_string(undated) + " card row(s) dated outside " +
                               std::to_string(kFirstSpendYear) + "-" + std::to_string(kLastSpendYear) +
                               " left out of spending");
    }
    return rows;
}

void applyAliases(std::vector<SpendRow> &rows, const std::map<std::string, std::string> &aliases) {
    for (auto &r: rows) {
        const auto it = aliases.find(r.key);
        if (it != aliases.end()) r.key = it->second;
    }
    // The newest payment's text per group (the later row wins a tie).
    std::map<std::string, const SpendRow *> newest;
    for (const auto &r: rows) {
        auto &n = newest[r.key];
        if (n == nullptr || r.epochDay >= n->epochDay) n = &r;
    }
    std::map<std::string, std::string> names;
    for (const auto &[key, row]: newest) names[key] = row->merchant;
    for (auto &r: rows) r.merchant = names[r.key];
}

SpendCategory categoryOf(const SpendRow &row,
                         const std::map<std::string, SpendCategory> &overrides) {
    const auto it = overrides.find(row.key);
    if (it != overrides.end()) return it->second;
    return categorize(row.keywordText.empty() ? row.merchant : row.merchant + " " + row.keywordText,
                      row.exportCategory);
}

bool parseMonth(const std::string &ym, int &year, int &month) {
    if (ym.size() != 7 || ym[4] != '-') return false;
    for (size_t i: {0, 1, 2, 3, 5, 6}) {
        if (!std::isdigit(static_cast<unsigned char>(ym[i]))) return false;
    }
    year = std::stoi(ym.substr(0, 4));
    month = std::stoi(ym.substr(5, 2));
    return month >= 1 && month <= 12;
}

std::vector<std::string> byCategory(const std::vector<SpendRow> &rows,
                                    const std::map<std::string, SpendCategory> &overrides,
                                    int year, int month) {
    std::map<SpendCategory, std::pair<double, int>> sums;
    for (const auto &r: rows) {
        if (year != 0 && (r.year != year || r.month != month)) continue;
        auto &s = sums[categoryOf(r, overrides)];
        s.first += r.eur;
        if (r.eur > 0.0) ++s.second;
    }
    std::vector<std::string> lines;
    for (SpendCategory c: allSpendCategories()) {
        const auto it = sums.find(c);
        if (it == sums.end()) continue;
        lines.push_back(std::string("CAT;") + spendCategoryToken(c) + ";" + SheetSerde::formatCents(it->second.first) +
                        ";" + std::to_string(it->second.second));
    }
    return lines;
}

double spentIn(const std::vector<SpendRow> &rows,
               const std::map<std::string, SpendCategory> &overrides,
               SpendCategory category, int year, int month) {
    double sum = 0.0;
    for (const auto &r: rows) {
        if (r.year == year && r.month == month && categoryOf(r, overrides) == category) sum += r.eur;
    }
    return sum;
}

std::vector<std::string> history(const std::vector<SpendRow> &rows,
                                 const std::map<std::string, SpendCategory> &overrides,
                                 bool all, SpendCategory category) {
    if (rows.empty()) return {};
    // Months as year * 12 + (month - 1), so the gap months are a plain range.
    std::map<int, double> sums;
    int first = rows.front().year * 12 + rows.front().month - 1;
    int last = first;
    for (const auto &r: rows) {
        const int index = r.year * 12 + r.month - 1;
        first = std::min(first, index);
        last = std::max(last, index);
        if (all || categoryOf(r, overrides) == category) sums[index] += r.eur;
    }
    std::vector<std::string> lines;
    for (int index = first; index <= last; ++index) {
        const auto it = sums.find(index);
        lines.push_back("HIS;" + DateUtil::isoMonth(index / 12, index % 12 + 1) + ";" + SheetSerde::formatCents(it == sums.end() ? 0.0 : it->second));
    }
    return lines;
}

std::vector<std::string> daily(const std::vector<SpendRow> &rows) {
    std::map<long long, double> sums;
    for (const auto &r: rows) sums[r.epochDay] += r.eur;
    std::vector<std::string> lines;
    lines.reserve(sums.size());
    for (const auto &[day, eur]: sums) lines.push_back("DAY;" + DateUtil::isoDay(day) + ";" + SheetSerde::formatCents(eur));
    return lines;
}

std::vector<std::string> merchants(const std::vector<SpendRow> &rows,
                                   const std::map<std::string, SpendCategory> &overrides,
                                   int year, int month) {
    struct Agg {
        std::string merchant;
        //! What its rows count as, by money: it stands under the largest.
        std::map<SpendCategory, double> byCategory;
        double eur = 0.0;
        int payments = 0;
    };
    std::map<std::string, Agg> byKey;
    for (const auto &r: rows) {
        if (year != 0 && (r.year != year || r.month != month)) continue;
        auto [it, fresh] = byKey.emplace(r.key, Agg());
        if (fresh) {
            it->second.merchant = displayMerchant(r.merchant);
        }
        it->second.byCategory[categoryOf(r, overrides)] += r.eur;
        it->second.eur += r.eur;
        if (r.eur > 0.0) ++it->second.payments;
    }
    std::vector<std::pair<std::string, Agg>> sorted(byKey.begin(), byKey.end());
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const auto &a, const auto &b) { return a.second.eur > b.second.eur; });
    std::vector<std::string> lines;
    for (const auto &[key, a]: sorted) {
        const auto main = std::max_element(a.byCategory.begin(), a.byCategory.end(),
                                           [](const auto &x, const auto &y) { return x.second < y.second; });
        lines.push_back("MER;" + SheetSerde::escapeField(a.merchant) + ";" +
                        spendCategoryToken(main->first) + ";" + SheetSerde::formatCents(a.eur) + ";" +
                        std::to_string(a.payments) + ";" + (overrides.count(key) ? "1" : "0"));
    }
    return lines;
}

std::vector<std::string> merchantRows(const std::vector<SpendRow> &rows, const std::string &merchant) {
    // The group by its key: its rows show one text, but a row can carry more than that text.
    const std::string shown = SheetSerde::escapeField(merchant);
    std::map<std::string, std::string> shownAs;
    for (const auto &r: rows) shownAs.emplace(r.key, SheetSerde::escapeField(displayMerchant(r.merchant)));   // as the lines show it
    std::vector<std::string> lines;
    for (const auto &r: rows)
        if (shownAs[r.key] == shown) lines.push_back("MROW;" + std::to_string(r.transactionId));
    return lines;
}

} // namespace Spending
