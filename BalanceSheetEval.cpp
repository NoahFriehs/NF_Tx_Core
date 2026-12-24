// BalanceSheet: the assets total, the price-alert check and the snapshot.
// See BalanceSheet.h for the contract.

#include "BalanceSheet.h"

#include <iterator>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "FileLog.h"

double BalanceSheet::assetsTotal() const {
    double total = 0.0;
    for (const auto &a: assets_) total += a.valueEur;
    return total;
}

std::vector<std::string> BalanceSheet::alertCheck(
        double trackedAssetsEur,
        const std::function<bool(const std::string &, double &)> &currentPrice,
        const std::tm &asOf, bool &stateChangedOut, bool assetsComplete) {
    stateChangedOut = false;
    std::vector<std::string> fired;
    const std::string firedIso = SheetSerde::formatTimestamp(
            asOf.tm_year + 1900, asOf.tm_mon + 1, asOf.tm_mday,
            asOf.tm_hour, asOf.tm_min, asOf.tm_sec);

    // -- The price alerts: the latched crossing automaton
    for (auto &alert: priceAlerts_) {
        double price;
        // A symbol the core no longer holds has NO current price: skip
        // the alert ENTIRELY (untouched - no fire, no disarm, no
        // invented "last price"); the user deletes such an alert.
        if (!currentPrice(alert.symbol, price)) continue;
        // Strict comparisons: sitting exactly ON the threshold is
        // neither above nor below (no fire, no disarm).
        const bool cond = alert.direction == AlertDirection::Above
                                     ? price > alert.thresholdEur
                                     : price < alert.thresholdEur;
        if (!cond) {
            if (alert.fired) {
                // The disarm is STATE, too (it persists, so the next
                // re-crossing fires exactly once more).
                alert.fired = false;
                alert.firedIso.clear();
                stateChangedOut = true;
            }
        } else if (!alert.fired) {
            alert.fired = true;
            alert.firedIso = firedIso;
            stateChangedOut = true;
            std::string line = "FIRED;PRICE;";
            line += alert.id;
            line += ';';
            line += alert.symbol;
            line += ';';
            line += directionToken(alert.direction);
            line += ';';
            line += SheetSerde::formatDecimal(alert.thresholdEur);
            line += ';';
            line += SheetSerde::formatDecimal(price);
            fired.push_back(std::move(line));
        }
    }

    // -- The goal-achieved: the snapshot's GP condition over the SAME
    //    values (never a recomputation)
    const double net = netWorth(trackedAssetsEur, asOf);
    for (const auto &goal: goals_) {
        const double current =
                goal.metric == GoalMetric::NetWorth ? net : trackedAssetsEur;
        // The crossing: progress >= 1 <=> current >= target with a
        // non-degenerate target (the core never divides, and a
        // degenerate target has no crossing and no latch).
        const bool cond = goal.targetEur > 0.0 && current >= goal.targetEur;
        auto it = goalLatches_.find(goal.id);
        if (!cond) {
            // A goal can swing: dropping below the target re-arms the
            // latch automatically (no user edit needed).
            if (it != goalLatches_.end() && assetsComplete) {
                goalLatches_.erase(it);
                stateChangedOut = true;
            }
        } else if (it == goalLatches_.end()) {
            GoalLatch latch;
            latch.fired = true;
            latch.firedIso = firedIso;
            goalLatches_.emplace(goal.id, latch);
            stateChangedOut = true;
            std::string line = "FIRED;GOAL;";
            line += goal.id;
            line += ';';
            line += SheetSerde::escapeField(goal.label);
            line += ';';
            line += metricToken(goal.metric);
            line += ';';
            line += SheetSerde::formatDecimalSigned(current);
            line += ';';
            line += SheetSerde::formatDecimal(goal.targetEur);
            fired.push_back(std::move(line));
        }
        // else: latched and still true - silent (the latch is state).
    }

    // Defensively prune latches of goals that no longer exist (an
    // orphan GA line can only come from a hand-edited store).
    for (auto lt = goalLatches_.begin(); lt != goalLatches_.end();) {
        const bool goalExists = std::any_of(
                goals_.begin(), goals_.end(),
                [&](const Goal &g) { return g.id == lt->first; });
        if (!goalExists) {
            lt = goalLatches_.erase(lt);
            stateChangedOut = true;
        } else {
            ++lt;
        }
    }
    return fired;
}

std::vector<std::string> BalanceSheet::snapshot(double trackedAssetsEur,
                                                const std::tm &asOf) const {
    const double nonFinancial = assetsTotal();
    double liabilities = 0.0;
    for (const auto &l: liabilities_) liabilities += l.balanceAsOf(asOf);
    // SIGNED fields: the TRACKED value (a negative EUR buffer or a
    // negative wallet can make it negative) and the NET (debts above
    // assets). Never clamped, unlike the non-negative line fields (the
    // asset sum and the liability sum are sums of non-negative values).
    const double net = netWorth(trackedAssetsEur, asOf);
    std::string line = "NW;";
    line += SheetSerde::formatDecimalSigned(trackedAssetsEur);
    line += ';';
    line += SheetSerde::formatDecimal(nonFinancial);
    line += ';';
    line += SheetSerde::formatDecimal(liabilities);
    line += ';';
    line += SheetSerde::formatDecimalSigned(net);
    std::vector<std::string> lines;
    lines.push_back(line);
    // One GP line per goal, AFTER the NW line (kinds dispatch, positions
    // are owned by the caller's iteration, never the index).
    for (const auto &g: goals_) {
        // The metric's value from the SAME pass - no recomputation:
        // NET_WORTH reads the net field, ASSETS the tracked field.
        const double current =
                g.metric == GoalMetric::NetWorth ? net : trackedAssetsEur;
        std::string goalLine = "GP;";
        goalLine += g.id;
        goalLine += ';';
        goalLine += SheetSerde::formatDecimalSigned(current);
        goalLine += ';';
        goalLine += SheetSerde::formatDecimal(g.targetEur);
        goalLine += ';';
        if (g.targetEur > 0.0) {
            const double progress = current / g.targetEur;
            goalLine += SheetSerde::formatDecimalSigned(progress);
            goalLine += ';';
            // The crossing: progress >= 1. A degenerate target (<= 0)
            // never crosses - the marker stands, the core never divides.
            goalLine += progress >= 1.0 ? std::string("reached")
                                        : std::string("-");
        } else {
            // progress marker + reached marker: no crossing on a
            // degenerate target.
            goalLine += "-;-";
        }
        lines.push_back(goalLine);
    }
    for (const auto &[day, eur]: sheetValues_)
        lines.push_back("SV;" + day + ";" + SheetSerde::formatDecimalSigned(eur));
    return lines;
}

bool BalanceSheet::recordSheetValue(const std::tm &asOf) {
    double liabilities = 0.0;
    for (const auto &l: liabilities_) liabilities += l.balanceAsOf(asOf);
    const double value = assetsTotal() - liabilities;
    const std::string today = SheetSerde::formatDate(asOf.tm_year + 1900, asOf.tm_mon + 1, asOf.tm_mday);
    // The stored text is the identity: a value that re-formats the same is no change.
    const std::string formatted = SheetSerde::formatDecimalSigned(value);
    bool changed = false;
    const auto it = sheetValues_.find(today);
    if (it == sheetValues_.end() || SheetSerde::formatDecimalSigned(it->second) != formatted) {
        double stored = 0.0;
        SheetSerde::parseDecimal(formatted, stored);
        sheetValues_[today] = stored;
        changed = true;
    }
    std::tm first = asOf;
    first.tm_mday -= kSheetValueDays - 1;
    first.tm_hour = 12;
    first.tm_isdst = -1;
    std::mktime(&first);
    const std::string cutoff = SheetSerde::formatDate(first.tm_year + 1900, first.tm_mon + 1, first.tm_mday);
    // An older month keeps its last record: the periods and charts of a year start from it.
    for (auto old = sheetValues_.begin(); old != sheetValues_.end() && old->first < cutoff;) {
        const auto next = std::next(old);
        if (next != sheetValues_.end() && next->first.compare(0, 7, old->first, 0, 7) == 0) {
            sheetValues_.erase(old);
            changed = true;
        }
        old = next;
    }
    return changed;
}
