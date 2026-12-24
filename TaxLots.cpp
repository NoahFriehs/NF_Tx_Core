// Tax: the lot pool - FIFO Alt lots and the moving-average Neu pool.

#include "TaxDetail.h"

#include <algorithm>

namespace Tax::detail {

namespace {

//! Oldest first by the day the coins were bought, whenever they reached this wallet.
void insertByDay(Holding &h, Lot lot) {
    const auto at = std::upper_bound(h.lots.begin(), h.lots.end(), lot.day,
                                     [](long day, const Lot &l) { return day < l.day; });
    h.lots.insert(at, std::move(lot));
}

void emptied(Holding &h) {
    h.neuQty = 0;   // rounding dust
    h.neuCost = 0;
    h.neuUnpriced.clear();
}

} // namespace

Consumed consume(Holding &h, double qty, long specFrom, bool neuFirst) {
    Consumed c;
    double left = qty;
    // Takes up to [left] from [lot]; true = the lot is used up.
    auto take = [&](Lot &lot) {
        const double part = std::min(left, lot.qty);
        if (lot.alt) {
            const double cost = lot.qty > 0 ? lot.altCost * part / lot.qty : 0;
            lot.altCost -= cost;
            if (lot.day >= specFrom) {
                c.specAltCost += cost;
                c.specAltQty += part;
                c.unpriced.insert(lot.unpriced.begin(), lot.unpriced.end());
            } else {
                if (c.altQty == 0) c.oldestAltDay = lot.day;
                c.altCost += cost;
                c.altQty += part;
            }
        } else {
            const double basis = h.neuQty > 0 ? h.neuCost * part / h.neuQty : 0;
            c.neuBasis += basis;
            c.neuQty += part;
            c.unpriced.insert(h.neuUnpriced.begin(), h.neuUnpriced.end());
            h.neuCost -= basis;
            h.neuQty -= part;
        }
        lot.qty -= part;
        left -= part;
        return lot.qty <= 1e-12;
    };
    if (neuFirst) {
        for (auto it = h.lots.begin(); it != h.lots.end() && left > 1e-12;) {
            if (!it->alt && take(*it)) it = h.lots.erase(it);
            else ++it;
        }
    }
    while (left > 1e-12 && !h.lots.empty()) {
        if (take(h.lots.front())) h.lots.pop_front();
    }
    if (h.lots.empty()) emptied(h);
    // A remainder this small is the float residue of earlier part-sales and
    // swaps, not a sale beyond the known buys.
    const double dust = std::max(1e-12, qty * 1e-9);
    c.uncovered = left > dust ? left : 0.0;
    return c;
}

void merge(Consumed &a, const Consumed &b) {
    if (b.altQty > 0 && (a.altQty == 0 || b.oldestAltDay < a.oldestAltDay)) a.oldestAltDay = b.oldestAltDay;
    a.altQty += b.altQty;
    a.altCost += b.altCost;
    a.neuQty += b.neuQty;
    a.neuBasis += b.neuBasis;
    a.specAltQty += b.specAltQty;
    a.specAltCost += b.specAltCost;
    a.unpriced.insert(b.unpriced.begin(), b.unpriced.end());
    a.uncovered = b.uncovered;
}

double moveLots(Holding &from, Holding &to, double qty) {
    double left = qty;
    while (left > 1e-12 && !from.lots.empty()) {
        Lot &lot = from.lots.front();
        const double part = std::min(left, lot.qty);
        if (lot.alt) {
            const double cost = lot.qty > 0 ? lot.altCost * part / lot.qty : 0;
            lot.altCost -= cost;
            insertByDay(to, {lot.day, part, true, cost, lot.unpriced});
        } else {
            const double basis = from.neuQty > 0 ? from.neuCost * part / from.neuQty : 0;
            from.neuCost -= basis;
            from.neuQty -= part;
            insertByDay(to, {lot.day, part, false, 0});
            to.neuUnpriced.insert(from.neuUnpriced.begin(), from.neuUnpriced.end());
            to.neuQty += part;
            to.neuCost += basis;
        }
        lot.qty -= part;
        left -= part;
        if (lot.qty <= 1e-12) from.lots.pop_front();
    }
    if (from.lots.empty()) emptied(from);
    return left > std::max(1e-12, qty * 1e-9) ? left : 0.0;
}

void acquire(Holding &h, long day, double qty, double cost, bool forceNeu, const Unpriced &unpriced) {
    if (qty <= 0) return;
    const bool alt = !forceNeu && day < kNeuFromDay;
    insertByDay(h, {day, qty, alt, alt ? cost : 0, alt ? unpriced : Unpriced{}});
    if (!alt) {
        h.neuUnpriced.insert(unpriced.begin(), unpriced.end());
        h.neuQty += qty;
        h.neuCost += cost;
    }
}

} // namespace Tax::detail
