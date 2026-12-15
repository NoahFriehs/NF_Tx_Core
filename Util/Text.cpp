#include "Text.h"

#include <cctype>

namespace TextUtil {

std::string lower(std::string s) {
    for (char &c: s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string upper(std::string s) {
    for (char &c: s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> splitRaw(std::string_view s, char sep) {
    std::vector<std::string> fields;
    size_t start = 0;
    while (true) {
        const size_t end = s.find(sep, start);
        fields.emplace_back(s.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) return fields;
        start = end + 1;
    }
}

std::string plainSpaces(std::string s) {
    for (const char *space: {"\xC2\xA0", "\xE2\x80\xAF", "\xE2\x80\x89"}) {
        const std::string sp(space);
        for (size_t at = s.find(sp); at != std::string::npos; at = s.find(sp, at + 1)) s.replace(at, sp.size(), " ");
    }
    return s;
}

double parseGermanDecimal(const std::string &s) {
    std::string n;
    for (char c: s) {
        if (c == '.') continue;
        n += c == ',' ? '.' : c;
    }
    return std::stod(n);
}

} // namespace TextUtil
