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

std::string lowerLatin(const std::string &s) {
    std::string out = lower(s);
    // U+00C0 to U+00DE (C3 80..9E) without the multiplication sign.
    for (size_t i = 0; i + 1 < out.size(); ++i) {
        if (static_cast<unsigned char>(out[i]) != 0xC3) continue;
        const auto c = static_cast<unsigned char>(out[i + 1]);
        if (c >= 0x80 && c <= 0x9E && c != 0x97) out[i + 1] = static_cast<char>(c + 0x20);
        ++i;
    }
    return out;
}

bool containsWord(std::string_view text, std::string_view word) {
    const auto isWordChar = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) >= 0x80;
    };
    for (size_t pos = text.find(word); pos != std::string_view::npos; pos = text.find(word, pos + 1)) {
        const size_t end = pos + word.size();
        if ((pos == 0 || !isWordChar(text[pos - 1])) && (end == text.size() || !isWordChar(text[end]))) return true;
    }
    return false;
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
