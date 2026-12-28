#ifndef NF_TX_CORE_FILES_H
#define NF_TX_CORE_FILES_H

#include <filesystem>
#include <string>

namespace FileUtil {

//! The file name [utf8] as the system takes it. Every open, rename and check
//! goes through here: Windows reads a plain char path in its code page, so a
//! folder with an umlaut would not be found.
inline std::filesystem::path pathOf(const std::string &utf8) {
#ifdef _WIN32
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
#else
    return utf8;
#endif
}

} // namespace FileUtil

#endif //NF_TX_CORE_FILES_H
