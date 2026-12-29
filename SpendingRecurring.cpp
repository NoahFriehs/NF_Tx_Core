// Spending: the recurring-payment detection.

#include "Spending.h"
#include <algorithm>
#include <cmath>
#include "SheetSerde.h"
#include "FileLog.h"
#include "Util/Date.h"
#include "Util/Rhythm.h"

namespace Spending {

using Rhythm::median;

std::vector<std::string> recurring(const std::vector<SpendRow> &rows,
                                   const std::map<std::string, SpendCategory> &overrides,
                                   long long todayEpochDay) {
    std::map<std::string, std::vector<const SpendRow *>> byKey;
    long long dataEnd = 0;
    for (const auto &r: rows) {
        if (r.eur > 0.0) byKey[r.key].push_back(&r);
        dataEnd = std::max(dataEnd, r.epochDay);
    }
    // "Still active" is judged where the export ends: an export that stops
    // in September must not make every subscription look lapsed in November.
    const long long asOf = std::min(todayEpochDay, dataEnd);
    struct Hit {
        double monthly;
        std::string line;
    };
    std::vector<Hit> hits;
    std::map<std::string, size_t> verdicts;
    for (auto &[key, list]: byKey) {
        if (list.size() < 2) continue;
        std::stable_sort(list.begin(), list.end(),
                         [](const SpendRow *a, const SpendRow *b) { return a->epochDay < b->epochDay; });
        std::vector<double> gaps;
        for (size_t i = 1; i < list.size(); ++i) {
            gaps.push_back(static_cast<double>(list[i]->epochDay - list[i - 1]->epochDay));
        }
        // A pause over three times the rhythm - of the whole history and of
        // the run after it - ends a run: a payment that restarted (a paused
        // delivery, an app used steadily again) is judged on its payments
        // since the last pause. Same-day repeats give no rhythm to measure
        // against, so it counts as at least 5 days.
        long long pauseDays = 0;
        size_t paidBefore = 0;
        const double wholeRhythm = std::max(5.0, median(gaps));
        for (size_t i = gaps.size(); i-- > 0;) {
            const std::vector<double> after(gaps.begin() + static_cast<std::ptrdiff_t>(i) + 1, gaps.end());
            if (gaps[i] > 3 * wholeRhythm && (after.empty() || gaps[i] > 3 * median(after))) {
                pauseDays = static_cast<long long>(gaps[i]);
                paidBefore = i + 1;
                list.erase(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(i) + 1);
                gaps.erase(gaps.begin(), gaps.begin() + static_cast<std::ptrdiff_t>(i) + 1);
                break;
            }
        }
        const double gap = gaps.empty() ? 0 : median(gaps);
        // Per candidate: why it was (not) taken - counted per [reason] for
        // the summary line, the detail only at VERBOSE (it names the
        // merchant and its amounts).
        auto verdict = [&](const char *reason, const std::string &outcome) {
            ++verdicts[reason];
            std::string gapList;
            for (size_t i = 0; i < gaps.size() && i < 12; ++i) {
                gapList += (i ? "," : "") + std::to_string(static_cast<long long>(gaps[i]));
            }
            double lo = list.front()->eur, hi = lo;
            for (const auto *r: list) {
                lo = std::min(lo, r->eur);
                hi = std::max(hi, r->eur);
            }
            FileLog::v("Recurring", "'" + key + "' " + std::to_string(list.size()) + " payments, gaps [" +
                                            gapList + "] median " + std::to_string(static_cast<long long>(gap)) +
                                            ", amounts " + SheetSerde::formatCents(lo) + ".." + SheetSerde::formatCents(hi) + ", last " +
                                            DateUtil::isoDay(list.back()->epochDay) +
                                            (pauseDays ? " (since a " + std::to_string(pauseDays) + "-day pause)" : "") +
                                            ": " + outcome);
        };
        struct Cadence {
            const char *name;
            double lo, hi, nominal, perMonth;
        };
        static const Cadence cadences[] = {
                {"WEEKLY", 5, 9, 7, 52.0 / 12.0},
                {"MONTHLY", 25, 35, 30.4375, 1.0},
                {"YEARLY", 350, 380, 365.25, 1.0 / 12.0},
        };
        if (list.size() < 2) {
            verdict("too few", "too few payments since the pause");
            continue;
        }
        const Cadence *cadence = nullptr;
        for (const auto &c: cadences) {
            if (gap >= c.lo && gap <= c.hi) cadence = &c;
        }
        // Any other steady rhythm (a delivery every ~6 weeks): its own
        // interval, the gaps within 35 % of it, and more alike than random days.
        Cadence custom{"DAYS", gap * (1 - Rhythm::kNear), gap * (1 + Rhythm::kNear), std::round(gap), 30.4375 / std::max(1.0, std::round(gap))};
        if (cadence == nullptr && gap >= 10 && gap <= 120) cadence = &custom;
        if (cadence == nullptr) {
            verdict("no rhythm", "no rhythm (median gap outside 5-9 / 10-120 / 350-380 days)");
            continue;
        }
        const bool yearly = cadence->nominal > 300;
        if (list.size() < (yearly ? 2u : 3u)) {
            verdict("too few", "too few payments");
            continue;
        }
        // One odd gap is tolerated per four payments, and none over three
        // times the run's own rhythm: a skipped payment or two is still the
        // rhythm, a months-long hole is not.
        const size_t allowed = list.size() / 4;
        size_t offGaps = 0;
        double widest = 0;
        for (double g: gaps) {
            if (g < cadence->lo || g > cadence->hi) ++offGaps;
            widest = std::max(widest, g);
        }
        if (offGaps > allowed) {
            verdict("off rhythm", std::to_string(offGaps) + " gap(s) off the " + cadence->name + " window");
            continue;
        }
        if (widest > 3 * gap) {
            verdict("hole", "a gap of " + std::to_string(static_cast<long long>(widest)) + " days, over three times the rhythm");
            continue;
        }
        // A merchant paid often before its pause has come back: its few payments since are no chance visits.
        constexpr size_t kPaidOften = 6;
        if (cadence == &custom && paidBefore < kPaidOften && Rhythm::byChance(gaps, gap)) {
            verdict("by chance", "gaps that random days explain as well");
            continue;
        }
        std::vector<double> amounts;
        for (const auto *r: list) amounts.push_back(r->eur);
        const double typical = median(amounts);
        size_t offAmounts = 0;
        for (double a: amounts) {
            if (std::fabs(a - typical) > 0.25 * typical) ++offAmounts;
        }
        // Three payments must agree on the amount; from four on the timing
        // carries it and a varying amount is only flagged (orders, usage).
        const bool variable = offAmounts > allowed;
        if (variable && list.size() < 4) {
            verdict("amounts", std::to_string(offAmounts) + " amount(s) more than 25 % off " + SheetSerde::formatCents(typical));
            continue;
        }
        // A steady payment shows its regular charge; a varying one the
        // average, which is what it costs over time.
        double shown = typical;
        if (variable) {
            double sum = 0;
            for (double a: amounts) sum += a;
            shown = sum / static_cast<double>(amounts.size());
        }
        const long long last = list.back()->epochDay;
        long long next = last + static_cast<long long>(std::llround(cadence->nominal));
        if (cadence != &custom && cadence->nominal > 8) {
            // Calendar steps: the same day next month / next year (clamped
            // to the month's length).
            int y, m, d;
            DateUtil::civilFromEpochDay(last, y, m, d);
            // Paid on a short month's last day: the usual day is the latest
            // one of the payments before (the 31st after a 28 February).
            if (d == DateUtil::daysInMonth(y, m)) {
                for (const auto *r: list) {
                    int ry, rm, rd;
                    DateUtil::civilFromEpochDay(r->epochDay, ry, rm, rd);
                    d = std::max(d, rd);
                }
            }
            if (yearly) {
                ++y;
            } else if (++m > 12) {
                m = 1;
                ++y;
            }
            d = std::min(d, DateUtil::daysInMonth(y, m));
            next = DateUtil::epochDay(y, m, d);
        }
        // Lapsed once two payments are missed - or, for a rhythm that has
        // already skipped and slipped, once the wait exceeds its longest gap.
        const long long overdue = std::max(next + static_cast<long long>(std::llround(cadence->nominal)),
                                           last + static_cast<long long>(std::llround(widest)));
        if (asOf > overdue) {
            verdict("lapsed", "lapsed (next was " + DateUtil::isoDay(next) + ")");
            continue;
        }
        verdict("recurring", std::string("RECURRING ") + cadence->name + (variable ? ", variable amount" : ""));
        const SpendRow &first = *list.front();
        hits.push_back({shown * cadence->perMonth,
                        "REC;" + SheetSerde::escapeField(displayMerchant(first.merchant)) + ";" +
                                spendCategoryToken(categoryOf(first, overrides)) + ";" + SheetSerde::formatCents(shown) +
                                ";" + cadence->name + ";" + DateUtil::isoDay(last) + ";" + DateUtil::isoDay(next) + ";" +
                                std::to_string(list.size()) + ";" +
                                std::to_string(std::llround(cadence->nominal)) + ";" + (variable ? "1" : "0")});
    }
    std::stable_sort(hits.begin(), hits.end(),
                     [](const Hit &a, const Hit &b) { return a.monthly > b.monthly; });
    std::string counts;
    for (const auto &[reason, n]: verdicts) counts += (counts.empty() ? "" : ", ") + reason + " " + std::to_string(n);
    FileLog::i("Recurring", std::to_string(byKey.size()) + " merchant(s) of " + std::to_string(rows.size()) +
                                    " card row(s), data until " + DateUtil::isoDay(dataEnd) + ", judged as of " +
                                    DateUtil::isoDay(asOf) + (counts.empty() ? "" : ": " + counts));
    std::vector<std::string> lines;
    for (auto &h: hits) lines.push_back(std::move(h.line));
    return lines;
}

} // namespace Spending
