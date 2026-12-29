
#include "Util.h"
#include "../FileLog.h"
#include "Date.h"
#include "Text.h"
#include "../SheetSerde.h"
#include "../RowSource.h"
#include <iomanip>
#include <map>
#include <algorithm>
#include <cmath>
#include <cctype>

TransactionType ttConverter(const std::string &s) {
    // Case-insensitive; bytes >= 0x80 never reach ::tolower as a negative char.
    const std::string lowercase = TextUtil::lower(s);

    if (lowercase == "crypto_purchase") return crypto_purchase;
    if (lowercase == "supercharger_deposit") return supercharger_deposit;
    if (lowercase == "rewards_platform_deposit_credited") return rewards_platform_deposit_credited;
    if (lowercase == "supercharger_reward_to_app_credited") return supercharger_reward_to_app_credited;
    if (lowercase == "viban_purchase") return viban_purchase;
    if (lowercase == "crypto_earn_program_created") return crypto_earn_program_created;
    if (lowercase == "crypto_earn_interest_paid" || lowercase == "staking" || lowercase == "lending") return crypto_earn_interest_paid;
    if (lowercase == "supercharger_withdrawal") return supercharger_withdrawal;
    if (lowercase == "lockup_lock") return lockup_lock;
    if (lowercase == "crypto_withdrawal") return crypto_withdrawal;
    if (lowercase == "crypto_deposit") return crypto_deposit;
    if (lowercase == "crypto_transfer") return crypto_transfer;
    if (lowercase == "referral_card_cashback") return referral_card_cashback;
    if (lowercase == "reimbursement") return reimbursement;
    if (lowercase == "card_cashback_reverted") return card_cashback_reverted;
    if (lowercase == "crypto_earn_program_withdrawn") return crypto_earn_program_withdrawn;
    if (lowercase == "admin_wallet_credited") return admin_wallet_credited;
    if (lowercase == "crypto_wallet_swap_credited") return crypto_wallet_swap_credited;
    if (lowercase == "crypto_wallet_swap_debited") return crypto_wallet_swap_debited;
    if (lowercase == "dust_conversion_credited") return dust_conversion_credited;
    if (lowercase == "dust_conversion_debited") return dust_conversion_debited;
    if (lowercase == "crypto_viban_exchange") return crypto_viban_exchange;
    if (lowercase == "airdrop") return crypto_airdrop_credited;
    if (lowercase == "bounty" || lowercase == "cashback") return crypto_bounty_credited;
    if (lowercase == "gift received") return crypto_gift_received;
    if (lowercase == "stock_split") return stock_split;
    if (lowercase == "crypto_to_exchange_transfer" || lowercase == "exchange_to_crypto_transfer") return crypto_transfer;
    if (lowercase == "referral_gift" || lowercase == "referral_bonus" || lowercase == "mco_stake_reward")
        return crypto_bounty_credited;
    if (lowercase == "reimbursement_reverted") return card_cashback_reverted;

    return STRING;
}

bool isCdcLockKind(const std::string &kind) { return TextUtil::lower(kind).find("lock") != std::string::npos; }

namespace {

//! The coarse shape of a line's first raw field: digit runs -> '9', letter
//! runs -> 'a', other characters kept ("2024-01-02 10:00:00" -> "9-9-9 9:9:9").
std::string firstFieldShape(const std::string &line, char delimiter) {
    std::string shape;
    for (const char c: line) {
        if (c == delimiter || c == '\r') break;
        const auto u = static_cast<unsigned char>(c);
        const char k = std::isdigit(u) ? '9' : std::isalpha(u) ? 'a' : c;
        if ((k == '9' || k == 'a') && !shape.empty() && shape.back() == k) continue;
        shape += k;
    }
    return shape;
}

} // namespace

std::vector<std::string> joinQuotedRecords(const std::vector<std::string> &lines, char delimiter,
                                           size_t maxContinuation, std::vector<size_t> *startLines) {
    std::vector<std::string> out;
    out.reserve(lines.size());
    if (startLines) startLines->clear();
    bool inQuotes = false;
    bool fieldStart = true;
    const auto scan = [&](const std::string &s) {
        for (size_t k = 0; k < s.size(); ++k) {
            const char c = s[k];
            if (inQuotes) {
                if (c == '"') {
                    if (k + 1 < s.size() && s[k + 1] == '"') ++k;
                    else inQuotes = false;
                }
                fieldStart = false;
            } else if (c == '"' && fieldStart) {
                inQuotes = true;
            } else {
                fieldStart = (c == delimiter);
            }
        }
    };
    const auto stripCr = [](std::string s) {
        if (!s.empty() && s.back() == '\r') s.pop_back();
        return s;
    };
    // The shape most closed lines start with (a date, an id): when one
    // dominates, a continuation line of that shape is the next record, so a
    // stray quote cannot pull it (or a quote of its own) into this one.
    std::map<std::string, size_t> shapes;
    size_t closed = 0;
    for (const auto &line: lines) {
        inQuotes = false;
        fieldStart = true;
        scan(line);
        if (inQuotes || line.empty()) continue;
        ++closed;
        ++shapes[firstFieldShape(line, delimiter)];
    }
    std::string recordShape;
    for (const auto &[shape, n]: shapes)
        if (!shape.empty() && n >= 3 && n * 2 > closed) recordShape = shape;
    size_t i = 0;
    while (i < lines.size()) {
        if (startLines) startLines->push_back(i);
        inQuotes = false;
        fieldStart = true;
        scan(lines[i]);
        if (!inQuotes) {
            out.push_back(lines[i]);
            ++i;
            continue;
        }
        std::string record = stripCr(lines[i]);
        size_t j = i + 1;
        while (inQuotes && j < lines.size() && j - i <= maxContinuation) {
            const std::string next = stripCr(lines[j]);
            if (!recordShape.empty() && firstFieldShape(next, delimiter) == recordShape) break;
            record += '\n';
            record += next;
            scan(next);
            ++j;
        }
        if (inQuotes) {
            out.push_back(lines[i]);   // malformed: keep the line as it was
            ++i;
        } else {
            out.push_back(record);
            i = j;
        }
    }
    return out;
}

std::vector<std::string> splitCsvLine(const std::string &input, char delimiter) {
    std::vector<std::string> result;
    std::string current;
    bool inQuotes = false;

    for (size_t i = 0; i < input.size(); i++) {
        char c = input[i];
        if (inQuotes) {
            if (c == '"') {
                if (i + 1 < input.size() && input[i + 1] == '"') {
                    current += '"';
                    i++;
                } else {
                    inQuotes = false;
                }
            } else {
                current += c;
            }
        } else {
            // A quote only opens a quoted field at the start of a field,
            // so unquoted quotes stay literal.
            if (c == '"' && current.empty()) {
                inQuotes = true;
            } else if (c == delimiter) {
                result.push_back(current);
                current.clear();
            } else {
                current += c;
            }
        }
    }
    result.push_back(current);

    // Trailing empty tokens (e.g. from a trailing delimiter) are dropped.
    while (!result.empty() && result.back().empty()) {
        result.pop_back();
    }

    return result;
}


std::tm TimestampConverter::stringToTm(const std::string &timestamp_str) {
    std::tm timestamp_tm = {};
    if (timestamp_str.empty()) {
        FileLog::w("TimestampConverter", "Empty timestamp string.");
        return timestamp_tm;
    }
    std::istringstream ss(timestamp_str);
    ss >> std::get_time(&timestamp_tm, "%Y-%m-%d %H:%M:%S");
    if (ss.fail()) {
        throw std::runtime_error("Failed to parse timestamp.");
    }
    return timestamp_tm;
}

namespace {

//! [t] of a file row; get_time takes 31 February, and the row would be booked on a day that is none.
std::tm realDay(const std::tm &t) {
    if (t.tm_mday < 1 || t.tm_mday > DateUtil::daysInMonth(t.tm_year + 1900, t.tm_mon + 1))
        throw std::runtime_error("No calendar has that day.");
    return t;
}

} // namespace

std::tm TimestampConverter::stringToTmOrThrow(const std::string &timestamp_str) {
    if (timestamp_str.empty()) throw std::runtime_error("Empty timestamp string.");
    return realDay(stringToTm(timestamp_str));
}

std::tm TimestampConverter::stringToTmBlockPit(const std::string &timestamp_str) {
    std::tm timestamp_tm = {};
    if (timestamp_str.empty()) {
        FileLog::w("TimestampConverter", "Empty timestamp string.");
        throw std::runtime_error("Empty timestamp string.");
    }
    std::istringstream ss(timestamp_str);
    ss >> std::get_time(&timestamp_tm, "%d.%m.%Y %H:%M:%S");
    if (ss.fail()) {
        throw std::runtime_error("Failed to parse BlockPit timestamp.");
    }
    return realDay(timestamp_tm);
}

std::tm TimestampConverter::stringToTmCurve(const std::string &timestamp_str) {
    if (timestamp_str.empty()) {
        FileLog::w("TimestampConverter", "Empty timestamp string.");
        throw std::runtime_error("Empty timestamp string.");
    }
    // Full form first ("YYYY-MM-DD HH:MM:SS"), then the date-only form the
    // Curve header promises ("YYYY-MM-DD", midnight).
    std::tm timestamp_tm = {};
    std::istringstream ss(timestamp_str);
    ss >> std::get_time(&timestamp_tm, "%Y-%m-%d %H:%M:%S");
    if (!ss.fail()) return realDay(timestamp_tm);

    timestamp_tm = {};   // reset the half-parsed full-form attempt
    std::istringstream ssDateOnly(timestamp_str);
    ssDateOnly >> std::get_time(&timestamp_tm, "%Y-%m-%d");
    if (ssDateOnly.fail()) {
        throw std::runtime_error("Failed to parse Curve timestamp.");
    }
    return realDay(timestamp_tm);
}

std::string TimestampConverter::tmToString(const std::tm &timestamp_tm) {
    std::ostringstream ss;
    ss << std::put_time(&timestamp_tm, "%Y-%m-%d %H:%M:%S");
    return ss.str();
}

std::string removePrefix(std::string string, const std::string &prefixToRemove) {
    if (string.find(prefixToRemove) == 0)
        string.erase(0, prefixToRemove.length());
    return string;
}

std::string getKrakenCurrencyType(const std::string &currencyType) {
    // Staked / earn variants ("ETH2.S", "DOT.S", "USDC.M", "SOL.F") are the coin itself.
    std::string c = currencyType.substr(0, currencyType.find('.'));
    if (c == "ETH2") return "ETH";
    // A bonded coin carries its lock-up days ("DOT28.S"); a short name keeps its digits ("C98.S").
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    if (c.size() < currencyType.size() && c.size() >= 5 && digit(c[c.size() - 1]) && digit(c[c.size() - 2])) c.resize(c.size() - 2);
    static const std::map<std::string, std::string> legacy = {
            {"XXBT", "BTC"}, {"XBT", "BTC"}, {"XETH", "ETH"}, {"XXRP", "XRP"}, {"XLTC", "LTC"},
            {"XXLM", "XLM"}, {"XXDG", "DOGE"}, {"XDG", "DOGE"}, {"XETC", "ETC"}, {"XXMR", "XMR"},
            {"XZEC", "ZEC"}, {"XREP", "REP"}, {"XMLN", "MLN"}, {"ZEUR", "EUR"}, {"ZUSD", "USD"},
            {"ZGBP", "GBP"}, {"ZCAD", "CAD"}, {"ZJPY", "JPY"}, {"ZCHF", "CHF"}, {"ZAUD", "AUD"},
    };
    const auto it = legacy.find(c);
    return it == legacy.end() ? c : it->second;
}

std::pair<std::string, std::string> splitKrakenPair(const std::string &pair) {
    // The quote is one of Kraken's quote assets at the end ("XXBTZEUR",
    // "SOLEUR", "ETHUSDT"); longest first, so "USDT" wins over "USD".
    static const std::vector<std::string> quotes = {
            "EURCV", "EUROP", "PYUSD", "SOFID", "EURC", "USD1", "USDD", "USDG", "USDQ", "USDR", "FIDD",
            "ZEUR", "ZUSD", "ZGBP", "ZCAD", "ZJPY", "ZCHF", "ZAUD", "USDT", "USDC", "XXBT", "XETH",
            "EUR", "USD", "GBP", "CAD", "JPY", "CHF", "AUD", "XBT", "ETH", "DAI", "AED", "SOL",
    };
    // RLUSD and AUSD are no rule: "MERLUSD" is MERL in dollars.
    if (pair == "XRPRLUSD") return {"XRP", "RLUSD"};
    if (pair == "XBTAUSD") return {"BTC", "AUSD"};
    if (const size_t slash = pair.find('/'); slash != std::string::npos)
        return {getKrakenCurrencyType(pair.substr(0, slash)), getKrakenCurrencyType(pair.substr(slash + 1))};
    // A prefixed quote ("ZEUR", "XXBT") only follows a base of four or more
    // letters ("XXBTZEUR", "USDTZEUR"): "XTZEUR" is XTZ / EUR, not XT / ZEUR.
    for (const auto &q: quotes) {
        if (pair.size() <= q.size() || pair.compare(pair.size() - q.size(), q.size(), q) != 0) continue;
        const std::string base = pair.substr(0, pair.size() - q.size());
        const bool prefixed = q.size() == 4 && (q[0] == 'Z' || q == "XXBT" || q == "XETH");
        if (prefixed && base.size() < 4) continue;
        return {getKrakenCurrencyType(base), getKrakenCurrencyType(q)};
    }
    return {getKrakenCurrencyType(pair.substr(0, std::min<size_t>(4, pair.size()))),
            getKrakenCurrencyType(pair.size() > 4 ? pair.substr(4) : std::string())};
}

std::string removeAllOccurrences(std::string str, char charToRemove) {
    str.erase(std::remove(str.begin(), str.end(), charToRemove), str.end());
    return str;
}

std::string leadingNotesCurrency(const std::string &notes) {
    std::string code = notes.substr(0, notes.find(" | "));
    const bool isCode = code.size() == 3 &&
                        std::all_of(code.begin(), code.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
    return isCode ? code : std::string();
}

std::string rowNotesCurrency(const std::string &hash, const std::string &notes) {
    return RowHash::isManual(hash) ? std::string() : leadingNotesCurrency(notes);
}

bool notesConvertedToEur(const std::string &notes) { return notes.rfind("EUR (", 0) == 0; }

namespace {
const std::string kFeeTag = " | Fee: ";
const std::string kWithheldTag = " | KESt: ";
const std::string kAssetClassTag = " | Class: ";
const std::string kPaidFromTag = " | From: ";
const std::string kOwnFeeTag = " | Own fee: ";
const std::string kOrderFeeTag = " | Order fee: ";
const std::string kCardRowTag = " | Card: ";
constexpr size_t kIsoTimeLength = 19;   // YYYY-MM-DDTHH:MM:SS

//! The text behind [tag] in the notes; "" = none.
std::string taggedText(const std::string &notes, const std::string &tag) {
    const size_t at = notes.find(tag);
    if (at == std::string::npos) return "";
    const size_t from = at + tag.size();
    const size_t end = notes.find(" | ", from);
    return notes.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

//! The number behind [tag] in the notes; 0 = none.
double taggedNumber(const std::string &notes, const std::string &tag) {
    const size_t at = notes.find(tag);
    if (at == std::string::npos) return 0.0;
    const size_t from = at + tag.size();
    const size_t end = notes.find(" | ", from);
    double v = 0;
    return SheetSerde::parseDecimal(notes.substr(from, end == std::string::npos ? std::string::npos : end - from), v) ? v : 0.0;
}
}

double notesFee(const std::string &notes) { return std::max(0.0, taggedNumber(notes, kFeeTag)); }

std::string withNotesFee(const std::string &notes, double fee) {
    if (!(fee > 0.0005)) return notes;
    return notes + kFeeTag + SheetSerde::formatDecimal(fee);
}

std::string withNotesOrderFee(const std::string &notes, const std::string &isin, double fee) {
    if (isin.empty() || !(fee > 0.0005)) return notes;
    return notes + kOrderFeeTag + isin + " " + SheetSerde::formatDecimal(fee);
}

std::pair<std::string, double> notesOrderFee(const std::string &notes) {
    const std::string text = taggedText(notes, kOrderFeeTag);
    const size_t space = text.rfind(' ');
    double fee = 0;
    if (space == std::string::npos || !SheetSerde::parseDecimal(text.substr(space + 1), fee) || !(fee > 0)) return {"", 0.0};
    return {text.substr(0, space), fee};
}

std::string notesAssetClass(const std::string &notes) { return taggedText(notes, kAssetClassTag); }

std::string notesPaidFrom(const std::string &notes) { return taggedText(notes, kPaidFromTag); }

long double notesOwnFee(const std::string &notes, const std::string &coin) {
    const std::string text = taggedText(notes, kOwnFeeTag);
    const size_t space = text.rfind(' ');
    double fee = 0;
    if (space == std::string::npos || text.substr(0, space) != coin || !SheetSerde::parseDecimal(text.substr(space + 1), fee)) return 0.0L;
    return std::max(0.0, fee);
}

std::string withNotesOwnFee(const std::string &notes, const std::string &coin, long double fee) {
    if (!(fee > 0.0L)) return notes;
    return notes + kOwnFeeTag + coin + " " + SheetSerde::formatDecimal(static_cast<double>(fee));
}

std::string withNotesPaidFrom(const std::string &notes, const std::string &place) {
    if (place.empty()) return notes;
    std::string plain = place;
    std::replace(plain.begin(), plain.end(), '|', '/');   // the notes' own separator
    return notes + kPaidFromTag + plain;
}

std::string withNotesAssetClass(const std::string &notes, const std::string &cls) {
    return cls.empty() ? notes : notes + kAssetClassTag + cls;
}

std::string cardRowMark(const std::tm &date, const std::string &description) {
    char time[32];
    std::strftime(time, sizeof(time), "%Y-%m-%dT%H:%M:%S", &date);
    std::string plain = description;
    std::replace(plain.begin(), plain.end(), '|', '/');   // the notes' own separator
    return std::string(time) + " " + plain;
}

std::string notesCardRow(const std::string &notes) {
    const size_t at = notes.rfind(kCardRowTag);
    if (at == std::string::npos) return "";
    const std::string mark = notes.substr(at + kCardRowTag.size());
    // The same words in the user's own note name no row.
    const bool timed = mark.size() > kIsoTimeLength && mark[4] == '-' && mark[7] == '-' && mark[10] == 'T' &&
                       mark[13] == ':' && mark[16] == ':' && mark[kIsoTimeLength] == ' ';
    return timed ? mark : "";
}

std::string withNotesCardRow(const std::string &notes, const std::string &mark) {
    return mark.empty() ? notes : notes + kCardRowTag + mark;
}

double notesWithheld(const std::string &notes) { return taggedNumber(notes, kWithheldTag); }

std::string withNotesWithheld(const std::string &notes, double tax) {
    if (!(std::fabs(tax) > 0.0005)) return notes;
    return notes + kWithheldTag + SheetSerde::formatDecimalSigned(tax);
}
