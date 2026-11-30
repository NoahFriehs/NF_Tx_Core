#ifndef NF_TX_CORE_UTF16_H
#define NF_TX_CORE_UTF16_H

#include <cstddef>
#include <string>

//! UTF-8 <-> UTF-16 for the JNI boundary. The JNI "UTF" calls speak
//! Modified UTF-8 (supplementary characters as two 3-byte surrogates), while
//! the core holds standard UTF-8 from CSV files; crossing as UTF-16 keeps a
//! 4-byte character (an emoji) intact in both directions.

//! Decodes UTF-8 leniently: 4-byte sequences become surrogate pairs, 3-byte
//! encoded surrogates (Modified UTF-8 left in older saves) pass through as
//! the code units they are, `C0 80` is U+0000, anything malformed is U+FFFD.
inline std::u16string utf8ToUtf16(const std::string &in) {
    std::u16string out;
    out.reserve(in.size());
    const auto byteAt = [&in](std::size_t i) { return static_cast<unsigned char>(in[i]); };
    const auto isCont = [&](std::size_t i) { return i < in.size() && (byteAt(i) & 0xC0) == 0x80; };
    std::size_t i = 0;
    while (i < in.size()) {
        const unsigned char b = byteAt(i);
        if (b < 0x80) {
            out.push_back(b);
            i += 1;
        } else if ((b & 0xE0) == 0xC0 && isCont(i + 1)) {
            const char32_t cp = ((b & 0x1F) << 6) | (byteAt(i + 1) & 0x3F);
            out.push_back(cp >= 0x80 || cp == 0 ? static_cast<char16_t>(cp) : u'�');
            i += 2;
        } else if ((b & 0xF0) == 0xE0 && isCont(i + 1) && isCont(i + 2)) {
            const char32_t cp = ((b & 0x0F) << 12) | ((byteAt(i + 1) & 0x3F) << 6) | (byteAt(i + 2) & 0x3F);
            out.push_back(cp >= 0x800 ? static_cast<char16_t>(cp) : u'�');
            i += 3;
        } else if ((b & 0xF8) == 0xF0 && isCont(i + 1) && isCont(i + 2) && isCont(i + 3)) {
            const char32_t cp = ((b & 0x07) << 18) | ((byteAt(i + 1) & 0x3F) << 12) |
                                ((byteAt(i + 2) & 0x3F) << 6) | (byteAt(i + 3) & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                const char32_t v = cp - 0x10000;
                out.push_back(static_cast<char16_t>(0xD800 + (v >> 10)));
                out.push_back(static_cast<char16_t>(0xDC00 + (v & 0x3FF)));
            } else {
                out.push_back(u'�');
            }
            i += 4;
        } else {
            out.push_back(u'�');
            i += 1;
        }
    }
    return out;
}

//! Encodes UTF-16 as standard UTF-8; a lone surrogate becomes U+FFFD.
inline std::string utf16ToUtf8(const char16_t *in, std::size_t length) {
    std::string out;
    out.reserve(length);
    for (std::size_t i = 0; i < length; i++) {
        char32_t cp = in[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < length && in[i + 1] >= 0xDC00 && in[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (in[i + 1] - 0xDC00);
            i++;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

inline std::string utf16ToUtf8(const std::u16string &in) {
    return utf16ToUtf8(in.data(), in.size());
}

#endif //NF_TX_CORE_UTF16_H
