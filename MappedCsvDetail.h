// MappedCsv internals shared by MappedCsvProfile.cpp and MappedCsvParse.cpp.

#ifndef NF_TX_CORE_MAPPEDCSVDETAIL_H
#define NF_TX_CORE_MAPPEDCSVDETAIL_H

#include <cctype>
#include <string>

namespace MappedCsv::detail {

inline std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

inline std::string stripBom(std::string s) {
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);
    return s;
}

} // namespace MappedCsv::detail

#endif // NF_TX_CORE_MAPPEDCSVDETAIL_H
