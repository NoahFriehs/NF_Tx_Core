#ifndef NF_TX_CORE_RHYTHM_H
#define NF_TX_CORE_RHYTHM_H

#include <algorithm>
#include <cmath>
#include <vector>

//! When payments return: the days between them and whether those are a rhythm.
namespace Rhythm {

//! The middle value, 0 for none.
inline double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

//! The days between payments given in day order.
inline std::vector<double> gapsOf(const std::vector<long long> &days) {
    std::vector<double> gaps;
    for (size_t i = 1; i < days.size(); ++i) gaps.push_back(static_cast<double>(days[i] - days[i - 1]));
    return gaps;
}

inline bool weekly(double gap) { return gap >= 5 && gap <= 9; }
inline bool monthly(double gap) { return gap >= 25 && gap <= 35; }

//! How far a gap may be from an interval that is no calendar one.
constexpr double kNear = 0.35;

//! Intervals that random days explain with more than this chance are none.
constexpr double kMaxChance = 0.1;

//! The chance that payments on random days, as many in the same time, lie as
//! close to [usual] as [gaps] do.
inline double chance(const std::vector<double> &gaps, double usual) {
    if (gaps.empty()) return 1.0;
    const double low = usual * (1 - kNear), high = usual * (1 + kNear);
    double sum = 0;
    size_t near = 0;
    for (double g: gaps) {
        sum += g;
        if (g >= low && g <= high) ++near;
    }
    // Each day is as likely as the next: a gap longer than n days has the chance (1 - perDay)^n.
    const double perDay = 1.0 / std::max(1.0, sum / static_cast<double>(gaps.size()));
    const double one = std::pow(1 - perDay, std::max(0.0, std::ceil(low) - 1)) - std::pow(1 - perDay, std::floor(high));
    // The usual gap is one of them and always fits.
    const size_t others = gaps.size() - 1, needed = near > 0 ? near - 1 : 0;
    double ways = 1, total = 0;
    for (size_t k = 0; k <= others; ++k) {
        if (k >= needed)
            total += ways * std::pow(one, static_cast<double>(k)) * std::pow(1 - one, static_cast<double>(others - k));
        ways = ways * static_cast<double>(others - k) / static_cast<double>(k + 1);
    }
    return total;
}

inline bool byChance(const std::vector<double> &gaps, double usual) { return chance(gaps, usual) > kMaxChance; }

} // namespace Rhythm

#endif //NF_TX_CORE_RHYTHM_H
