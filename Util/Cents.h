#ifndef NF_TX_CORE_CENTS_H
#define NF_TX_CORE_CENTS_H

#include <cmath>

namespace Cents {

//! An amount in whole cents, for comparing and adding up exactly. 0 when it is
//! no amount of money (a damaged file: above a trillion, or not a number):
//! such a value has no cents a long long could hold, negate or add up.
template<typename Real>
long long of(Real amount) {
    if (!(std::fabs(amount) <= Real(1e12))) return 0;
    return std::llround(amount * Real(100));
}

} // namespace Cents

#endif
