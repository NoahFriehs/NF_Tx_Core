#include "ExportCsv.h"
#include "BalanceSheet.h"
#include "DataHolder.h"
#include "Transaction/BaseTransaction.h"
#include "Structs.h"
#include "TransactionManager.h"
#include "Wallet/Wallet.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

namespace {

//! One export row: the sort key (wallet name + folded timestamp) plus
//! the already-built 9-column line.
struct CsvRow {
    std::string walletName;
    long long timeKey = 0;
    std::string line;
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

//! Append one row per transaction of [wallets] (key = the wallet name,
//! the map's sorted order is the contract's stable tie-break) under the
//! kind token [kind] (the core's own wallet partition).
void appendWalletRows(const std::map<std::string, Wallet> &wallets, const char *kind,
                      std::vector<CsvRow> &out) {
    for (const auto &entry: wallets) {
        const std::string &name = entry.first;
        const auto txs = entry.second.getTransactions();
        const auto ledger = entry.second.getLedger();
        const bool parallel = ledger.size() == txs.size();
        for (size_t i = 0; i < txs.size(); ++i) {
            const BaseTransaction &tx = txs[i];
            if (tx.getTransactionHash().rfind(DataHolder::kManualHashPrefix, 0) == 0) continue;
            // The getter copy carries the private fields (date,
            // description) that have no per-field accessor. The type
            // STRING comes from the live row: the TransactionData
            // projection only carries the enum ordinal.
            const TransactionData d = tx.getTransactionData();
            const std::string txKind = tx.getTransactionTypeString();

            char dateBuf[16] = {};
            std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &d.transactionDate);

            // Exactly-midnight is the core's "no time held" marker (the
            // date-only export forms parse to midnight): it renders
            // EMPTY, a held minute renders HH:MM.
            std::string timeBuf;
            if (d.transactionDate.tm_hour != 0 || d.transactionDate.tm_min != 0) {
                char tBuf[8] = {};
                std::strftime(tBuf, sizeof(tBuf), "%H:%M", &d.transactionDate);
                timeBuf = tBuf;
            }

            // The symbol column is the token code itself; fiat rows carry
            // none (the core's own fiat table decides).
            const std::string symbol =
                    BaseTransaction::isFiatCurrency(d.currencyType) ? std::string()
                                                                    : d.currencyType;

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

            CsvRow row;
            row.walletName = name;
            row.timeKey = foldTime(d.transactionDate);
            row.line = std::string(dateBuf) + ";" + timeBuf + ";" +
                       SheetSerde::escapeField(name) + ";" + kind + ";" +
                       SheetSerde::escapeField(txKind) + ";" +
                       SheetSerde::formatDecimalSigned(static_cast<double>(d.amount)) + ";" +
                       d.currencyType + ";" + symbol + ";" +
                       SheetSerde::escapeField(d.description) + ";" +
                       formatExact(delta.balance) + ";" + formatExact(delta.bonus) + ";" +
                       formatExact(delta.spent);
            out.push_back(std::move(row));
        }
    }
}

} // namespace

namespace CsvExport {

const char *kHeaderLine =
        "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description;"
        "balance_delta;bonus_delta;spent";
const char *kHeaderLineV1 =
        "date;time;wallet;wallet_kind;tx_kind;amount;currency;symbol;description";
const char *kBalanceSheetMarker = "# balance sheet";

std::string buildCsvFile(TransactionManager &tm, const BalanceSheet &sheet,
                         const std::tm &now) {
    std::vector<CsvRow> rows;
    // The collection order below is the stable tie-break of the sort:
    // the crypto inner wallets, then the outside wallets, then the card
    // wallets (identical name+date rows keep this order).
    appendWalletRows(tm.getWallets(), "crypto", rows);
    appendWalletRows(tm.getOutWallets(), "outside", rows);
    appendWalletRows(tm.getCardWallets(), "card", rows);

    std::stable_sort(rows.begin(), rows.end(),
                     [](const CsvRow &a, const CsvRow &b) {
                         if (a.walletName != b.walletName)
                             return a.walletName < b.walletName;
                         return a.timeKey < b.timeKey;
                     });

    const std::string section = sheet.serialize(now);

    std::string out;
    out.reserve(64 + 96 * rows.size() + section.size());
    out += kHeaderLine;
    out += '\n';
    for (const CsvRow &row: rows) {
        out += row.line;
        out += '\n';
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

bool parseRow(const std::string &line, Row &out) {
    const std::vector<std::string> t = splitRaw(line);
    // date;time;wallet;kind;tx_kind;amount;currency;symbol;description;bal;bonus;spent
    if (t.size() < 12) return false;
    int y = 0, mo = 0, d = 0;
    if (!SheetSerde::parseDate(t[0], y, mo, d)) return false;
    int hh = 0, mm = 0;
    if (!t[1].empty()) {
        if (t[1].size() != 5 || t[1][2] != ':' || std::sscanf(t[1].c_str(), "%2d:%2d", &hh, &mm) != 2 ||
            hh > 23 || mm > 59)
            return false;
    }
    const size_t n = t.size();
    if (!parseNumber(t[n - 3], out.balanceDelta) || !parseNumber(t[n - 2], out.bonusDelta) ||
        !parseNumber(t[n - 1], out.spent))
        return false;

    // Token layout: wallet span from 2, kind at k, tx_kind span, amount at
    // m, currency m+1, symbol m+2, description span from m+3, the three
    // deltas last - every span holds at least one token.
    auto isKind = [](const std::string &s) { return s == "crypto" || s == "outside" || s == "card"; };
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
    out.wallet = joinUnescaped(t, 2, k);
    out.walletKind = t[k];
    out.txKind = joinUnescaped(t, k + 1, m);
    out.currency = t[m + 1];
    out.description = joinUnescaped(t, m + 3, n - 3);
    return !out.wallet.empty();
}

} // namespace CsvExport
