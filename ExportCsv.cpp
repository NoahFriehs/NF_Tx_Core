#include "ExportCsv.h"
#include "SheetSerde.h"
#include "DataHolder.h"
#include "Transaction/BaseTransaction.h"
#include "Structs.h"
#include "TransactionManager.h"
#include "Wallet/Wallet.h"
#include "RowSource.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <vector>

namespace {

//! One export row: the sort key (wallet name + folded timestamp), the
//! 12 v2 columns and the v3 tail columns after the group column (the
//! primary marker is set once every copy of the group is known).
struct CsvRow {
    std::string walletName;
    long long timeKey = 0;
    std::string head;
    int group = 0;
    std::string tail;
    int score = 0;       // how closely this copy matches its bucket row
    bool primary = false;
};

//! Fold a timestamp into one sortable long (ymdhms, zero-padded fields).
long long foldTime(const std::tm &t) {
    long long key = static_cast<long long>(t.tm_year + 1900);
    key = key * 100 + (t.tm_mon + 1);
    key = key * 100 + t.tm_mday;
    key = key * 100 + t.tm_hour;
    key = key * 100 + t.tm_min;
    key = key * 100 + t.tm_sec;
    return key;
}

//! The shortest decimal that reads back to the same double: a restore
//! must sum the deltas back to the exported totals.
std::string formatExact(long double value) {
    double v = static_cast<double>(value);
    if (!std::isfinite(v)) v = 0.0;
    char buf[40];
    for (int precision = 10; precision <= 17; ++precision) {
        std::snprintf(buf, sizeof(buf), "%.*g", precision, v);
        if (std::strtod(buf, nullptr) == v) break;
    }
    return std::string(buf);
}

//! The tail's free text is percent-encoded, so the tail never holds a
//! raw ';' and is cut off the line by count before the v2 head is read.
std::string encodeTail(const std::string &s) {
    std::string out;
    for (char c: s) {
        switch (c) {
            case '%': out += "%25"; break;
            case ';': out += "%3B"; break;
            case '\n': out += "%0A"; break;
            case '\r': out += "%0D"; break;
            default: out += c;
        }
    }
    return out;
}

std::string decodeTail(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const std::string hex = s.substr(i + 1, 2);
            char *endp = nullptr;
            const long v = std::strtol(hex.c_str(), &endp, 16);
            if (endp == hex.c_str() + 2) {
                out += static_cast<char>(v);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

//! A line break inside a head text column would split the row: it goes
//! out as %0D / %0A. Only these two are encoded, so a '%' that files
//! written before the encoding carry still reads back as itself.
std::string encodeLineBreaks(const std::string &s) {
    std::string out;
    for (char c: s) {
        if (c == '\n') out += "%0A";
        else if (c == '\r') out += "%0D";
        else out += c;
    }
    return out;
}

std::string decodeLineBreaks(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && s[i + 1] == '0' && (s[i + 2] == 'A' || s[i + 2] == 'D')) {
            out += s[i + 2] == 'A' ? '\n' : '\r';
            i += 2;
            continue;
        }
        out += s[i];
    }
    return out;
}

//! A text a spreadsheet would run as a formula ("=...") or read as an open
//! quote: its first character goes out as %XX, and so does a '%' there, so
//! every text comes back as it was.
std::string encodeText(const std::string &s) {
    const std::string out = encodeLineBreaks(s);
    if (out.empty() || std::string_view("=+-@\"%").find(out[0]) == std::string_view::npos) return out;
    char first[4];
    std::snprintf(first, sizeof first, "%%%02X", static_cast<unsigned>(static_cast<unsigned char>(out[0])));
    // A line break in front is encoded already.
    return s[0] == '\n' || s[0] == '\r' ? out : first + out.substr(1);
}

//! A wallet can have no name (a card payment without a description): "-",
//! which encodeText never writes for a name.
constexpr const char *kNoName = "-";

std::string decodeText(const std::string &s) {
    for (const char c: {'=', '+', '-', '@', '"', '%'}) {
        char code[4];
        std::snprintf(code, sizeof code, "%%%02X", static_cast<unsigned>(static_cast<unsigned char>(c)));
        if (s.compare(0, 3, code) == 0) return c + decodeLineBreaks(s.substr(3));
    }
    return decodeLineBreaks(s);
}

//! The 12 v2 columns of one row.
std::string headColumns(const TransactionData &d, const std::string &txKind,
                        const std::string &walletName, const char *kind, const LedgerDelta &delta) {
    char dateBuf[16] = {};
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &d.transactionDate);

    // Exactly-midnight is the core's "no time held" marker (the date-only
    // export forms parse to midnight): it renders EMPTY, a held minute
    // renders HH:MM, held seconds HH:MM:SS.
    std::string timeBuf;
    const std::tm &t = d.transactionDate;
    if (t.tm_hour != 0 || t.tm_min != 0 || t.tm_sec != 0) {
        char tBuf[12] = {};
        std::strftime(tBuf, sizeof(tBuf), t.tm_sec != 0 ? "%H:%M:%S" : "%H:%M", &t);
        timeBuf = tBuf;
    }

    // The symbol column is the token code itself; fiat rows carry none
    // (the core's own fiat table decides).
    // The currency columns are not escaped (the restore anchors on them):
    // a ';' in a bank-supplied card name would shift every later column.
    std::string currency = d.currencyType;
    std::replace(currency.begin(), currency.end(), ';', ',');
    const std::string symbol = BaseTransaction::isFiatCurrency(currency) ? std::string() : currency;

    return std::string(dateBuf) + ";" + timeBuf + ";" + (walletName.empty() ? kNoName : SheetSerde::escapeField(encodeText(walletName))) + ";" +
           kind + ";" + SheetSerde::escapeField(encodeText(txKind)) + ";" +
           SheetSerde::formatDecimalSigned(static_cast<double>(d.amount)) + ";" + currency + ";" +
           symbol + ";" + SheetSerde::escapeField(encodeText(d.description)) + ";" + formatExact(delta.balance) + ";" +
           formatExact(delta.bonus) + ";" + formatExact(delta.spent);
}

//! The v3 tail after the group column, without the primary marker.
std::string tailColumns(const TransactionData &d) {
    const int flags = (d.excludedFromTotals ? 1 : 0) | (d.isOutsideTransaction ? 2 : 0);
    return std::to_string(d.transactionTypeOrdinal) + ";" + encodeTail(d.toCurrencyType) + ";" +
           formatExact(d.toAmount) + ";" + formatExact(d.nativeAmount) + ";" +
           formatExact(d.amountBonus) + ";" + std::to_string(flags) + ";" +
           encodeTail(d.transactionHash) + ";" + encodeTail(d.notes);
}

bool isManual(const BaseTransaction &tx) {
    return RowHash::isManual(tx.getTransactionHash());
}

//! How closely a wallet copy matches the bucket row of its id: 2 = the
//! same row, 1 = same currency and kind (a transfer's inner copy with its
//! EUR value zeroed), 0 = a derived leg (a swap debit, a fee).
int matchScore(const TransactionData &copy, const std::string &copyKind,
               const BaseTransaction *bucketRow) {
    if (bucketRow == nullptr) return 0;
    if (copy.currencyType != bucketRow->getCurrencyType() ||
        copyKind != bucketRow->getTransactionTypeString())
        return 0;
    const bool same = copy.amount == bucketRow->getAmount() &&
                      copy.toAmount == bucketRow->getToAmount() &&
                      copy.nativeAmount == bucketRow->getNativeAmount() &&
                      copy.amountBonus == bucketRow->getAmountBonus();
    return same ? 2 : 1;
}

//! Append one row per transaction of [wallets] (key = the wallet name,
//! the map's sorted order is the contract's stable tie-break) under the
//! kind token [kind] (the core's own wallet partition).
void appendWalletRows(const std::map<std::string, Wallet> &wallets, const char *kind,
                      const std::map<int, const BaseTransaction *> &bucketById,
                      std::vector<CsvRow> &out) {
    for (const auto &entry: wallets) {
        const std::string &name = entry.first;
        const auto txs = entry.second.getTransactions();
        const auto ledger = entry.second.getLedger();
        const bool parallel = ledger.size() == txs.size();
        for (size_t i = 0; i < txs.size(); ++i) {
            const BaseTransaction &tx = txs[i];
            if (isManual(tx)) continue;
            // The getter copy carries the private fields (date,
            // description) that have no per-field accessor. The type
            // STRING comes from the live row: the TransactionData
            // projection only carries the enum ordinal.
            const TransactionData d = tx.getTransactionData();
            const std::string txKind = tx.getTransactionTypeString();

            // A wallet whose ledger could not be rebuilt from a save books
            // by its side (the same fallback as Wallet::removeTransaction).
            LedgerDelta delta;
            if (parallel) {
                delta = ledger[i];
            } else if (entry.second.getIsOutWallet()) {
                delta = {-tx.getAmount(), -tx.getNativeAmount(), 0.0L};
            } else if (!tx.isExcludedFromTotals()) {
                delta = {tx.getAmount(), tx.getNativeAmount(), tx.getAmountBonus()};
            }

            const auto bucket = bucketById.find(d.transactionId);
            CsvRow row;
            row.walletName = name;
            row.timeKey = foldTime(d.transactionDate);
            row.head = headColumns(d, txKind, name, kind, delta);
            row.group = d.transactionId;
            row.tail = tailColumns(d);
            row.score = matchScore(d, txKind, bucket == bucketById.end() ? nullptr : bucket->second);
            out.push_back(std::move(row));
        }
    }
}

//! The bucket rows no wallet holds as parsed (lockups, Earn program events,
//! card types without a wallet, swaps): listed under their currency with no ledger.
void appendUnbookedRows(const std::vector<BaseTransaction> &bucket, const char *kind,
                        const std::set<int> &booked, std::vector<CsvRow> &out) {
    for (const auto &tx: bucket) {
        if (booked.count(tx.getTransactionId()) > 0 || isManual(tx)) continue;
        const TransactionData d = tx.getTransactionData();
        const std::string walletName = d.currencyType.empty() ? "-" : d.currencyType;
        CsvRow row;
        row.walletName = walletName;
        row.timeKey = foldTime(d.transactionDate);
        row.head = headColumns(d, tx.getTransactionTypeString(), walletName, kind, LedgerDelta{});
        row.group = d.transactionId;
        row.tail = tailColumns(d);
        row.primary = true;
        out.push_back(std::move(row));
    }
}

} // namespace

namespace CsvExport {

const char *kHeaderLine =
        "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;"
        "balance_delta;bonus_delta;spent;"
        "group;type;to_currency;to_amount;native_amount;amount_bonus;flags;hash;notes;primary";
const char *kHeaderLineV2 =
        "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;"
        "balance_delta;bonus_delta;spent";
const char *kHeaderLineV1 =
        "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description";
const char *kBalanceSheetMarker = "# balance sheet";

std::string buildCsvFile(TransactionManager &tm, const BalanceSheet &sheet,
                         const std::tm &now) {
    std::map<int, const BaseTransaction *> bucketById;
    for (const auto &tx: tm.getTransactions()) bucketById[tx.getTransactionId()] = &tx;
    for (const auto &tx: tm.getCardTransactions()) bucketById[tx.getTransactionId()] = &tx;

    std::vector<CsvRow> rows;
    // The collection order below is the stable tie-break of the sort:
    // the crypto inner wallets, then the outside wallets, then the card
    // wallets, then the unbooked rows (identical name+date rows keep this
    // order).
    appendWalletRows(tm.getWallets(), "crypto", bucketById, rows);
    appendWalletRows(tm.getOutWallets(), "outside", bucketById, rows);
    appendWalletRows(tm.getCardWallets(), "card", bucketById, rows);

    // One copy per group is the bucket row (the best match, the first on
    // a tie); a restore lists only that one.
    std::map<int, size_t> best;
    for (size_t i = 0; i < rows.size(); ++i) {
        auto [it, fresh] = best.emplace(rows[i].group, i);
        if (!fresh && rows[i].score > rows[it->second].score) it->second = i;
    }
    // A row none of its copies equals (a swap's carry the moved cost as
    // their EUR value) is listed itself, like a row no wallet holds.
    std::set<int> booked;
    for (const auto &[group, index]: best) {
        if (rows[index].score < 2 && bucketById.count(group) > 0 && !isManual(*bucketById.at(group))) continue;
        rows[index].primary = true;
        booked.insert(group);
    }
    appendUnbookedRows(tm.getTransactions(), "unbooked", booked, rows);
    appendUnbookedRows(tm.getCardTransactions(), "unbooked-card", booked, rows);

    std::stable_sort(rows.begin(), rows.end(),
                     [](const CsvRow &a, const CsvRow &b) {
                         if (a.walletName != b.walletName)
                             return a.walletName < b.walletName;
                         return a.timeKey < b.timeKey;
                     });

    // The recorded sheet values are derived: a restore records them again.
    const std::string section = sheet.serialize(now, false);

    std::string out;
    out.reserve(128 + 160 * rows.size() + section.size());
    out += kHeaderLine;
    out += '\n';
    // The group column labels the copies of one row by first appearance in
    // file order, not by the row id: a restore renumbers the ids, and the
    // label keeps export -> restore -> export byte-identical.
    std::map<int, int> label;
    for (const CsvRow &row: rows) {
        const int group = label.emplace(row.group, static_cast<int>(label.size()) + 1).first->second;
        out += row.head;
        out += ';';
        out += std::to_string(group);
        out += ';';
        out += row.tail;
        out += row.primary ? ";1\n" : ";0\n";
    }
    out += kBalanceSheetMarker;
    out += '\n';
    if (!section.empty()) {
        out += section;
        out += '\n';
    }
    const std::string stamp = SheetSerde::formatTimestamp(
            now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min,
            now.tm_sec);
    out += "# exported " + stamp + " by cdcsvparser";
    out += '\n';
    return out;
}

namespace {

std::vector<std::string> splitRaw(const std::string &line) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        const size_t end = line.find(';', start);
        out.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) return out;
        start = end + 1;
    }
}

//! Raw tokens [from, to) back into the field they were split out of.
std::string joinUnescaped(const std::vector<std::string> &t, size_t from, size_t to) {
    std::string raw;
    for (size_t i = from; i < to; ++i) {
        if (i > from) raw += ';';
        raw += t[i];
    }
    std::string out;
    for (size_t i = 0; i < raw.size(); ++i) {
        out += raw[i];
        if (raw[i] == ';' && i + 1 < raw.size() && raw[i + 1] == ';') ++i;
    }
    return out;
}

bool parseNumber(const std::string &s, long double &out) {
    double v = 0;
    if (!SheetSerde::parseDecimal(s, v)) return false;
    out = v;
    return true;
}

} // namespace

bool parseRow(const std::string &line, Row &out, bool withTail) {
    out.hasTail = false;
    if (withTail) {
        // The tail holds no raw ';' (percent-encoded): cut it off by count.
        size_t cut = line.size();
        for (size_t i = 0; i < kTailColumns; ++i) {
            if (cut == 0) return false;
            cut = line.rfind(';', cut - 1);
            if (cut == std::string::npos) return false;
        }
        const std::vector<std::string> tail = splitRaw(line.substr(cut + 1));
        if (tail.size() != kTailColumns) return false;
        char *endp = nullptr;
        out.group = std::strtol(tail[0].c_str(), &endp, 10);
        if (tail[0].empty() || *endp != '\0') return false;
        out.typeOrdinal = std::strtol(tail[1].c_str(), &endp, 10);
        if (tail[1].empty() || *endp != '\0') return false;
        out.toCurrency = decodeTail(tail[2]);
        if (!parseNumber(tail[3], out.toAmount) || !parseNumber(tail[4], out.nativeAmount) ||
            !parseNumber(tail[5], out.amountBonus))
            return false;
        out.flags = std::strtol(tail[6].c_str(), &endp, 10);
        if (tail[6].empty() || *endp != '\0') return false;
        out.hash = decodeTail(tail[7]);
        out.notes = decodeTail(tail[8]);
        if (tail[9] != "0" && tail[9] != "1") return false;
        out.primary = tail[9] == "1";
        out.hasTail = true;
        if (!parseRow(line.substr(0, cut), out, false)) return false;
        out.hasTail = true;
        return true;
    }

    const std::vector<std::string> t = splitRaw(line);
    // date;time;wallet;kind;tx_kind;amount;currency;symbol;description;bal;bonus;spent
    if (t.size() < 12) return false;
    int y = 0, mo = 0, d = 0;
    if (!SheetSerde::parseDate(t[0], y, mo, d)) return false;
    int hh = 0, mm = 0, ss = 0;
    if (!t[1].empty()) {
        const bool minutes = t[1].size() == 5;
        const bool seconds = t[1].size() == 8 && t[1][5] == ':';
        if ((!minutes && !seconds) || t[1][2] != ':' ||
            std::sscanf(t[1].c_str(), "%2d:%2d", &hh, &mm) != 2 || hh > 23 || mm > 59)
            return false;
        if (seconds && (std::sscanf(t[1].c_str() + 6, "%2d", &ss) != 1 || ss > 59)) return false;
    }
    const size_t n = t.size();
    if (!parseNumber(t[n - 3], out.balanceDelta) || !parseNumber(t[n - 2], out.bonusDelta) ||
        !parseNumber(t[n - 1], out.spent))
        return false;

    // Token layout: wallet span from 2, kind at k, tx_kind span, amount at
    // m, currency m+1, symbol m+2, description span from m+3, the three
    // deltas last - every span holds at least one token.
    auto isKind = [](const std::string &s) {
        return s == "crypto" || s == "outside" || s == "card" || s == "unbooked" || s == "unbooked-card";
    };
    size_t k = 3;
    while (k + 9 <= n && !isKind(t[k])) ++k;
    if (k + 9 > n) return false;
    size_t m = k + 2;
    for (; m + 7 <= n; ++m) {
        // amount;currency;symbol: a number whose symbol is empty or
        // repeats the currency.
        if (parseNumber(t[m], out.amount) && (t[m + 2].empty() || t[m + 2] == t[m + 1])) break;
    }
    if (m + 7 > n) return false;

    out.date = std::tm{};
    out.date.tm_year = y - 1900;
    out.date.tm_mon = mo - 1;
    out.date.tm_mday = d;
    out.date.tm_hour = hh;
    out.date.tm_min = mm;
    out.date.tm_sec = ss;
    // An empty column is how earlier builds wrote the wallet without a name.
    const std::string wallet = joinUnescaped(t, 2, k);
    out.wallet = wallet == kNoName ? std::string() : decodeText(wallet);
    out.walletKind = t[k];
    out.txKind = decodeText(joinUnescaped(t, k + 1, m));
    out.currency = t[m + 1];
    out.description = decodeText(joinUnescaped(t, m + 3, n - 3));
    return true;
}

} // namespace CsvExport
