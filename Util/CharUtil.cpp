
#include "CharUtil.h"
#include "../FileLog.h"
#include <cstdio>

void stringToCharArray(char *destination, size_t size, const std::string &src) {
    if (destination == nullptr || size == 0) return;
    if (src.size() >= size) {
        FileLog::w("CharUtil",
                   "String truncated from " + std::to_string(src.size()) + " to " +
                   std::to_string(size - 1) + " characters");
    }
    // snprintf is bounded by size and always NUL-terminates.
    std::snprintf(destination, size, "%s", src.c_str());
}
