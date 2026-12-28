// The save files: the atomic staged write and the readers of every version since v2.

#include "BinaryUtil.h"

#include <memory>
#include <filesystem>
#include <functional>
#include <fstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "FileLog.h"

namespace BinaryUtil {

namespace {

#ifdef _WIN32
// A virus scanner or a backup holds a new file for a moment: worth a short wait.
constexpr int kTries = 20;
constexpr DWORD kPauseMs = 50;
#endif

// Without it a power loss after the rename can leave an empty file.
bool syncToDisk(const std::string &path) {
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    return ok;
#else
    HANDLE file = INVALID_HANDLE_VALUE;
    for (int i = 0; i < kTries && file == INVALID_HANDLE_VALUE; i++) {
        if (i > 0) ::Sleep(kPauseMs);
        file = ::CreateFileW(FileUtil::pathOf(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) return false;
    const bool ok = ::FlushFileBuffers(file) != 0;
    ::CloseHandle(file);
    return ok;
#endif
}

#ifdef _WIN32
// Whether [path] can be replaced: it does not exist, or nobody holds it.
bool replaceable(const std::string &path) {
    for (int i = 0; i < kTries; i++) {
        const HANDLE file = ::CreateFileW(FileUtil::pathOf(path).c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            ::CloseHandle(file);
            return true;
        }
        if (::GetLastError() == ERROR_FILE_NOT_FOUND) return true;
        ::Sleep(kPauseMs);
    }
    return false;
}
#endif

void renameStaged(const std::string &path, std::error_code &ec) {
    std::filesystem::rename(FileUtil::pathOf(path + ".tmp"), FileUtil::pathOf(path), ec);
#ifdef _WIN32
    for (int i = 1; ec && i < kTries; i++) {
        ::Sleep(kPauseMs);
        std::filesystem::rename(FileUtil::pathOf(path + ".tmp"), FileUtil::pathOf(path), ec);
    }
#endif
}

// Atomic file write: header (CURRENT version), callback, sync, rename .tmp
// over the target. [stageOnly] stops before the rename (commitStaged does it).
bool writeFileCurrent(const std::string &path, const std::function<bool(Writer &)> &emit,
                      bool stageOnly = false) {
    const std::string tmpPath = path + ".tmp";
    {
        std::ofstream f(FileUtil::pathOf(tmpPath), std::ios::binary | std::ios::trunc);
        if (!f.is_open()) {
            FileLog::e("BinaryUtil", "Error opening file for serialization: " + path);
            return false;
        }
        f.write(kMagic, 4);
        const char v = static_cast<char>(kVersionCurrent);
        f.write(&v, 1);
        Writer w(f);
        if (!emit(w) || !w.ok()) {
            FileLog::e("BinaryUtil", "Serialization failed: " + path);
            f.close();
            discardStaged({path});
            return false;
        }
        f.flush();
        if (!f.good()) {
            FileLog::e("BinaryUtil", "Flush failed: " + path);
            f.close();
            discardStaged({path});
            return false;
        }
    }
    if (!syncToDisk(tmpPath)) {
        FileLog::e("BinaryUtil", "Sync failed: " + path);
        discardStaged({path});
        return false;
    }
    return stageOnly || commitStaged({path});
}

} // namespace

bool commitStaged(std::initializer_list<std::string> paths) {
#ifdef _WIN32
    // Asked before the first rename: one held file would leave new files beside old ones.
    for (const auto &path: paths) {
        if (replaceable(path)) continue;
        FileLog::e("BinaryUtil", "Another program holds " + path + ": nothing is replaced");
        discardStaged(paths);
        return false;
    }
#endif
    bool ok = true;
    for (const auto &path: paths) {
        std::error_code ec;
        renameStaged(path, ec);
        if (ec) {
            FileLog::e("BinaryUtil", "Rename failed for " + path + ": " + ec.message());
            std::filesystem::remove(FileUtil::pathOf(path + ".tmp"), ec);
            ok = false;
        }
    }
    return ok;
}

void discardStaged(std::initializer_list<std::string> paths) {
    for (const auto &path: paths) {
        std::error_code ec;
        std::filesystem::remove(FileUtil::pathOf(path + ".tmp"), ec);
    }
}

bool writeWalletStore(const std::string &path, const std::vector<WalletStruct> &in,
                      bool stageOnly, int64_t saveNumber) {
    return writeFileCurrent(path, [&in, saveNumber](Writer &w) {
        w.count(in.size());
        for (const auto &wallet: in) writeWallet(w, wallet);
        w.i64(saveNumber);
        return w.ok();
    }, stageOnly);
}

bool writeStateFile(const std::string &path, const TransactionManagerState &st,
                    bool stageOnly) {
    // The v5 and v6 tail sections (the user-owned balance-sheet text, then
    // the restored-base flag and the unbooked bucket rows) ride the
    // version byte, so an older reader never sees them and a reader can
    // only meet them in a file of that version - same mechanism as the v4
    // record flag.
    return writeFileCurrent(path, [&st](Writer &w) {
        w.u8(static_cast<uint8_t>((st.hasTxData ? 1 : 0) | (st.hasCardTxData ? 2 : 0) |
                                         (st.isReadyFlag ? 4 : 0)));
        w.i32(st.txIdCounter);
        w.i32(st.walletIdCounter);
        w.count(st.currencies.size());
        for (const auto &currency: st.currencies) w.string(currency);
        w.count(st.cardTxTypes.size());
        for (const auto &type: st.cardTxTypes) w.string(type);
        w.string(st.balanceSheetText);
        w.u8(static_cast<uint8_t>(st.restoredBase ? 1 : 0));
        for (const auto *rows: {&st.unbookedTransactions, &st.unbookedCardTransactions}) {
            w.count(rows->size());
            for (const auto &tx: *rows) writeTransaction(w, toTransactionData(tx));
        }
        w.i64(st.saveNumber);
        return w.ok();
    }, stageOnly);
}

int readWalletStore(const std::string &path, std::vector<WalletStruct> &out, int64_t *saveNumber) {
    out.clear();
    int64_t number = 0;
    if (saveNumber != nullptr) *saveNumber = 0;
    Reader r;
    if (!r.open(path)) return 0;
    const int version = r.peekVersion();
    if (version == 0) return 0;
    if (version >= kVersionV3) {
        // The record layout follows the file's OWN version (the v3 record
        // has one flag byte, the v4 two). kMinWalletSize bounds even a
        // wallet with zero transactions, so any real file can hold at
        // least as many wallets as `count` allows.
        const TxRecordLayout layout = txLayoutOf(version);
        const uint32_t count = r.count(static_cast<int>(kMinWalletSize));
        if (!r.ok()) return 0;
        FileLog::d("BinaryUtil", "Reading v" + std::to_string(version) + " wallet store " + path);
        bool complete = true;
        for (uint32_t i = 0; i < count; i++) {
            WalletStruct w;
            if (!readWalletBody(r, w, layout)) {
                // A mid-record failure leaves a HALF-READ store: past the
                // failed record the stream is misaligned (a version/layout
                // mismatch surfaces exactly here, and so does corruption).
                // The remainder is unusable, so the store reads as
                // unreadable - never a silent half-state (the loader
                // treats the store as absent; the app's guarded re-import
                // is the recovery).
                complete = false;
                break;
            }
            out.push_back(std::move(w));
        }
        if (complete && version >= kVersionV10) complete = r.i64(number);
        if (saveNumber != nullptr) *saveNumber = number;
        if (!complete || !r.ok()) {
            FileLog::e("BinaryUtil",
                       "Wallet store " + path + " (v" + std::to_string(version) +
                               ") failed mid-record; treating the store as unreadable");
            out.clear();
            return 0;
        }
        return version;
    }
    // v2: native u64 count, then raw structs
    uint64_t count64 = 0;
    r.nativeUint64(count64);
    const size_t holdable = r.remaining() / sizeof(V2::Wallet);
    uint64_t count = count64;
    if (count64 > holdable) {
        FileLog::e("BinaryUtil",
                   "Legacy count " + std::to_string(count64) + " exceeds file content " +
                           std::to_string(holdable) + ", clamping");
        count = holdable;
    }
    FileLog::d("BinaryUtil", "Reading legacy v2 wallet store " + path);
    // On the heap: the struct is larger than an iOS worker thread's stack, and
    // a local would reserve its room on every path, the current formats too.
    const auto v = std::make_unique<V2::Wallet>();
    for (uint64_t i = 0; i < count; i++) {
        if (!r.raw(v.get(), sizeof(*v))) break;
        out.push_back(V2::convertWallet(*v));
    }
    return version;
}

int readStateFile(const std::string &path, TransactionManagerState &st) {
    Reader r;
    if (!r.open(path)) return 0;
    const int version = r.peekVersion();
    if (version == 0) return 0;
    // The state file layout is identical for v3, v4 and v5 up to the card
    // type list; ONLY v5 carries the balance-sheet section at the tail
    // (v3/v4 read it as the empty default - the in-memory upgrade).
    st.balanceSheetText.clear();
    st.restoredBase = false;
    st.saveNumber = 0;
    st.unbookedTransactions.clear();
    st.unbookedCardTransactions.clear();
    if (version >= kVersionV3) {
        uint8_t flags = 0;
        if (!r.u8(flags)) return 0;
        st.hasTxData = (flags & 1) != 0;
        st.hasCardTxData = (flags & 2) != 0;
        st.isReadyFlag = (flags & 4) != 0;
        r.i32(st.txIdCounter);
        r.i32(st.walletIdCounter);
        const uint32_t currencyCount = r.count(4);
        st.currencies.reserve(currencyCount);
        for (uint32_t i = 0; i < currencyCount; i++) {
            std::string s;
            if (!r.string(s)) break;
            st.currencies.push_back(std::move(s));
        }
        const uint32_t typeCount = r.count(4);
        st.cardTxTypes.reserve(typeCount);
        for (uint32_t i = 0; i < typeCount; i++) {
            std::string s;
            if (!r.string(s)) break;
            st.cardTxTypes.push_back(std::move(s));
        }
        if (version >= kVersionV5) {
            // The additive v5 section (the user-owned sheet text). A
            // short file here is the store's usual corrupt verdict: out
            // left default via the return-0 path below.
            std::string sheetText;
            if (!r.string(sheetText)) return 0;
            st.balanceSheetText = std::move(sheetText);
        }
        if (version >= kVersionV6) {
            uint8_t tailFlags = 0;
            if (!r.u8(tailFlags)) return 0;
            st.restoredBase = (tailFlags & 1) != 0;
            for (auto *rows: {&st.unbookedTransactions, &st.unbookedCardTransactions}) {
                const TxRecordLayout rowLayout = txLayoutOf(version);
                const uint32_t n = r.count(static_cast<int>(minTransactionSize(rowLayout)));
                rows->reserve(n);
                for (uint32_t i = 0; i < n; i++) {
                    TransactionData tx;
                    if (!readTransaction(r, tx, rowLayout)) return 0;
                    rows->push_back(tx.getTransactionStruct());
                }
            }
        }
        if (version >= kVersionV10 && !r.i64(st.saveNumber)) return 0;
        if (!r.ok()) return 0;
    } else {
        V2::State v;
        if (!r.raw(&v, sizeof(v))) return 0;
        st.hasTxData = v.hasTxData;
        st.hasCardTxData = v.hasCardTxData;
        st.isReadyFlag = v.isReadyFlag;
        st.txIdCounter = v.txIdCounter;
        st.walletIdCounter = v.walletIdCounter;
        for (int i = 0; i < V2::kMaxWallets; i++) {
            if (v.currencies[i][0] == '\0') break;
            st.currencies.push_back(V2::textOf(v.currencies[i]));
        }
        for (int i = 0; i < V2::kMaxWallets; i++) {
            if (v.cardTxTypes[i][0] == '\0') break;
            st.cardTxTypes.push_back(V2::textOf(v.cardTxTypes[i]));
        }
    }
    return version;
}

} // namespace BinaryUtil
