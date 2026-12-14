#ifndef NF_TX_CORE_IDS_H
#define NF_TX_CORE_IDS_H

#include <cctype>
#include <string_view>

namespace IdUtil {

//! An ISIN's shape: 2 capital letters, 9 capitals or digits, a check
//! digit (the check digit itself is not verified).
inline bool isIsin(std::string_view s) {
    if (s.size() != 12) return false;
    for (size_t i = 0; i < 12; ++i) {
        const char c = s[i];
        const bool letter = c >= 'A' && c <= 'Z';
        const bool digit = c >= '0' && c <= '9';
        if (i < 2 ? !letter : i == 11 ? !digit : !(letter || digit)) return false;
    }
    return true;
}

//! A fund domiciled in Ireland or Luxembourg (the ETF shelves).
inline bool isFundIsin(std::string_view s) {
    return isIsin(s) && (s.starts_with("IE") || s.starts_with("LU"));
}

//! A record id in a core line: 1..64 of [A-Za-z0-9-].
inline bool isValidId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    for (char c: id)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') return false;
    return true;
}

} // namespace IdUtil

#endif //NF_TX_CORE_IDS_H
