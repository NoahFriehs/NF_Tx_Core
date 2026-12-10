#include "MappedCsv.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <set>
#include "Util/Util.h"

namespace MappedCsv {

const std::vector<std::string> kFields = {"date", "amount", "currency", "asset", "isin", "name", "quantity",
                                          "price", "fee", "tax", "kind", "description", "id"};

namespace {

const std::vector<std::pair<Kind, const char *>> kKindTokens = {
        {Kind::Buy, "BUY"}, {Kind::Sell, "SELL"}, {Kind::Deposit, "DEPOSIT"}, {Kind::Withdrawal, "WITHDRAWAL"},
        {Kind::Dividend, "DIVIDEND"}, {Kind::Interest, "INTEREST"}, {Kind::Fee, "FEE"}, {Kind::Tax, "TAX"},
        {Kind::Card, "CARD"}, {Kind::Reward, "REWARD"}, {Kind::TransferIn, "TRANSFER_IN"},
        {Kind::TransferOut, "TRANSFER_OUT"}, {Kind::Ignore, "IGNORE"}};

std::string lower(std::string s) {
    for (char &c: s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string upper(std::string s) {
    for (char &c: s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s);

// A cell that becomes a wallet name: every core line splits on ';' and a
// row on line breaks, so neither may ride it.
std::string nameOf(const std::string &cell) {
    std::string out;
    for (char c: cell)
        if (c != ';' && c != '\n' && c != '\r') out += c;
    return trim(out);
}

// An asset or currency cell as a code.
std::string codeOf(const std::string &cell) { return upper(nameOf(cell)); }

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool validId(const std::string &id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(),
                       [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-'; });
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

bool validIsin(const std::string &s) {
    if (s.size() != 12) return false;
    if (!std::isalpha(static_cast<unsigned char>(s[0])) || !std::isalpha(static_cast<unsigned char>(s[1])))
        return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)); });
}

std::string stripBom(std::string s) {
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);
    return s;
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

bool parseWithFormat(const std::string &s, const std::string &format, std::tm &out) {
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

std::string kindToken(Kind kind) {
    for (const auto &[k, token]: kKindTokens)
        if (k == kind) return token;
    return "IGNORE";
}

bool kindFromToken(const std::string &token, Kind &out) {
    for (const auto &[k, t]: kKindTokens) {
        if (token == t) {
            out = k;
            return true;
        }
    }
    return false;
}

std::string encode(const std::string &s) {
    static const char *kHex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c: s) {
        if (c == ';' || c == '|' || c == '=' || c == '%' || c == '\n' || c == '\r' || c == '\t') {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0xF];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

std::string decode(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string normalizeHeaderCell(const std::string &s) {
    std::string out = stripBom(trim(s));
    out.erase(std::remove(out.begin(), out.end(), '"'), out.end());
    return lower(trim(out));
}

std::string toLine(const Profile &p) {
    std::vector<std::pair<std::string, std::string>> kv;
    kv.emplace_back("d", std::string(1, p.delimiter));
    kv.emplace_back("dc", p.decimal == 0 ? "auto" : std::string(1, p.decimal));
    kv.emplace_back("df", p.dateFormat);
    kv.emplace_back("hr", std::to_string(p.headerRows));
    if (!p.signature.empty()) kv.emplace_back("sig", p.signature);
    if (p.matchByColumns) kv.emplace_back("mc", "1");
    for (const auto &[field, name]: p.columns) kv.emplace_back("c." + field, name);
    for (const auto &[word, kind]: p.kinds) kv.emplace_back("k." + word, kindToken(kind));
    kv.emplace_back("kd", kindToken(p.defaultKind));
    kv.emplace_back("sg", p.sign == Sign::AsIs ? "asis" : p.sign == Sign::Negate ? "negate" : "bykind");
    kv.emplace_back("cu", p.currency);
    kv.emplace_back("t", p.target == Target::Crypto ? "crypto"
                         : p.target == Target::Securities ? "securities"
                         : p.target == Target::Card ? "card" : "cash");
    kv.emplace_back("cl", p.bookCash ? "1" : "0");
    if (!p.verified) kv.emplace_back("v", "0");
    if (p.domestic) kv.emplace_back("dm", "1");
    for (const auto &[k, v]: p.extra) kv.emplace_back(k, v);
    std::string body;
    for (const auto &[k, v]: kv) {
        if (!body.empty()) body += '|';
        body += encode(k) + "=" + encode(v);
    }
    return "MP;" + p.id + ";" + encode(p.name) + ";" + body;
}

bool fromLine(const std::string &line, Profile &out) {
    std::vector<std::string> f;
    size_t start = 0;
    for (int i = 0; i < 3; ++i) {
        const size_t sep = line.find(';', start);
        if (sep == std::string::npos) return false;
        f.push_back(line.substr(start, sep - start));
        start = sep + 1;
    }
    f.push_back(line.substr(start));
    if (f[0] != "MP" || !validId(f[1])) return false;
    // A raw ';' or '|' inside a value would have been encoded.
    if (f[3].find(';') != std::string::npos) return false;
    Profile p;
    p.id = f[1];
    p.name = decode(f[2]);
    if (p.name.empty() || p.name.size() > 64) return false;
    p.columns.clear();
    size_t pos = 0;
    while (pos <= f[3].size()) {
        const size_t bar = f[3].find('|', pos);
        const std::string pair = f[3].substr(pos, bar == std::string::npos ? std::string::npos : bar - pos);
        pos = bar == std::string::npos ? f[3].size() + 1 : bar + 1;
        if (pair.empty()) continue;
        const size_t eq = pair.find('=');
        if (eq == std::string::npos) return false;
        const std::string key = decode(pair.substr(0, eq));
        const std::string value = decode(pair.substr(eq + 1));
        if (key == "d") {
            if (value.size() != 1) return false;
            p.delimiter = value[0];
        } else if (key == "dc") {
            if (value == "auto") p.decimal = 0;
            else if (value == "." || value == ",") p.decimal = value[0];
            else return false;
        } else if (key == "df") {
            if (value != "auto" && value.find('%') == std::string::npos) return false;
            p.dateFormat = value;
        } else if (key == "hr") {
            if (value.empty() || value.size() > 2 ||
                !std::all_of(value.begin(), value.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
                return false;
            p.headerRows = std::stoi(value);
        } else if (key == "sig") {
            p.signature = value;
        } else if (key == "mc") {
            p.matchByColumns = value == "1";
        } else if (key.rfind("c.", 0) == 0) {
            const std::string field = key.substr(2);
            if (std::find(kFields.begin(), kFields.end(), field) == kFields.end()) {
                p.extra[key] = value;   // a field of a later build
            } else if (!value.empty()) {
                p.columns[field] = value;
            }
        } else if (key.rfind("k.", 0) == 0) {
            Kind kind;
            if (!kindFromToken(value, kind) || key.size() <= 2) return false;
            p.kinds.emplace_back(key.substr(2), kind);
        } else if (key == "kd") {
            if (!kindFromToken(value, p.defaultKind)) return false;
        } else if (key == "sg") {
            if (value == "asis") p.sign = Sign::AsIs;
            else if (value == "negate") p.sign = Sign::Negate;
            else if (value == "bykind") p.sign = Sign::ByKind;
            else return false;
        } else if (key == "cu") {
            const std::string cu = upper(trim(value));
            if (cu.empty() || cu.size() > 10) return false;
            p.currency = cu;
        } else if (key == "t") {
            if (value == "crypto") p.target = Target::Crypto;
            else if (value == "securities") p.target = Target::Securities;
            else if (value == "card") p.target = Target::Card;
            else if (value == "cash") p.target = Target::Cash;
            else return false;
        } else if (key == "cl") {
            p.bookCash = value != "0";
        } else if (key == "v") {
            p.verified = value != "0";
        } else if (key == "dm") {
            p.domestic = value == "1";
        } else {
            p.extra[key] = value;
        }
    }
    if (p.columns.count("date") == 0) return false;
    out = p;
    return true;
}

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
        if (std::isdigit(c) || c == '.' || c == ',') {
            s += static_cast<char>(c);
        } else if (c == '-') {
            if (s.empty() || i + 1 == t.size()) negative = !negative;
            else return false;   // a minus inside the digits: not a number
        } else if (c == '+' || c == '\'' || std::isspace(c) || std::isalpha(c) || c >= 0x80 || c == '"') {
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
    return digitsAfter == 3 ? 0 : last;                           // "12,5" yes, "1,234" no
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

} // namespace

bool parseDate(const std::string &raw, const std::string &format, std::tm &out) {
    const std::string s = trim(raw);
    if (format != "auto") return parseWithFormat(s, format, out);
    static const std::vector<std::string> kAuto = {
            "%Y-%m-%dT%H:%M:%S", "%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M", "%Y-%m-%d",
            "%d.%m.%Y %H:%M:%S", "%d.%m.%Y %H:%M", "%d.%m.%Y", "%d.%m.%y",
            "%d/%m/%Y %H:%M:%S", "%d/%m/%Y %H:%M", "%d/%m/%Y"};
    for (const auto &f: kAuto)
        if (parseWithFormat(s, f, out)) return true;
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
    const std::vector<std::string> lines = joinQuotedRecords(physical, profile.delimiter);
    result.header = findHeader(lines, profile, true);
    if (result.header < 0) return result;
    const std::vector<std::string> cells = headerCells(lines[result.header], profile.delimiter);
    std::map<std::string, size_t> col;
    for (const auto &[field, name]: profile.columns) {
        const auto it = std::find(cells.begin(), cells.end(), normalizeHeaderCell(name));
        if (it != cells.end()) col[field] = static_cast<size_t>(it - cells.begin());
    }
    if (col.count("date") == 0) {
        result.errors.push_back({static_cast<size_t>(result.header) + 1, "columns"});
        result.header = -1;
        return result;
    }
    // Exact kind words first, then the longest contained word.
    std::vector<std::pair<std::string, Kind>> rules;
    for (const auto &[word, kind]: profile.kinds) rules.emplace_back(lower(trim(word)), kind);
    std::sort(rules.begin(), rules.end(),
              [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });

    const char decimal = profile.decimal != 0
                                 ? profile.decimal
                                 : inferDecimal(lines, static_cast<size_t>(result.header) + 1, col, profile.delimiter);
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
        row.line = i + 1;
        if (!parseDate(cell("date"), profile.dateFormat, row.date)) {
            result.errors.push_back({row.line, "date"});
            continue;
        }
        row.word = cell("kind");
        row.kind = profile.defaultKind;
        if (!row.word.empty()) {
            const std::string w = lower(row.word);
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
        if (number("fee", fee)) row.fee = std::fabs(fee);
        if (number("tax", tax)) row.tax = std::fabs(tax);
        row.currency = codeOf(cell("currency"));
        if (row.currency.empty()) row.currency = profile.currency;
        row.name = cell("name");
        row.id = cell("id");
        if (profile.target == Target::Crypto) {
            row.asset = codeOf(cell("asset"));
        } else if (profile.target == Target::Securities) {
            const std::string isin = upper(cell("isin"));
            row.asset = validIsin(isin) ? isin : codeOf(cell("asset"));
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

const Profile &flatexDepot() {
    static const Profile kProfile = [] {
        // flatex Depotumsätze, from public converters and forum posts (no
        // real file yet): ';'-separated, columns found by name, the booking
        // text decides the kind, the quantity is negative on sales.
        Profile flatex;
        flatex.id = "flatex-depot";
        flatex.name = "flatex";
        flatex.delimiter = ';';
        flatex.decimal = 0;
        flatex.dateFormat = "auto";
        flatex.matchByColumns = true;
        flatex.columns = {{"date", "Buchtag"}, {"isin", "ISIN"}, {"quantity", "Nominal"}, {"price", "Kurs"},
                          {"kind", "Buchungsinformationen"}};
        flatex.kinds = {{"Kauf", Kind::Buy}, {"Verkauf", Kind::Sell}, {"Ablauf", Kind::Sell},
                        {"vorz. KO", Kind::Sell}, {"Thesaurierung", Kind::Ignore}};
        flatex.defaultKind = Kind::Ignore;
        flatex.sign = Sign::ByKind;
        flatex.currency = "EUR";
        flatex.target = Target::Securities;
        flatex.bookCash = false;
        flatex.verified = false;
        // flatex.at, the Austrian bank: it withholds the KESt.
        flatex.domestic = true;
        return flatex;
    }();
    return kProfile;
}

const std::vector<Profile> &builtins() {
    static const std::vector<Profile> kBuiltins = [] {
        std::vector<Profile> list;
        // flatex Depotumsätze (flatexDepot) is disabled: flatex.at offers
        // its customers no transaction CSV, flatex comes in as trade
        // confirmation PDFs (Mode::Flatex).


        // The app's watch-only address sync (its own rendering of public
        // chain data): coins in and out of the user's own addresses. An
        // outgoing quantity already includes the network fee.
        Profile onchain;
        onchain.id = "onchain";
        onchain.name = "On-chain";
        onchain.delimiter = ',';
        onchain.decimal = '.';
        onchain.dateFormat = "auto";
        onchain.signature = "chain_time,direction,asset,quantity,txid,note";
        onchain.columns = {{"date", "chain_time"}, {"kind", "direction"}, {"asset", "asset"},
                           {"quantity", "quantity"}, {"id", "txid"}, {"description", "note"}};
        onchain.kinds = {{"in", Kind::TransferIn}, {"out", Kind::TransferOut}};
        onchain.defaultKind = Kind::Ignore;
        onchain.sign = Sign::ByKind;
        onchain.currency = "EUR";
        onchain.target = Target::Crypto;
        onchain.bookCash = false;
        list.push_back(onchain);
        return list;
    }();
    return kBuiltins;
}

const Profile *matchBuiltin(const std::vector<std::string> &lines) {
    for (const auto &profile: builtins())
        if (findHeader(lines, profile, false) >= 0) return &profile;
    return nullptr;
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
