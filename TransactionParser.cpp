
#include <algorithm>
#include <vector>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include "Util/Date.h"
#include "TransactionParser.h"
#include "SheetSerde.h"
#include "ExportCsv.h"
#include "ParseBudget.h"
#include "FlatexNote.h"
#include "TradeRepublic.h"
#include "Transaction/Bitpanda.h"
#include "TransactionManager.h"
#include "FileLog.h"
#include "Util/Util.h"

TransactionParser::TransactionParser() = default;

TransactionParser::~TransactionParser() = default;

TransactionParser::TransactionParser(const std::vector<std::string> &data) {
    if (data.empty()) throw std::invalid_argument("Data is empty");
    this->data = data;
    hasData = true;
}

namespace {
// Windows exports end lines with \r and UTF-8 files may start with a BOM;
// both silently break exact header comparison and pollute the last field.
std::string cleanCsvLine(std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    static const std::string bom = "\xEF\xBB\xBF";
    if (line.rfind(bom, 0) == 0) line.erase(0, bom.size());
    return line;
}
// The shared Crypto.com app / card export header.
constexpr const char *kCdcHeader = "Timestamp (UTC),Transaction Description,Currency,Amount,To Currency,To Amount,Native Currency,Native Amount,Native Amount (in USD),Transaction Kind,Transaction Hash";

// One header test for detection and the parsers' header strip: a header
// detection accepts (an export with an extra column) must also be stripped,
// or it becomes the file's first failed line.
bool hasHeader(const std::string &line, const char *header) {
    return cleanCsvLine(line).find(header) != std::string::npos;
}

// The row's Transaction Kind ("0" on card exports), read like
// BaseTransaction::parseCDC reads it: quote-aware, from the front, so a
// header detection accepts with an extra trailing column decides the same.
bool looksLikeCardRow(const std::string &line) {
    const auto fields = splitCsvLine(line, ',');
    if (fields.size() < 10) return false;
    std::string kind = fields[9];
    // Blanks and tabs only: the field is never the line's last, so a CR
    // cannot reach it.
    const auto first = kind.find_first_not_of(" \t");
    const auto last = kind.find_last_not_of(" \t");
    kind = first == std::string::npos ? "" : kind.substr(first, last - first + 1);
    return kind == "0";
}

bool isBlank(const std::string &line) {
    return line.find_first_not_of(" \t\r\n") == std::string::npos;
}
}  // namespace

void TransactionParser::parseKrakenLedgerRows(const BaseTransaction::KrakenLedgerColumns &columns) {
    int skipped = 0;
    for (size_t row = 0; row < data.size(); ++row) {
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionParser", "Parse budget exceeded: stopping early");
            ParseBudget::markCut(static_cast<int>(data.size() - row));
            break;
        }
        if (isBlank(data[row])) continue;
        BaseTransaction transaction;
        try {
            if (transaction.parseKrakenLedger(cleanCsvLine(data[row]), columns)) transactions.push_back(transaction);
            else ++skipped;
        } catch (const std::exception &e) {
            failedLines++;
            FileLog::w("TransactionParser", "Skipping unparsable ledger line: " + std::string(e.what()));
        }
    }
    FileLog::i("TransactionParser", "Parsed " + std::to_string(transactions.size()) + " Kraken ledger rows, " +
                                            std::to_string(skipped) + " not booked (trades, internal, fiat)");
}

namespace {

// BlockPit's own columns: "Date (UTC)" alone is in other tools' exports too.
bool looksLikeBlockPitHeader(const std::string &header) {
    for (const char *column: {"Date (UTC)", "Outgoing Asset", "Incoming Asset"})
        if (header.find(column) == std::string::npos) return false;
    return header.find(';') != std::string::npos;
}

} // namespace

int TransactionParser::detectMode(const std::vector<std::string> &lines) {
    if (lines.empty() || isBlank(lines[0])) return -1;
    const std::string header = cleanCsvLine(lines[0]);
    if (header.rfind(CsvExport::kHeaderLineV1, 0) == 0) return OwnExport;
    if (TrStatement::looksLikeStatement(lines) || TrStatement::looksLikeCsv(lines)) return Mode::TradeRepublic;
    if (FlatexNote::looksLikeNote(lines)) return Mode::Flatex;
    if (Bitpanda::looksLikeExport(lines)) return BitpandaCsv;
    if (looksLikeBlockPitHeader(header)) return BlockPit;
    if (BaseTransaction::KrakenTradeColumns trades; BaseTransaction::KrakenTradeColumns::fromHeader(header, trades))
        return Kraken;
    if (BaseTransaction::KrakenLedgerColumns ledger; BaseTransaction::KrakenLedgerColumns::fromHeader(header, ledger))
        return Kraken;
    BaseTransaction::CurveColumns curve;
    if (BaseTransaction::CurveColumns::fromHeader(header, curve)) return CurveCard;
    if (hasHeader(header, kCdcHeader)) {
        for (size_t i = 1; i < lines.size(); ++i) {
            if (isBlank(lines[i])) continue;
            return looksLikeCardRow(cleanCsvLine(lines[i])) ? Card : CDC;
        }
        return CDC;
    }
    return -1;
}

void TransactionParser::parseFromCsv(Mode mode) {

    if (!hasData) throw std::invalid_argument("Data is empty");

    // A quoted field may span lines; the callers hand over physical lines.
    data = joinQuotedRecords(data, mode == BlockPit ? ';' : ',');

    switch (mode) {

        case CDC: {
            parseCDC();
            break;
        }
        case Card:
            parseCard();
            break;
        case CurveCard:
            parseCurveCard();
            break;
        case Kraken:
            parseKraken();
            break;
        case BlockPit:
            parseBlockPit();
            break;
        case BitpandaCsv:
            parseBitpanda();
            break;
        case Custom:
            throw std::invalid_argument("Custom mode not implemented");
        case Default:
            parseCDC();
            break;
        case OwnExport:
        case TradeRepublic:
        case Flatex:
            // Imported through their own restore / statement paths, never parsed here.
            break;
    }

}

std::vector<BaseTransaction> &TransactionParser::getTransactions() {
    return transactions;
}

void TransactionParser::parseCDC() {

    if (hasHeader(data[0], kCdcHeader)) data.erase(data.begin());   // remove header row, if needed

    size_t unconverted = 0;
    for (size_t row = 0; row < data.size(); ++row) {
        const auto &item = data[row];
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionParser", "Parse budget exceeded: stopping early");
            // The cut row itself was never parsed either.
            ParseBudget::markCut(static_cast<int>(data.size() - row));
            break;
        }
        if (isBlank(item)) continue;
        BaseTransaction transaction;
        try {
            transaction.parseCDC(cleanCsvLine(item));
            if (!convertNativeToEur(transaction)) ++unconverted;
            transactions.push_back(transaction);
        } catch (const std::exception &e) {
            // Skip the broken line, continue with the rest (same behavior
            // as the Kotlin core's amountTxFailed counter).
            failedLines++;
            FileLog::w("TransactionParser",
                       "Skipping unparsable line: " + std::string(e.what()));
        }
    }

    if (unconverted > 0) {
        FileLog::w("TransactionParser", std::to_string(unconverted) +
                                                " CDC row(s) kept in their native currency: no EUR rate yet");
    }
    FileLog::i("TransactionParser",
               "Parsed " + std::to_string(transactions.size()) + " transactions" +
                       (failedLines > 0
                            ? ", " + std::to_string(failedLines) + " line(s) failed"
                            : ""));

    data.clear();
    hasData = false;
}

void TransactionParser::parseCard() {

    if (hasHeader(data[0], kCdcHeader)) data.erase(data.begin());   // remove header row, if needed

    for (size_t row = 0; row < data.size(); ++row) {
        const auto &item = data[row];
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionParser", "Parse budget exceeded: stopping early");
            // The cut row itself was never parsed either.
            ParseBudget::markCut(static_cast<int>(data.size() - row));
            break;
        }
        if (isBlank(item)) continue;
        BaseTransaction transaction;
        try {
            transaction.parseCard(cleanCsvLine(item));
            convertNativeToEur(transaction);   // without a rate yet the row keeps its code (FXNEEDS)
            transactions.push_back(transaction);
        } catch (const std::exception &e) {
            // Skip the broken line, continue with the rest (same behavior
            // as the Kotlin core's amountTxFailed counter).
            failedLines++;
            FileLog::w("TransactionParser",
                       "Skipping unparsable line: " + std::string(e.what()));
        }
    }

    FileLog::i("TransactionParser",
               "Parsed " + std::to_string(transactions.size()) + " transactions" +
                       (failedLines > 0
                            ? ", " + std::to_string(failedLines) + " line(s) failed"
                            : ""));

    data.clear();
    hasData = false;

}

void TransactionParser::parseCurveCard() {
    // The header maps the columns by name (Curve has shipped an 11- and a
    // 12-column layout); a file without one uses the 11-column default.
    BaseTransaction::CurveColumns columns;
    if (BaseTransaction::CurveColumns::fromHeader(cleanCsvLine(data[0]), columns))
        data.erase(data.begin());

    for (size_t row = 0; row < data.size(); ++row) {
        const auto &item = data[row];
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionParser", "Parse budget exceeded: stopping early");
            // The cut row itself was never parsed either.
            ParseBudget::markCut(static_cast<int>(data.size() - row));
            break;
        }
        if (isBlank(item)) continue;
        BaseTransaction transaction;
        try {
            transaction.parseCurve(cleanCsvLine(item), columns);
            transactions.push_back(transaction);
        } catch (const std::exception &e) {
            // Skip the broken line, continue with the rest (same behavior
            // as the Kotlin core's amountTxFailed counter).
            failedLines++;
            FileLog::w("TransactionParser",
                       "Skipping unparsable line: " + std::string(e.what()));
        }
    }

    FileLog::i("TransactionParser",
               "Parsed " + std::to_string(transactions.size()) + " transactions" +
                       (failedLines > 0
                            ? ", " + std::to_string(failedLines) + " line(s) failed"
                            : ""));

    data.clear();
    hasData = false;
}

static bool isKrakenCashPair(const std::string &line, int pairColumn) {
    const auto f = splitCsvLine(line, ',');
    if (static_cast<int>(f.size()) <= pairColumn) return false;
    const auto [base, quote] = splitKrakenPair(f[static_cast<size_t>(pairColumn)]);
    return BaseTransaction::isFiatCurrency(base) && BaseTransaction::isFiatCurrency(quote);
}

void TransactionParser::parseKraken() {

    BaseTransaction::KrakenTradeColumns trades;
    if (!data.empty() && BaseTransaction::KrakenTradeColumns::fromHeader(cleanCsvLine(data[0]), trades))
        data.erase(data.begin());   // remove header row, if needed
    else if (BaseTransaction::KrakenLedgerColumns columns;
             !data.empty() && BaseTransaction::KrakenLedgerColumns::fromHeader(cleanCsvLine(data[0]), columns)) {
        data.erase(data.begin());
        parseKrakenLedgerRows(columns);
        return;
    }

    size_t unconverted = 0;
    for (size_t row = 0; row < data.size(); ++row) {
        const auto &item = data[row];
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionParser", "Parse budget exceeded: stopping early");
            // The cut row itself was never parsed either.
            ParseBudget::markCut(static_cast<int>(data.size() - row));
            break;
        }
        if (isBlank(item)) continue;
        BaseTransaction transaction;
        try {
            // Deposited cash is not tracked, so exchanging it for another
            // currency moves nothing here either.
            if (isKrakenCashPair(cleanCsvLine(item), trades.pair)) continue;
            transaction.parseKraken(cleanCsvLine(item), trades);
            if (!convertNativeToEur(transaction)) ++unconverted;
            transactions.push_back(transaction);
        } catch (const std::exception &e) {
            // Skip the broken line, continue with the rest (same behavior
            // as the Kotlin core's amountTxFailed counter).
            failedLines++;
            FileLog::w("TransactionParser",
                       "Skipping unparsable line: " + std::string(e.what()));
        }
    }

    if (unconverted > 0) {
        FileLog::w("TransactionParser", std::to_string(unconverted) +
                                                " Kraken trade(s) kept in their quote currency: no EUR rate yet");
    }
    FileLog::i("TransactionParser",
               "Parsed " + std::to_string(transactions.size()) + " transactions" +
                       (failedLines > 0
                            ? ", " + std::to_string(failedLines) + " line(s) failed"
                            : ""));

    data.clear();
    hasData = false;
}

namespace {

// One BlockPit field back into a line: quoted when it holds the delimiter
// or a quote, so the parser splits it the same way again.
std::string blockPitField(const std::string &f) {
    if (f.find(';') == std::string::npos && f.find('"') == std::string::npos) return f;
    std::string q = "\"";
    for (char c: f) q += c == '"' ? std::string("\"\"") : std::string(1, c);
    return q + "\"";
}

// A trade entered by hand as two rows: a Withdrawal of one asset and a
// Deposit of another in the same second (EUR out, BTC in = a purchase;
// LTC out, BCH in = a swap). Read as two transfers, the coin would arrive
// from outside with no cost. Each such pair becomes one Trade line; only
// a second holding exactly one withdrawal and one deposit counts, and a
// token migration ("Merger Crypto") keeps its own legs.
void mergeSameSecondTrades(std::vector<std::string> &lines) {
    constexpr size_t kColumns = 13;
    std::map<std::string, std::vector<size_t>> withdrawals, deposits;
    std::vector<std::vector<std::string>> fields(lines.size());
    for (size_t i = 0; i < lines.size(); ++i) {
        fields[i] = splitCsvLine(cleanCsvLine(lines[i]), ';');
        auto &f = fields[i];
        if (f.size() < 7) continue;
        f.resize(std::max(f.size(), kColumns));
        if (f[9] == "Merger Crypto") continue;
        if (f[2] == "Withdrawal" && !f[3].empty() && !f[4].empty()) withdrawals[f[0]].push_back(i);
        if (f[2] == "Deposit" && !f[5].empty() && !f[6].empty()) deposits[f[0]].push_back(i);
    }
    std::vector<bool> drop(lines.size(), false);
    size_t merged = 0;
    for (const auto &[second, outs]: withdrawals) {
        const auto ins = deposits.find(second);
        if (outs.size() != 1 || ins == deposits.end() || ins->second.size() != 1) continue;
        const auto &w = fields[outs[0]];
        const auto &d = fields[ins->second[0]];
        if (w[3] == d[5]) continue;   // the same coin: a move, paired by the tax
        if (BaseTransaction::isFiatCurrency(w[3]) && BaseTransaction::isFiatCurrency(d[5])) continue;
        if (!w[7].empty() && !d[7].empty()) continue;   // two fees: no single trade fee
        const auto &fee = w[7].empty() ? d : w;
        const std::vector<std::string> trade{
                second, d[1], "Trade", w[3], w[4], d[5], d[6], fee[7], fee[8],
                w[9].empty() ? d[9] : w[9], w[10].empty() ? d[10] : w[10], d[11], d[12],
                // The place that paid, when it is another one (no column of the export).
                w[1] == d[1] ? "" : w[1]};
        std::string line;
        for (size_t c = 0; c < trade.size(); ++c) line += (c ? ";" : "") + blockPitField(trade[c]);
        lines[outs[0]] = line;
        drop[ins->second[0]] = true;
        ++merged;
    }
    if (merged == 0) return;
    std::vector<std::string> kept;
    kept.reserve(lines.size() - merged);
    for (size_t i = 0; i < lines.size(); ++i)
        if (!drop[i]) kept.push_back(std::move(lines[i]));
    lines = std::move(kept);
    FileLog::i("TransactionParser", std::to_string(merged) +
                                            " same-second withdrawal + deposit pair(s) read as one trade");
}

} // namespace

void TransactionParser::parseBlockPit() {
    // BlockPit header detection
    constexpr const char *BLOCKPIT_HEADER = "Date (UTC);Integration Name;Label;Outgoing Asset;Outgoing Amount;"
            "Incoming Asset;Incoming Amount;Fee Asset (optional);Fee Amount (optional);"
            "Comment (optional);Trx. ID (optional);Source Type;Source Name";
    if (BLOCKPIT_HEADER == cleanCsvLine(data[0]) ||
        cleanCsvLine(data[0]).find("Date (UTC)") != std::string::npos) {
        data.erase(data.begin());   // remove header row, if needed
    }
    mergeSameSecondTrades(data);

    size_t unconverted = 0;
    for (size_t row = 0; row < data.size(); ++row) {
        const auto &item = data[row];
        if (ParseBudget::exceeded()) {
            FileLog::e("TransactionParser", "Parse budget exceeded: stopping early");
            // The cut row itself was never parsed either.
            ParseBudget::markCut(static_cast<int>(data.size() - row));
            break;
        }
        if (isBlank(item)) continue;
        BaseTransaction transaction;
        try {
            transaction.parseBlockPit(cleanCsvLine(item));
            if (!convertNativeToEur(transaction)) ++unconverted;
            transactions.push_back(transaction);
        } catch (const std::exception &e) {
            // Skip the broken line, continue with the rest (same behavior
            // as the Kotlin core's amountTxFailed counter).
            failedLines++;
            FileLog::w("TransactionParser",
                       "Skipping unparsable line: " + std::string(e.what()));
        }
    }

    if (unconverted > 0) {
        FileLog::w("TransactionParser", std::to_string(unconverted) +
                                                " BlockPit trade(s) kept in their fiat currency: no EUR rate yet");
    }
    FileLog::i("TransactionParser",
               "Parsed " + std::to_string(transactions.size()) + " transactions" +
                       (failedLines > 0
                            ? ", " + std::to_string(failedLines) + " line(s) failed"
                            : ""));

    data.clear();
    hasData = false;
}

void TransactionParser::parseBitpanda() {
    auto parsed = Bitpanda::parse(data);
    failedLines += parsed.failed;
    size_t unconverted = 0;
    for (auto &tx: parsed.rows) {
        if (!convertNativeToEur(tx)) ++unconverted;
        transactions.push_back(std::move(tx));
    }
    if (unconverted > 0) {
        FileLog::w("TransactionParser", std::to_string(unconverted) +
                                                " Bitpanda trade(s) kept in their fiat currency: no EUR rate yet");
    }
    FileLog::i("TransactionParser", "Parsed " + std::to_string(transactions.size()) + " Bitpanda rows, " +
                                            std::to_string(parsed.internal) + " staking move legs not booked, " +
                                            std::to_string(failedLines) + " line(s) failed");
    data.clear();
    hasData = false;
}

namespace {

std::mutex fxMutex;
std::map<std::string, std::map<long, double>> fxTables;   // currency -> day -> EUR per unit

constexpr long kFxReachDays = 7;

} // namespace

size_t TransactionParser::setFxRates(const std::vector<std::string> &lines) {
    std::map<std::string, std::map<long, double>> fresh;
    size_t taken = 0;
    for (const auto &line: lines) {
        std::stringstream ss(line);
        std::string currency, day, value;
        if (!std::getline(ss, currency, ';') || !std::getline(ss, day, ';') || !std::getline(ss, value)) continue;
        int y = 0, m = 0, d = 0;
        double rate = 0;
        if (currency.empty() || !SheetSerde::parseDate(day, y, m, d) ||
            !SheetSerde::parseDecimal(value, rate) || !(rate > 0)) {
            FileLog::w("TransactionParser", "Skipping FX rate line: " + line);
            continue;
        }
        fresh[currency][DateUtil::epochDay(y, m, d)] = rate;
        ++taken;
    }
    std::lock_guard<std::mutex> lock(fxMutex);
    fxTables = std::move(fresh);
    return taken;
}

double TransactionParser::fxRateOn(const std::string &currency, const std::tm &date) {
    std::lock_guard<std::mutex> lock(fxMutex);
    const auto table = fxTables.find(currency);
    if (table == fxTables.end() || table->second.empty()) return 0.0;
    const long day = DateUtil::epochDay(date);
    const auto &rates = table->second;
    auto after = rates.lower_bound(day);
    if (after != rates.end() && after->first == day) return after->second;
    if (after != rates.begin()) {
        const auto before = std::prev(after);
        if (day - before->first <= kFxReachDays) return before->second;
    }
    if (after != rates.end() && after->first - day <= kFxReachDays) return after->second;
    return 0.0;
}

bool TransactionParser::convertNativeToEur(BaseTransaction &tx) {
    // Only a code needs a rate (the FXNEEDS rule): a EUR BlockPit row's
    // notes start with its "Source: ..." text. A source note may follow
    // the code after " | " and is kept.
    const std::string currency = leadingNotesCurrency(tx.getNotes());
    if (currency.empty() || currency == "EUR") return true;
    const std::string rest = tx.getNotes().substr(currency.size());
    const double rate = fxRateOn(currency, tx.getTransactionData().transactionDate);
    if (rate <= 0) return false;
    const long double native = tx.getNativeAmount();
    tx.setNativeAmount(native * rate);
    tx.setNotes("EUR (" + currency + " " + SheetSerde::formatDecimalSigned(static_cast<double>(native)) + ")" + rest);
    return true;
}
