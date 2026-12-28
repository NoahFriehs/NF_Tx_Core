// The save-file header constants and the little-endian Writer / Reader.

#ifndef NF_TX_CORE_BINARYIO_H
#define NF_TX_CORE_BINARYIO_H

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>

#include "FileLog.h"

namespace BinaryUtil {

inline constexpr char kMagic[4] = {'C', 'W', 'C', 'P'};
inline constexpr uint8_t kVersionV2 = 2;
// First portable layout: ONE flag byte in the transaction record.
// Read-only legacy (see the header version history).
inline constexpr uint8_t kVersionV3 = 3;
// + the excludedFromTotals flag byte in the record. Read-only legacy.
inline constexpr uint8_t kVersionV4 = 4;
// Current: + the user-owned balance-sheet section in the state file (the
// transaction/wallet layout unchanged from v4).
inline constexpr uint8_t kVersionV5 = 5;
// Current: + the restored-base flag and the unbooked bucket rows in the
// state file (the transaction/wallet layout unchanged from v4).
inline constexpr uint8_t kVersionV6 = 6;
// Current: the transaction record gained a trailing string - the row's
// source (RowSource.h). Older rows read with "" and get it guessed on load.
inline constexpr uint8_t kVersionV7 = 7;
// The transaction record gained a second trailing string - a bank
// row's party (MappedCsv::partyValue). Older rows read with "".
inline constexpr uint8_t kVersionV8 = 8;
// + one byte in the record, what a copy of a row stands for
// (CopyRole). Older rows get it guessed on load.
inline constexpr uint8_t kVersionV9 = 9;
// Current: every file ends with the number of the save it belongs to (the
// records unchanged from v9). Older files have none.
inline constexpr uint8_t kVersionV10 = 10;
inline constexpr uint8_t kVersionCurrent = kVersionV10;

// The transaction record layout of a readable file version (v2 is
// converted struct-by-struct and never reaches the record reader).
enum class TxRecordLayout { V3, V4, V7, V8, V9 };

// The v4, v5 and v6 records are byte-identical (v5 and v6 only touch the
// STATE file), so all ride the V4 record layout; v7 appends the source,
// v8 the party, v9 the copy role.
inline TxRecordLayout txLayoutOf(int version) {
    if (version >= kVersionV9) return TxRecordLayout::V9;
    if (version >= kVersionV8) return TxRecordLayout::V8;
    if (version >= kVersionV7) return TxRecordLayout::V7;
    return version >= kVersionV4 ? TxRecordLayout::V4 : TxRecordLayout::V3;
}

// ---------------------------------------------------------------------------
// Low-level little-endian writer
// ---------------------------------------------------------------------------
class Writer {
public:
    explicit Writer(std::ofstream &f) : f_(f) {}

    bool ok() const { return f_.good(); }

    void u8(uint8_t v) {
        char c = static_cast<char>(v);
        f_.write(&c, 1);
    }

    void u32(uint32_t v) {
        char b[4];
        for (int i = 0; i < 4; i++) b[i] = static_cast<char>((v >> (8 * i)) & 0xFF);
        f_.write(b, 4);
    }

    void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }

    void i64(int64_t v) {
        char b[8];
        for (int i = 0; i < 8; i++) b[i] = static_cast<char>((static_cast<uint64_t>(v) >> (8 * i)) & 0xFF);
        f_.write(b, 8);
    }

    void f64(double v) {
        uint64_t bits;
        std::memcpy(&bits, &v, sizeof(bits));
        i64(static_cast<int64_t>(bits));
    }

    void raw(const void *p, size_t n) { f_.write(static_cast<const char *>(p), n); }

    void string(const std::string &s) {
        u32(static_cast<uint32_t>(s.size()));
        if (!s.empty()) raw(s.data(), s.size());
    }

    void count(size_t n) { u32(static_cast<uint32_t>(n)); }

    std::ofstream &f_;
};

// ---------------------------------------------------------------------------
// Low-level little-endian reader. Bounds for size-prefixed reads come from
// the remaining file bytes, so a corrupt length can neither over-allocate
// nor stall.
// ---------------------------------------------------------------------------
class Reader {
public:
    bool open(const std::string &path) {
        f_.open(FileUtil::pathOf(path), std::ios::binary);
        if (!f_.is_open()) {
            FileLog::e("BinaryUtil", "Cannot open " + path);
            return false;
        }
        f_.seekg(0, std::ios::end);
        size_ = static_cast<size_t>(f_.tellg());
        f_.seekg(0, std::ios::beg);
        return true;
    }

    bool ok() const { return ok_; }
    size_t remaining() const { return pos_ <= size_ ? size_ - pos_ : 0; }

    // Read the CWCP header. Returns the version (2 to kVersionCurrent) or 0, and on
    // success leaves the stream positioned right after the header. For
    // v2 the long double ABI of the writing machine is validated here.
    int peekVersion() {
        char magic[4] = {0};
        if (!raw(magic, 4) || std::memcmp(magic, kMagic, 4) != 0) {
            FileLog::w("BinaryUtil", f_.is_open() ? "Bad magic, treating file as corrupt"
                                                  : "Missing file, treating as empty");
            return 0;
        }
        uint8_t version = 0;
        if (!raw(&version, 1)) return 0;
        if (version > kVersionCurrent) {
            FileLog::w("BinaryUtil", "Unsupported version " + std::to_string(version));
            return 0;
        }
        if (version >= kVersionV3) {
            return version;
        }
        // v2 header layout: [magic][int version][int longDoubleSize]
        // the version int starts one byte before the version byte we read,
        // so back up one byte and take both ints in a single raw read.
        f_.seekg(-1, std::ios::cur);
        pos_ = (pos_ >= 5) ? pos_ - 1 : 0;
        char buf[8] = {0};
        if (!raw(buf, 8)) return 0;
        int longDoubleSize = 0;   // second int of the v2 header
        for (int i = 0; i < 4; i++) {
            longDoubleSize |= static_cast<int>(
                    static_cast<unsigned char>(buf[4 + i])) << (8 * i);   // native LE int, as written
        }
        if (longDoubleSize != static_cast<int>(sizeof(long double))) {
            FileLog::e("BinaryUtil",
                       "Legacy file written by a different long double ABI (" +
                               std::to_string(longDoubleSize) + " vs " +
                               std::to_string(sizeof(long double)) +
                               "), not portable");
            ok_ = false;
            return 0;
        }
        return version;
    }

    bool raw(void *p, size_t n) {
        if (n > remaining()) {
            fail("truncated read");
            return false;
        }
        f_.read(static_cast<char *>(p), n);
        return finish(n);
    }

    bool u8(uint8_t &v) {
        char c;
        if (!raw(&c, 1)) return false;
        v = static_cast<unsigned char>(c);
        return true;
    }

    bool u32(uint32_t &v) {
        char b[4];
        if (!raw(b, 4)) return false;
        v = 0;
        for (int i = 0; i < 4; i++) v |= static_cast<uint32_t>(static_cast<unsigned char>(b[i])) << (8 * i);
        return true;
    }

    // Native-endian read of a field that v2 stored as a raw struct member.
    bool nativeUint64(uint64_t &v) {
        return raw(&v, sizeof(v));
    }

    bool i64(int64_t &v) {
        unsigned char b[8];
        if (!raw(b, 8)) return false;
        uint64_t bits = 0;
        for (int i = 0; i < 8; i++) bits |= static_cast<uint64_t>(b[i]) << (8 * i);
        v = static_cast<int64_t>(bits);
        return true;
    }

    bool i32(int32_t &v) {
        uint32_t u = 0;
        if (!u32(u)) return false;
        v = static_cast<int32_t>(u);
        return true;
    }

    bool f64(double &v) {
        char b[8];
        if (!raw(b, 8)) return false;
        uint64_t bits = 0;
        for (int i = 0; i < 8; i++) bits |= static_cast<uint64_t>(static_cast<unsigned char>(b[i])) << (8 * i);
        std::memcpy(&v, &bits, sizeof(v));
        return true;
    }

    bool string(std::string &s) {
        uint32_t n = 0;
        if (!u32(n)) return false;
        // A string longer than the rest of the file is corrupt data, not
        // memory it can address - reject before allocating.
        if (static_cast<size_t>(n) > remaining()) {
            fail("string longer than remaining file");
            return false;
        }
        s.resize(n);
        return n == 0 || raw(s.data(), n);
    }

    // Element count of a following list. More elements than the remaining
    // bytes can hold at minElementSize bytes each is a cut or corrupt file:
    // a read failure, never a shorter list.
    uint32_t count(int minElementSize) {
        uint32_t n = 0;
        if (!u32(n)) {
            ok_ = false;
            return 0;
        }
        const size_t holdable =
                (minElementSize > 0) ? remaining() / static_cast<size_t>(minElementSize)
                                     : remaining();
        if (n > holdable) {
            fail("item count " + std::to_string(n) + ", the file only holds " + std::to_string(holdable));
            return 0;
        }
        return n;
    }

    size_t position() const { return pos_; }

private:
    bool finish(size_t n) {
        if (f_.gcount() != static_cast<std::streamsize>(n)) {
            fail("short read");
            return false;
        }
        pos_ += n;
        return true;
    }

    void fail(const std::string &reason) {
        if (ok_) FileLog::e("BinaryUtil", "Read error: " + reason);
        ok_ = false;
    }

    std::ifstream f_;
    size_t size_ = 0;
    size_t pos_ = 0;
    bool ok_ = true;
};

} // namespace BinaryUtil

#endif // NF_TX_CORE_BINARYIO_H
