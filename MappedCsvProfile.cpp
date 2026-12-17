// MappedCsv: the profile line serde, the kind tokens and the built-in profiles.

#include "MappedCsv.h"
#include "MappedCsvDetail.h"

#include <algorithm>
#include <cctype>
#include "Util/Text.h"
#include "Util/Ids.h"

namespace MappedCsv {

const std::vector<std::string> kFields = {"date", "amount", "currency", "asset", "isin", "name", "quantity",
                                          "price", "fee", "tax", "kind", "description", "id",
                                          "iban", "mandate", "creditor", "account"};

namespace {

const std::vector<std::pair<Kind, const char *>> kKindTokens = {
        {Kind::Buy, "BUY"}, {Kind::Sell, "SELL"}, {Kind::Deposit, "DEPOSIT"}, {Kind::Withdrawal, "WITHDRAWAL"},
        {Kind::Dividend, "DIVIDEND"}, {Kind::Interest, "INTEREST"}, {Kind::Fee, "FEE"}, {Kind::Tax, "TAX"},
        {Kind::Card, "CARD"}, {Kind::Reward, "REWARD"}, {Kind::TransferIn, "TRANSFER_IN"},
        {Kind::TransferOut, "TRANSFER_OUT"}, {Kind::Ignore, "IGNORE"}};

} // namespace

using detail::stripBom;
using detail::trim;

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

std::string partyValue(const std::string &party, const std::string &key) {
    const std::string prefix = key + "=";
    for (const auto &part: TextUtil::splitRaw(party, '|'))
        if (part.rfind(prefix, 0) == 0) return decode(part.substr(prefix.size()));
    return "";
}

std::string normalizeHeaderCell(const std::string &s) {
    std::string out = stripBom(trim(s));
    out.erase(std::remove(out.begin(), out.end(), '"'), out.end());
    return TextUtil::lower(trim(out));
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
                         : p.target == Target::Card ? "card"
                         : p.target == Target::Bank ? "bank" : "cash");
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
    if (f[0] != "MP" || !IdUtil::isValidId(f[1])) return false;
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
            const std::string cu = TextUtil::upper(trim(value));
            if (cu.empty() || cu.size() > 10) return false;
            p.currency = cu;
        } else if (key == "t") {
            if (value == "crypto") p.target = Target::Crypto;
            else if (value == "securities") p.target = Target::Securities;
            else if (value == "card") p.target = Target::Card;
            else if (value == "cash") p.target = Target::Cash;
            else if (value == "bank") p.target = Target::Bank;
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

        // Steiermärkische Bank und Sparkassen, the Girokonto statement
        // CSV: signed amounts, no kind column. A bank account: its own
        // wallet in the card ledger (Spending reads it), out of the card
        // figures.
        static const char *const kStmkHeader[] = {
                "Buchungsdatum", "Partnername", "Partner IBAN", "BIC/SWIFT", "Partner Kontonummer", "Bankleitzahl",
                "Betrag", "Währung", "Buchungs-Details", "Buchungsreferenz", "Notiz", "Valutadatum",
                "Virtuelle Kartennummer", "Bezahlt mit", "App", "Zahlungsreferenz", "Mandats ID", "Creditor ID",
                "Eigener Kontoname", "Eigene IBAN", "Empfänger-Überprüfung", "Diese IBAN ist registriert auf"};
        Profile stmk;
        stmk.id = "stmk-umsaetze";
        stmk.name = "Sparkasse Stmk";
        stmk.delimiter = ';';
        stmk.decimal = 0;
        stmk.dateFormat = "auto";
        // Built through the same normalization the detection applies (it
        // lowercases ASCII only).
        for (const char *cell: kStmkHeader) {
            if (!stmk.signature.empty()) stmk.signature += ';';
            stmk.signature += normalizeHeaderCell(cell);
        }
        stmk.columns = {{"date", "Buchungsdatum"}, {"amount", "Betrag"}, {"currency", "Währung"},
                        {"description", "Buchungs-Details"}, {"name", "Partnername"}, {"id", "Buchungsreferenz"},
                        {"iban", "Partner IBAN"}, {"mandate", "Mandats ID"}, {"creditor", "Creditor ID"},
                        {"account", "Eigene IBAN"}};
        stmk.defaultKind = Kind::Deposit;
        stmk.sign = Sign::AsIs;
        stmk.currency = "EUR";
        stmk.target = Target::Bank;
        stmk.bookCash = true;
        list.push_back(stmk);
        return list;
    }();
    return kBuiltins;
}

const Profile *matchBuiltin(const std::vector<std::string> &lines) {
    for (const auto &profile: builtins())
        if (findHeader(lines, profile, false) >= 0) return &profile;
    return nullptr;
}

} // namespace MappedCsv
