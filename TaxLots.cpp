// Tax: the lot pool - FIFO Alt lots and the moving-average Neu pool.

#include "TaxDetail.h"

#include <algorithm>

namespace Tax::detail {

Consumed consume(Holding &h, double qty, long specFrom) {
    Consumed c;
    double left = qty;
    while (left > 1e-12 && !h.lots.empty()) {
        Lot &lot = h.lots.front();
        const double part = std::min(left, lot.qty);
        if (lot.alt) {
            const double cost = lot.qty > 0 ? lot.altCost * part / lot.qty : 0;
            lot.altCost -= cost;
            if (lot.day >= specFrom) {
                c.specAltCost += cost;
                c.specAltQty += part;
            } else {
                if (c.altQty == 0) c.oldestAltDay = lot.day;
                c.altCost += cost;
                c.altQty += part;
            }
        } else {
            const double basis = h.neuQty > 0 ? h.neuCost * part / h.neuQty : 0;
            c.neuBasis += basis;
            c.neuQty += part;
            h.neuCost -= basis;
            h.neuQty -= part;
        }
        lot.qty -= part;
        left -= part;
        if (lot.qty <= 1e-12) h.lots.pop_front();
    }
    if (h.lots.empty()) {
        h.neuQty = 0;   // rounding dust
        h.neuCost = 0;
    }
    // A remainder this small is the float residue of earlier part-sales and
    // swaps, not a sale beyond the known buys.
    const double dust = std::max(1e-12, qty * 1e-9);
    c.uncovered = left > dust ? left : 0.0;
    return c;
}

void acquire(Holding &h, long day, double qty, double cost, bool forceNeu) {
    if (qty <= 0) return;
    const bool alt = !forceNeu && day < kNeuFromDay;
    h.lots.push_back({day, qty, alt, alt ? cost : 0});
    if (!alt) {
        h.neuQty += qty;
        h.neuCost += cost;
    }
}

} // namespace Tax::detail
