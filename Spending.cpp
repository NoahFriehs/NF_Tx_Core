// See Spending.h for the contract.

#include "Spending.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>

#include "SheetSerde.h"
#include "FileLog.h"
#include "RowSource.h"
#include "Util/Cents.h"
#include "Util/Date.h"
#include "Util/Text.h"
#include "Util/Util.h"

namespace Spending {

namespace {

//! A payment settles within a week; some take a month.
constexpr long long kSettleDays = 7;
constexpr long long kLateSettleDays = 31;

//! One side of a payment that Curve charged to a card.
struct RoutedPay {
    const BaseTransaction *tx = nullptr;
    long long day = 0;
    long long cents = 0;
    std::string currency;
    std::string shop;
    bool paired = false;
};

//! Only a row without a source needs its marks read.
std::string sourceOf(const BaseTransaction &tx) {
    if (!tx.getSource().empty()) return tx.getSource();
    const TransactionData d = tx.getTransactionData();
    return guessRowSource(d.transactionHash, d.notes, d.transactionTypeString, true);
}

//! [tx] as a payment of a card of [sources] whose text says that Curve routed it.
std::optional<RoutedPay> cardSide(const BaseTransaction &tx, const std::set<std::string> &sources) {
    const std::string source = sourceOf(tx);
    if (sources.count(source) == 0) return std::nullopt;
    const TransactionData d = tx.getTransactionData();
    const std::string shop = behindCurve(d.description, d.description);
    if (shop == d.description) return std::nullopt;
    // The Crypto.com card names its currency in the notes; every other card keeps the charged amount and currency.
    const bool cdc = source == RowSourceTag::kCard;
    const long long cents = -Cents::of(static_cast<double>(cdc ? d.nativeAmount : d.amount));
    if (cents <= 0) return std::nullopt;
    const std::string currency = !cdc ? d.currencyType : d.notes.empty() ? "EUR" : d.notes;
    return RoutedPay{&tx, DateUtil::epochDay(d.transactionDate), cents, currency, merchantKey(shop)};
}

//! [tx] as a payment in Curve's own export, charged to whatever card; none
//! when it already stands for a card row.
std::optional<RoutedPay> curveSide(const BaseTransaction &tx) {
    if (tx.isExcludedFromTotals() || sourceOf(tx) != RowSourceTag::kCurve) return std::nullopt;
    const TransactionData d = tx.getTransactionData();
    const long long cents = Cents::of(static_cast<double>(d.amount));
    if (cents <= 0 || !notesCardRow(d.notes).empty()) return std::nullopt;
    return RoutedPay{&tx, DateUtil::epochDay(d.transactionDate), cents, d.currencyType, merchantKey(d.description)};
}

//! Card statements cut a shop's name or add its town: one name starts the other.
bool sameShop(const RoutedPay &a, const RoutedPay &b) {
    const std::string &shorter = a.shop.size() < b.shop.size() ? a.shop : b.shop;
    const std::string &longer = a.shop.size() < b.shop.size() ? b.shop : a.shop;
    if (shorter.empty()) return false;
    return shorter == longer || (shorter.size() >= 4 && longer.compare(0, shorter.size(), shorter) == 0);
}

//! The card charged [card] for what Curve paid with [curve], [lo] to [hi] days
//! before; a day after it is the time zone.
bool samePayment(const RoutedPay &card, const RoutedPay &curve, long long lo, long long hi) {
    const long long days = card.day - curve.day;
    return !card.paired && !curve.paired && card.cents == curve.cents && card.currency == curve.currency && days >= lo && days <= hi;
}

} // namespace

bool namesCurve(const BaseTransaction &tx, const std::set<std::string> &sources) {
    return cardSide(tx, sources).has_value();
}

CurvePairs curvePairs(const std::vector<const BaseTransaction *> &rows, const std::set<std::string> &sources) {
    std::vector<RoutedPay> cards, curves;
    for (const auto *tx: rows)
        if (auto pay = cardSide(*tx, sources)) cards.push_back(std::move(*pay));
    if (cards.empty()) return {};
    for (const auto *tx: rows)
        if (auto pay = curveSide(*tx)) curves.push_back(std::move(*pay));

    CurvePairs pairs;
    const auto pair = [&pairs](RoutedPay &card, RoutedPay &curve) {
        card.paired = curve.paired = true;
        pairs.emplace_back(card.tx, curve.tx);
    };
    const auto byDay = [](const RoutedPay &a, const RoutedPay &b) { return a.day < b.day; };
    std::stable_sort(cards.begin(), cards.end(), byDay);
    std::stable_sort(curves.begin(), curves.end(), byDay);
    // The oldest open payment first: a later card row can still take the later one.
    for (const bool shop: {true, false}) {
        for (auto &card: cards) {
            const auto it = std::find_if(curves.begin(), curves.end(), [&](const RoutedPay &curve) {
                return samePayment(card, curve, -1, kSettleDays) && (!shop || sameShop(card, curve));
            });
            if (it != curves.end()) pair(card, *it);
        }
    }
    // A late one only for the same shop, and only when neither side has another
    // choice: the daily coffee of a month Curve's export does not hold is no late one.
    const auto late = [](const RoutedPay &card, const RoutedPay &curve) {
        return samePayment(card, curve, kSettleDays + 1, kLateSettleDays) && sameShop(card, curve);
    };
    std::vector<std::pair<RoutedPay *, RoutedPay *>> latePairs;
    for (auto &card: cards) {
        RoutedPay *only = nullptr;
        size_t choices = 0;
        for (auto &curve: curves) {
            if (!late(card, curve)) continue;
            ++choices;
            only = &curve;
        }
        if (choices != 1) continue;
        const auto rivals = std::count_if(cards.begin(), cards.end(), [&](const RoutedPay &other) { return late(other, *only); });
        if (rivals == 1) latePairs.emplace_back(&card, only);
    }
    for (const auto &[card, curve]: latePairs) pair(*card, *curve);
    return pairs;
}

CurvePairs keptCurvePairs(const std::vector<BaseTransaction> &cardTransactions) {
    std::vector<const BaseTransaction *> rows;
    rows.reserve(cardTransactions.size());
    for (const auto &tx: cardTransactions) rows.push_back(&tx);
    return curvePairs(rows, {RowSourceTag::kTradeRepublic, RowSourceTag::kMapped});
}

std::vector<SpendRow> rowsFrom(const std::vector<BaseTransaction> &cardTransactions, bool bankRows) {
    std::vector<SpendRow> rows;
    int undated = 0;
    std::set<int> repeated;
    for (const auto &[card, curve]: keptCurvePairs(cardTransactions)) repeated.insert(card->getTransactionId());
    for (const auto &tx: cardTransactions) {
        if (tx.isExcludedFromTotals() || repeated.count(tx.getTransactionId()) > 0) continue;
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
        const bool curve = sourceOf(tx) == RowSourceTag::kCurve;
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
