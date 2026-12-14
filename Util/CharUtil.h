
#ifndef NF_TX_CORE_CHARUTIL_H
#define NF_TX_CORE_CHARUTIL_H

#include <cstddef>
#include <string>

//! Copy a string to a char array. The destination is always NUL-terminated
//! and the copy is bounded by `size` bytes.
void stringToCharArray(char *destination, size_t size, const std::string &src);

#endif //NF_TX_CORE_CHARUTIL_H
