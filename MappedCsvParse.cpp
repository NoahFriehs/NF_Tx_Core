// MappedCsv: the number and date readers, the header search and the row parse.

#include "MappedCsv.h"
#include "MappedCsvDetail.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <set>
#include "Util/Util.h"
#include "Util/Ids.h"
#include "Util/Text.h"

namespace MappedCsv {

using detail::stripBom;
using detail::trim;

namespace {

// A cell that becomes a wallet name: every core line splits on ';' and a
// row on line breaks, so neither may ride it.
std::string nameOf(const std::string &cell) {
    std::string out;
    for (char c: cell)
        if (c != ';' && c != '\n' && c != '\r') out += c;
    return trim(out);
}

// An asset or currency cell as a code.
std::string codeOf(const std::string &cell) { return TextUtil::upper(nameOf(cell)); }

// A currency cell: a sign stands for its currency.
std::string currencyOf(const std::string &cell) {
    const std::string code = codeOf(cell);
    if (code == "€") return "EUR";
    if (code == "$" || code == "US$") return "USD";
    if (code == "£") return "GBP";
    return code;
}

bool isCurrencyCode(const std::string &code) {
    return code.size() == 3 && std::all_of(code.begin(), code.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
}

// The cash direction a kind books when the file holds magnitudes.
double directionOf(Kind kind) {
    switch (kind) {
        case Kind::Buy:
        case Kind::Withdrawal:
        case Kind::Fee:
        case Kind::Tax:
        case Kind::Card:
            return -1.0;
        default:
            return 1.0;
    }
}

// The asset direction of a kind (0 = no asset leg).
double assetDirectionOf(Kind kind) {
    switch (kind) {
        case Kind::Buy:
        case Kind::Reward:
        case Kind::TransferIn:
            return 1.0;
        case Kind::Sell:
        case Kind::TransferOut:
            return -1.0;
        default:
            return 0.0;
    }
}

std::vector<std::string> headerCells(const std::string &line, char delimiter) {
    std::vector<std::string> cells = splitCsvLine(stripBom(line), delimiter);
    for (auto &cell: cells) cell = normalizeHeaderCell(cell);
    return cells;
}

std::string normalizedLine(const std::string &line, char delimiter) {
    std::string out;
    for (const auto &cell: headerCells(line, delimiter)) {
        if (!out.empty()) out += delimiter;
        out += cell;
    }
    return out;
}

bool hasAllColumns(const std::vector<std::string> &cells, const Profile &profile) {
    if (profile.columns.empty()) return false;
    for (const auto &[field, name]: profile.columns) {
        if (std::find(cells.begin(), cells.end(), normalizeHeaderCell(name)) == cells.end()) return false;
    }
    return true;
}

// Reads one number token of a date format; [width] digits at most.
bool readInt(const std::string &s, size_t &pos, int width, int &out) {
    size_t start = pos;
    int value = 0;
    while (pos < s.size() && pos - start < static_cast<size_t>(width) &&
           std::isdigit(static_cast<unsigned char>(s[pos]))) {
        value = value * 10 + (s[pos] - '0');
        ++pos;
    }
    if (pos == start) return false;
    out = value;
    return true;
}

//! The clock an "11:30 PM" means, from the 12-hour [hour] and the text after the time.
bool applyHalfDay(const std::string &tail, int &hour) {
    std::string mark;
    for (char c: tail) {
        if (std::isalpha(static_cast<unsigned char>(c))) mark += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else if (c != ' ' && c != '.') break;
    }
    if (mark != "am" && mark != "pm") return true;
    if (hour == 0) return mark == "am";   // "00:30 AM" is 00:30
    if (hour > 12) return mark == "pm";   // "14:30 PM" is 14:30
    hour = hour % 12 + (mark == "pm" ? 12 : 0);
    return true;
}

//! The first "H:MM" or "H:MM:SS" in [tail], what follows a date a format
//! without a time read ("02.01.2025, 14:30"); none = midnight.
bool readTimeIn(const std::string &tail, std::tm &tm) {
    for (size_t i = 0; i < tail.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(tail[i])) || (i > 0 && std::isdigit(static_cast<unsigned char>(tail[i - 1])))) continue;
        size_t pos = i;
        int hour = 0, minute = 0, second = 0;
        if (!readInt(tail, pos, 2, hour) || hour > 23 || pos >= tail.size() || tail[pos] != ':') continue;
        const size_t minuteAt = ++pos;
        if (!readInt(tail, pos, 2, minute) || pos - minuteAt != 2 || minute > 59) continue;
        if (pos + 1 < tail.size() && tail[pos] == ':' && std::isdigit(static_cast<unsigned char>(tail[pos + 1]))) {
            ++pos;
            if (!readInt(tail, pos, 2, second) || second > 60) continue;
        }
        if (!applyHalfDay(tail.substr(pos), hour)) return false;
        tm.tm_hour = hour;
        tm.tm_min = minute;
        tm.tm_sec = second;
        return true;
    }
    return true;
}

//! [findTime]: a format without a time still reads one that follows the date.
bool parseWithFormat(const std::string &s, const std::string &format, std::tm &out, bool findTime = false) {
    std::tm tm{};
    tm.tm_mday = 1;
    int year = -1, month = -1, day = -1;
    size_t pos = 0;
    for (size_t i = 0; i < format.size(); ++i) {
        const char f = format[i];
        if (f == '%' && i + 1 < format.size()) {
            const char spec = format[++i];
            int v = 0;
            switch (spec) {
                case 'Y':
                    if (!readInt(s, pos, 4, v)) return false;
                    year = v;
                    break;
                case 'y':
                    if (!readInt(s, pos, 2, v)) return false;
                    year = 2000 + v;
                    break;
                case 'm':
                    if (!readInt(s, pos, 2, v)) return false;
                    month = v;
                    break;
                case 'd':
                    if (!readInt(s, pos, 2, v)) return false;
                    day = v;
                    break;
                case 'H':
                    if (!readInt(s, pos, 2, v) || v > 23) return false;
                    tm.tm_hour = v;
                    break;
                case 'M':
                    if (!readInt(s, pos, 2, v) || v > 59) return false;
                    tm.tm_min = v;
                    break;
                case 'S':
                    if (!readInt(s, pos, 2, v) || v > 60) return false;
                    tm.tm_sec = v;
                    break;
                default:
                    return false;
            }
        } else {
            if (pos >= s.size() || s[pos] != f) return false;
            ++pos;
        }
    }
    // Trailing fractions or a zone ("…:05.123Z") are kept out of the time.
    if (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) return false;
    if (year < 1900 || month < 1 || month > 12 || day < 1 || day > 31) return false;
    static const int kDays[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (day > kDays[month - 1]) return false;
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (month == 2 && day == 29 && !leap) return false;
    const std::string tail = s.substr(pos);
    if (format.find("%H") != std::string::npos) {
        if (!applyHalfDay(tail, tm.tm_hour)) return false;
    } else if (findTime && !readTimeIn(tail, tm)) {
        return false;
    }
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    out = tm;
    return true;
}

std::string dateText(const std::tm &t) {
    char buf[80];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                  t.tm_hour, t.tm_min, t.tm_sec);
    return buf;
}

std::string numberText(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.10g", v);
    return buf;
}

} // namespace

namespace {

// The marks besides the decimal one group thousands: three digits after each,
// and no lone zero in front ("0.125" read with a decimal comma is no 125).
bool groupsThousands(const std::string &s, char decimal) {
    const std::string whole = s.substr(0, s.find(decimal));
    const size_t first = whole.find_first_of(".,");
    if (s.find_first_of(".,", s.find(decimal) == std::string::npos ? s.size() : s.find(decimal) + 1) != std::string::npos)
        return false;   // a mark after the decimal one
    if (first == std::string::npos) return true;
    if (first == 0 || whole[0] == '0') return false;
    for (size_t at = first; at != std::string::npos;) {
        const size_t next = whole.find_first_of(".,", at + 1);
        if ((next == std::string::npos ? whole.size() : next) - at - 1 != 3) return false;
        at = next;
    }
    return true;
}

} // namespace

namespace {

// The digits at [at], after a blank, are the next group of three ("1 234").
bool continuesGroups(const std::string &t, size_t at) {
    size_t n = 0;
    while (at + n < t.size() && std::isdigit(static_cast<unsigned char>(t[at + n]))) ++n;
    return n == 3;
}

} // namespace

bool parseNumber(const std::string &raw, char decimal, double &out) {
    std::string s;
    bool negative = false;
    std::string t = trim(raw);
    // U+2212 MINUS SIGN (typeset exports) is a minus, not a skipped symbol.
    for (size_t at = t.find("\xE2\x88\x92"); at != std::string::npos; at = t.find("\xE2\x88\x92", at + 1))
        t.replace(at, 3, "-");
    if (t.size() >= 2 && t.front() == '(' && t.back() == ')') {
        negative = true;
        t = t.substr(1, t.size() - 2);
    }
    std::string exponent;   // "e-7": spreadsheets write small amounts in scientific notation
    for (size_t i = 0; i < t.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(t[i]);
        if (!exponent.empty() && (std::isdigit(c) || c == '.' || c == ',' || c == '-')) {
            return false;   // a number after the exponent
        }
        if ((c == 'e' || c == 'E') && i > 0 && std::isdigit(static_cast<unsigned char>(t[i - 1]))) {
            size_t j = i + 1;
            std::string e = "e";
            if (j < t.size() && (t[j] == '+' || t[j] == '-')) e += t[j++];
            const size_t digitsFrom = j;
            while (j < t.size() && std::isdigit(static_cast<unsigned char>(t[j]))) e += t[j++];
            if (j > digitsFrom) {
                exponent = e;
                i = j - 1;
                continue;
            }
            if (e.size() > 1) return false;   // "1e+" without digits
        }
        if (std::isdigit(c) && std::any_of(s.begin(), s.end(), [](unsigned char d) { return std::isdigit(d) != 0; })) {
            // A code after the number may hold digits: "5 C98", "100 1INCH".
            const size_t blank = t.find_last_of(' ', i);
            if (blank != std::string::npos && t.find_first_not_of(' ', blank + 1) == i && !continuesGroups(t, i)) {
                const size_t end = std::min(t.find(' ', i), t.size());
                if (!std::any_of(t.begin() + static_cast<long>(i), t.begin() + static_cast<long>(end),
                                 [](unsigned char l) { return std::isalpha(l) != 0; }))
                    return false;   // a second number
                i = end - 1;
                continue;
            }
        }
        if (std::isdigit(c) || c == '.' || c == ',') {
            s += static_cast<char>(c);
        } else if (std::isalpha(c) && !s.empty() && std::isdigit(static_cast<unsigned char>(s.back()))) {
            // The unit of the number, whole ("LUNA2"); a number after it is a second one.
            const size_t end = std::min(t.find(' ', i), t.size());
            if (t.find_first_of("0123456789", end) != std::string::npos) return false;
            i = end - 1;
        } else if (c == '-') {
            if (s.empty() || i + 1 == t.size()) negative = !negative;
            else return false;   // a minus inside the digits: not a number
        } else if (c == '+' || c == '$' || c == '\'' || std::isspace(c) || std::isalpha(c) || c >= 0x80 || c == '"') {
            continue;  // signs, blanks, NBSP, currency codes and symbols
        } else {
            return false;
        }
    }
    if (s.empty() || std::none_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
        return false;
    char mark = decimal;
    if (mark == 0) {
        const size_t dot = s.rfind('.'), comma = s.rfind(',');
        if (dot == std::string::npos && comma == std::string::npos) mark = '.';
        else if (dot == std::string::npos) mark = ',';
        else if (comma == std::string::npos) mark = '.';
        else mark = dot > comma ? '.' : ',';
        // One mark repeated ("1.234.567") is a thousands mark.
        if (std::count(s.begin(), s.end(), mark) > 1) mark = mark == '.' ? ',' : '.';
    }
    if (!groupsThousands(s, mark)) return false;
    std::string clean;
    bool seenMark = false;
    for (char c: s) {
        if (c == mark) {
            if (seenMark) return false;
            seenMark = true;
            clean += '.';
        } else if (c == '.' || c == ',') {
            continue;  // thousands mark
        } else {
            clean += c;
        }
    }
    clean += exponent;
    try {
        size_t used = 0;
        const double v = std::stod(clean, &used);
        if (used != clean.size() || !std::isfinite(v)) return false;
        out = negative ? -v : v;
        return true;
    } catch (...) {
        return false;
    }
}

namespace {

// The decimal mark one number proves ('\0' = none: "1,234" may be either).
char decimalEvidence(const std::string &cell) {
    std::string marks;
    size_t lastMark = std::string::npos, digitsAfter = 0;
    for (size_t i = 0; i < cell.size(); ++i) {
        const char c = cell[i];
        if ((c == 'e' || c == 'E') && i > 0 && std::isdigit(static_cast<unsigned char>(cell[i - 1]))) break;
        if (c == '.' || c == ',') {
            marks += c;
            lastMark = i;
            digitsAfter = 0;
        } else if (std::isdigit(static_cast<unsigned char>(c)) && lastMark != std::string::npos) {
            ++digitsAfter;
        }
    }
    if (marks.empty()) return 0;
    const char last = marks.back();
    const char other = last == '.' ? ',' : '.';
    if (marks.find(other) != std::string::npos) return last;      // "1.234,5"
    if (marks.size() > 1) return other;                           // "1.234.567"
    if (digitsAfter != 3) return last;                            // "12,5" yes, "1,234" no
    const size_t digit = cell.find_first_of("0123456789");
    return digit < lastMark && cell[digit] == '0' ? last : 0;     // "0.125": no thousands group starts with 0
}

// One decimal mark for the whole file: a value that proves it ("12,50")
// decides the ambiguous ones ("1,234"). Conflicting evidence keeps the
// per-value guess.
char inferDecimal(const std::vector<std::string> &lines, size_t from, const std::map<std::string, size_t> &col,
                  char delimiter) {
    bool dot = false, comma = false;
    for (size_t i = from; i < lines.size(); ++i) {
        const std::vector<std::string> f = splitCsvLine(lines[i], delimiter);
        for (const char *field: {"amount", "quantity", "price", "fee", "tax"}) {
            const auto it = col.find(field);
            if (it == col.end() || it->second >= f.size()) continue;
            const char mark = decimalEvidence(f[it->second]);
            dot = dot || mark == '.';
            comma = comma || mark == ',';
        }
    }
    return dot == comma ? 0 : (dot ? '.' : ',');
}

// "03/25/2025" can only be month first, and one file writes all its dates alike.
bool monthFirst(const std::vector<std::string> &lines, size_t from, size_t column, char delimiter) {
    bool second = false;
    for (size_t i = from; i < lines.size(); ++i) {
        const std::vector<std::string> f = splitCsvLine(lines[i], delimiter);
        if (column >= f.size()) continue;
        int a = 0, b = 0;
        if (std::sscanf(trim(f[column]).c_str(), "%2d/%2d/", &a, &b) != 2) continue;
        if (a > 12) return false;
        second = second || b > 12;
    }
    return second;
}

} // namespace

bool parseDate(const std::string &raw, const std::string &format, std::tm &out) {
    const std::string s = trim(raw);
    if (format != "auto") return parseWithFormat(s, format, out);
    static const std::vector<std::string> kAuto = {
            "%Y-%m-%dT%H:%M:%S", "%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M", "%Y-%m-%d",
            "%d.%m.%Y %H:%M:%S", "%d.%m.%Y %H:%M", "%d.%m.%Y", "%d.%m.%y",
            "%d/%m/%Y %H:%M:%S", "%d/%m/%Y %H:%M", "%d/%m/%Y"};
    for (const auto &f: kAuto)
        if (parseWithFormat(s, f, out, true)) return true;
    return false;
}

int findHeader(const std::vector<std::string> &lines, const Profile &profile, bool forImport) {
    if (profile.matchByColumns) {
        // The header may follow a title block of any length.
        for (size_t i = 0; i < lines.size() && i < 20; ++i)
            if (hasAllColumns(headerCells(lines[i], profile.delimiter), profile)) return static_cast<int>(i);
        return -1;
    }
    const auto index = static_cast<size_t>(profile.headerRows);
    if (index >= lines.size()) return -1;
    if (!profile.signature.empty() && normalizedLine(lines[index], profile.delimiter) == profile.signature)
        return static_cast<int>(index);
    return forImport ? static_cast<int>(index) : -1;
}

Result parse(const std::vector<std::string> &physical, const Profile &profile) {
    Result result;
    std::vector<size_t> startLines;
    const std::vector<std::string> lines = joinQuotedRecords(physical, profile.delimiter, 20, &startLines);
    result.header = findHeader(lines, profile, true);
    if (result.header < 0) return result;
    const std::vector<std::string> cells = headerCells(lines[result.header], profile.delimiter);
    std::map<std::string, size_t> col;
    for (const auto &[field, name]: profile.columns) {
        const auto it = std::find(cells.begin(), cells.end(), normalizeHeaderCell(name));
        if (it != cells.end()) col[field] = static_cast<size_t>(it - cells.begin());
    }
    if (col.count("date") == 0) {
        result.errors.push_back({startLines[static_cast<size_t>(result.header)] + 1, "columns"});
        result.header = -1;
        return result;
    }
    // Exact kind words first, then the longest contained word.
    std::vector<std::pair<std::string, Kind>> rules;
    for (const auto &[word, kind]: profile.kinds) rules.emplace_back(TextUtil::lower(trim(word)), kind);
    std::sort(rules.begin(), rules.end(),
              [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });

    const char decimal = profile.decimal != 0
                                 ? profile.decimal
                                 : inferDecimal(lines, static_cast<size_t>(result.header) + 1, col, profile.delimiter);
    const bool american = profile.dateFormat == "auto" &&
                          monthFirst(lines, static_cast<size_t>(result.header) + 1, col.at("date"), profile.delimiter);
    const auto readDate = [&](const std::string &text, std::tm &out) {
        if (american)
            for (const char *format: {"%m/%d/%Y %H:%M:%S", "%m/%d/%Y %H:%M", "%m/%d/%Y"})
                if (parseWithFormat(trim(text), format, out, true)) return true;
        return parseDate(text, profile.dateFormat, out);
    };
    for (size_t i = static_cast<size_t>(result.header) + 1; i < lines.size(); ++i) {
        std::string line = lines[i];
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (trim(line).empty()) continue;
        const std::vector<std::string> f = splitCsvLine(line, profile.delimiter);
        auto cell = [&](const char *field) -> std::string {
            const auto it = col.find(field);
            if (it == col.end() || it->second >= f.size()) return "";
            return trim(f[it->second]);
        };
        auto number = [&](const char *field, double &out) {
            const std::string c = cell(field);
            return !c.empty() && parseNumber(c, decimal, out);
        };
        Row row;
        row.line = startLines[i] + 1;
        if (!readDate(cell("date"), row.date)) {
            result.errors.push_back({row.line, "date"});
            continue;
        }
        row.word = cell("kind");
        row.kind = profile.defaultKind;
        if (!row.word.empty()) {
            const std::string w = TextUtil::lower(row.word);
            bool matched = false;
            for (const auto &[word, kind]: rules) {
                if (w == word) {
                    row.kind = kind;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                for (const auto &[word, kind]: rules) {
                    if (!word.empty() && w.find(word) != std::string::npos) {
                        row.kind = kind;
                        break;
                    }
                }
            }
        }
        if (row.kind == Kind::Ignore) {
            ++result.ignored;
            continue;
        }
        // A money account has no asset to move: a transfer is money in or out.
        if (profile.target != Target::Crypto && profile.target != Target::Securities) {
            if (row.kind == Kind::TransferIn) row.kind = Kind::Deposit;
            if (row.kind == Kind::TransferOut) row.kind = Kind::Withdrawal;
        }
        double quantity = 0.0, price = 0.0, amount = 0.0;
        const bool hasQuantity = number("quantity", quantity);
        const bool hasPrice = number("price", price);
        bool hasAmount = number("amount", amount);
        if (!hasAmount && hasQuantity && hasPrice) {
            amount = std::fabs(quantity) * std::fabs(price);
            hasAmount = true;
        }
        const double assetDir = assetDirectionOf(row.kind);
        const bool assetLeg = assetDir != 0.0 && (profile.target == Target::Crypto ||
                                                  profile.target == Target::Securities);
        if (assetLeg && !hasQuantity) {
            result.errors.push_back({row.line, "quantity"});
            continue;
        }
        const bool needsAmount = row.kind != Kind::Reward && row.kind != Kind::TransferIn &&
                                 row.kind != Kind::TransferOut;
        if (needsAmount && !hasAmount) {
            result.errors.push_back({row.line, "amount"});
            continue;
        }
        if (profile.sign == Sign::Negate) amount = -amount;
        // Both signs against the kind: a cancelled trade. Read as a trade it
        // would count twice, so it is reported instead.
        if (profile.sign != Sign::ByKind && assetLeg && hasAmount &&
            ((row.kind == Kind::Buy && amount > 0 && quantity < 0) ||
             (row.kind == Kind::Sell && amount < 0 && quantity > 0))) {
            result.errors.push_back({row.line, "amount"});
            continue;
        }
        if (profile.sign == Sign::ByKind) {
            amount = std::fabs(amount) * directionOf(row.kind);
        } else if (row.kind == Kind::Deposit || row.kind == Kind::Withdrawal) {
            row.kind = amount < 0 ? Kind::Withdrawal : Kind::Deposit;
        } else if (row.kind == Kind::Buy || row.kind == Kind::Sell) {
            amount = std::fabs(amount) * directionOf(row.kind);
        } else if (row.kind == Kind::Reward || row.kind == Kind::TransferIn || row.kind == Kind::TransferOut) {
            amount = std::fabs(amount);
        }
        row.cash = amount;
        row.quantity = std::fabs(quantity) * (assetDir == 0.0 ? 1.0 : assetDir);
        double fee = 0.0, tax = 0.0;
        // "-" or "n/a" is no fee; digits that do not read are a fee we would lose.
        const auto unreadable = [&](const char *field, double &out) {
            return !number(field, out) && cell(field).find_first_of("0123456789") != std::string::npos;
        };
        if (unreadable("fee", fee) || unreadable("tax", tax)) {
            result.errors.push_back({row.line, "amount"});
            continue;
        }
        row.fee = std::fabs(fee);
        row.tax = std::fabs(tax);
        row.currency = currencyOf(cell("currency"));
        // A coin file may pay in USDT; elsewhere another shape is a wrongly mapped column, which would become a wallet.
        if (profile.target != Target::Crypto && !row.currency.empty()) {
            if (row.currency == "EURO") row.currency = "EUR";
            if (!isCurrencyCode(row.currency)) {
                result.errors.push_back({row.line, "currency"});
                continue;
            }
        }
        if (row.currency.empty()) row.currency = profile.currency;
        row.name = cell("name");
        row.id = cell("id");
        for (const char *key: {"iban", "mandate", "creditor", "account"}) {
            const std::string value = cell(key);
            if (value.empty()) continue;
            if (!row.party.empty()) row.party += '|';
            row.party += std::string(key) + "=" + encode(value);
        }
        // A bank row's text is its purpose when it has one: the partner's
        // name rides along for the cash-flow destinations.
        if (profile.target == Target::Bank && !row.name.empty()) {
            if (!row.party.empty()) row.party += '|';
            row.party += "name=" + encode(row.name);
        }
        if (profile.target == Target::Crypto) {
            row.asset = codeOf(cell("asset"));
        } else if (profile.target == Target::Securities) {
            const std::string isin = TextUtil::upper(cell("isin"));
            row.asset = IdUtil::isIsin(isin) ? isin : codeOf(cell("asset"));
            if (row.asset.empty()) row.asset = nameOf(row.name);
        }
        if (assetLeg && row.asset.empty()) {
            result.errors.push_back({row.line, "columns"});
            continue;
        }
        row.description = cell("description");
        if (row.description.empty()) row.description = row.name;
        if (row.description.empty()) row.description = row.word;
        result.rows.push_back(row);
    }
    return result;
}

std::vector<std::string> preview(const std::vector<std::string> &lines, const Profile &profile, size_t maxRows) {
    std::vector<std::string> out;
    out.push_back(std::string("SIG;") + (findHeader(lines, profile, false) >= 0 ? "1" : "0"));
    const Result r = parse(lines, profile);
    // The header as the detection compares it (the profile's signature to save).
    if (r.header >= 0) {
        const std::vector<std::string> joined = joinQuotedRecords(lines, profile.delimiter);
        out.push_back("HDR;" + encode(normalizedLine(joined[static_cast<size_t>(r.header)], profile.delimiter)));
    }
    std::set<std::string> assets;
    std::string first, last;
    for (const auto &row: r.rows) {
        if (!row.asset.empty()) assets.insert(row.asset);
        const std::string d = dateText(row.date);
        if (first.empty() || d < first) first = d;
        if (last.empty() || d > last) last = d;
    }
    for (size_t i = 0; i < r.rows.size() && i < maxRows; ++i) {
        const Row &row = r.rows[i];
        out.push_back("ROW;" + dateText(row.date) + ";" + kindToken(row.kind) + ";" + encode(row.asset) + ";" +
                      numberText(row.quantity) + ";" + numberText(row.cash) + ";" + numberText(row.fee) + ";" +
                      numberText(row.tax) + ";" + encode(row.currency) + ";" + encode(row.description));
    }
    for (size_t i = 0; i < r.errors.size() && i < maxRows; ++i)
        out.push_back("ERR;" + std::to_string(r.errors[i].line) + ";" + r.errors[i].reason);
    out.push_back("SUM;" + std::to_string(r.rows.size()) + ";" + std::to_string(r.errors.size()) + ";" +
                  std::to_string(r.ignored) + ";" + std::to_string(assets.size()) + ";" + first.substr(0, 10) +
                  ";" + last.substr(0, 10));
    return out;
}

} // namespace MappedCsv
