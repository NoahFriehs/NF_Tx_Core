#include "TradeRepublic.h"
#include "FileLog.h"

#include "Util/Util.h"
#include "Util/Text.h"

#include <cmath>
#include <cstdlib>
#include <tuple>
#include <map>
#include <algorithm>
#include <regex>

namespace {

const std::map<std::string, int> &months() {
    static const std::map<std::string, int> m{
            {"Jän.", 0}, {"Jan.", 0}, {"Feb.", 1}, {"März", 2}, {"Mär.", 2}, {"Mar.", 2}, {"Apr.", 3},
            {"Mai", 4}, {"May", 4}, {"Juni", 5}, {"Jun.", 5}, {"June", 5}, {"Juli", 6}, {"Jul.", 6},
            {"July", 6}, {"Aug.", 7}, {"Sep.", 8}, {"Sept.", 8}, {"Okt.", 9}, {"Oct.", 9}, {"Nov.", 10},
            {"Dez.", 11}, {"Dec.", 11}};
    return m;
}

std::string collapse(const std::string &s) {
    std::string out;
    bool space = false;
    for (char c: s) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

const std::regex kAmount("€ ?(-?[0-9.]+,[0-9]{2})");

} // namespace

namespace TrStatement {

bool looksLikeStatement(const std::vector<std::string> &lines) {
    for (size_t i = 0; i < lines.size() && i < 3; ++i) {
        std::string l = lines[i];
        if (l.rfind("\xEF\xBB\xBF", 0) == 0) l.erase(0, 3);
        if (l.rfind("TRADE REPUBLIC BANK", 0) == 0) return true;
    }
    return false;
}

namespace {

std::string withoutBom(std::string line) {
    if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    return line;
}

//! The export's number ("-1.00", "" = 0); false when it is none.
bool exportNumber(const std::string &s, double &out) {
    if (s.empty()) {
        out = 0;
        return true;
    }
    char *end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end && *end == '\0' && std::isfinite(out);
}

} // namespace

bool looksLikeCsv(const std::vector<std::string> &lines) {
    if (lines.empty()) return false;
    std::string header = withoutBom(lines[0]);
    header.erase(std::remove(header.begin(), header.end(), '"'), header.end());
    return header.rfind("datetime,date,account_type,category,type,asset_class,name,symbol,shares,price,"
                        "amount,fee,tax,currency", 0) == 0;
}

Statement parseCsv(const std::vector<std::string> &lines) {
    Statement st;
    const std::vector<std::string> records = joinQuotedRecords(lines, ',');
    if (records.empty()) return st;
    std::map<std::string, size_t> column;
    const auto header = splitCsvLine(withoutBom(records[0]), ',');
    for (size_t i = 0; i < header.size(); ++i) column[header[i]] = i;
    for (const char *name: {"datetime", "date", "type", "asset_class", "name", "symbol", "shares", "price",
                            "amount", "fee", "tax", "description", "transaction_id"}) {
        if (!column.count(name)) {
            st.failed = records.size() - 1;
            return st;
        }
    }
    auto field = [&column](const std::vector<std::string> &f, const char *name) {
        const size_t at = column.at(name);
        return at < f.size() ? f[at] : std::string();
    };
    // Oldest first, whatever the export's order: the booking needs the buys
    // before a sale, a private-market buy its pre-payments before it.
    std::vector<std::vector<std::string>> sorted;
    for (size_t i = 1; i < records.size(); ++i) {
        const std::string record = withoutBom(records[i]);
        if (record.find_first_not_of(" \t,") == std::string::npos) continue;
        sorted.push_back(splitCsvLine(record, ','));
    }
    std::stable_sort(sorted.begin(), sorted.end(), [&field](const auto &a, const auto &b) {
        return std::make_tuple(field(a, "date"), field(a, "datetime")) <
               std::make_tuple(field(b, "date"), field(b, "datetime"));
    });
    // A private-market order's fee waits for the position leg it paid for.
    std::map<std::string, double> orderFees;
    for (const auto &f: sorted) {
        auto col = [&](const char *name) { return field(f, name); };
        double amount = 0, fee = 0, tax = 0, shares = 0, price = 0;
        const std::string day = col("date");
        const std::string at = col("datetime");
        if (!exportNumber(col("amount"), amount) || !exportNumber(col("fee"), fee) ||
            !exportNumber(col("tax"), tax) || !exportNumber(col("shares"), shares) ||
            !exportNumber(col("price"), price) || day.size() != 10) {
            ++st.failed;
            continue;
        }
        Row base;
        try {
            base.date = TimestampConverter::stringToTm(day + " " + (at.size() >= 19 ? at.substr(11, 8) : "00:00:00"));
        } catch (const std::exception &) {   // "04.02.2025" after a spreadsheet re-save
            ++st.failed;
            continue;
        }
        base.description = col("description");
        base.id = col("transaction_id");
        auto push = [&](const std::string &type, double value, const std::string &description) {
            Row r = base;
            r.type = type;
            r.amount = value;
            r.description = description;
            st.rows.push_back(r);
            return &st.rows.back();
        };
        auto pushTax = [&]() {
            if (std::fabs(tax) > 0.0005) push("Steuern", tax, "Tax: " + base.description);
        };
        const std::string type = col("type");
        const std::string isin = col("symbol");
        if (type == "INTEREST_PAYMENT") {
            push("Zinsen (brutto)", amount, base.description);
            pushTax();
        } else if (type == "DIVIDEND") {
            push("Ertrag (brutto)", amount + fee, base.description);
            pushTax();
        } else if (type == "EARNINGS") {
            // A fund's deemed distribution: only its tax moves cash.
            if (std::fabs(amount) > 0.0005) push("Ertrag (brutto)", amount, base.description);
            if (std::fabs(tax) > 0.0005) push("Ertrag", tax, base.description);
        } else if (type == "CARD_TRANSACTION") {
            // The shop stands in the name; the description says the same for every payment.
            const std::string shop = col("name");
            Row *paid = push("Kartentransaktion", amount + fee + tax, shop.empty() ? base.description : shop);
            if (!shop.empty() && shop != base.description) paid->genericText = base.description;
        } else if (type == "BONUS") {
            push("Bonus", amount + fee + tax, base.description);
        } else if (type == "PRIVATE_MARKET_BUY") {
            orderFees[isin] += -fee;
            Row *order = push("Handel", amount + fee, base.description);
            order->orderedIsin = isin;
            order->fee = std::max(0.0, -fee);
        } else if ((type == "BUY" || type == "SELL") && !isin.empty() && shares != 0) {
            Trade trade;
            trade.buy = type == "BUY";
            trade.isin = isin;
            trade.name = col("name");
            trade.assetClass = col("asset_class");
            trade.quantity = std::fabs(shares);
            const bool positionOnly = col("amount").empty();
            Row *r = push("Handel", positionOnly ? 0.0 : amount + fee, base.description);
            r->hasTrade = true;
            r->trade = trade;
            if (positionOnly) {
                // A private-market buy: paid by the earlier pre-payments.
                r->cashLeg = false;
                r->value = trade.quantity * price + orderFees[isin];
                r->fee = orderFees[isin];
                orderFees.erase(isin);
            } else {
                r->value = std::fabs(amount + fee);
                r->fee = std::fabs(fee);
            }
            pushTax();
        } else {
            if (shares != 0 && !isin.empty()) {
                // Shares moved by a kind this reader does not know: report it, the position would be short unseen.
                FileLog::w("TradeRepublic", "Export row of type " + type + " moves shares of " + isin + "; not booked");
                ++st.failed;
                if (std::fabs(amount + fee + tax) < 0.0005) continue;
            }
            push("Überweisung", amount + fee + tax, base.description);
        }
    }
    return st;
}

std::vector<std::string> accountsOf(const std::vector<std::string> &lines) {
    std::string text;
    for (const auto &l: lines) text += l + "\n";
    text = " " + collapse(TextUtil::plainSpaces(text)) + " ";
    std::vector<std::string> out;
    const auto add = [&out](const std::string &iban) {
        if (std::find(out.begin(), out.end(), iban) == out.end()) out.push_back(iban);
    };
    static const std::regex head(" IBAN ([A-Z]{2}[0-9]{2}[0-9A-Z]{11,30}) ");
    std::smatch m;
    const std::string front = text.substr(0, text.find("UMSATZÜBERSICHT"));
    if (std::regex_search(front, m, head)) add(m[1]);
    static const std::regex deposit(" Einzahlung akzeptiert: [0-9A-Z]+ auf ([A-Z]{2}[0-9]{2}[0-9A-Z]{11,30}) ");
    for (std::sregex_iterator it(text.begin(), text.end(), deposit), stop; it != stop; ++it) add((*it)[1]);
    return out;
}

Statement parseStatement(const std::vector<std::string> &lines) {
    std::string text;
    for (const auto &l: lines) {
        text += l;
        text += '\n';
    }
    text = TextUtil::plainSpaces(text);
    Statement st;

    // The opening balance: the first amount of the cash account's overview row.
    const size_t overview = text.find("Cashkonto");
    if (overview != std::string::npos) {
        std::smatch m;
        const std::string tail = text.substr(overview, 200);
        if (std::regex_search(tail, m, kAmount)) st.opening = TextUtil::parseGermanDecimal(m[1]);
    }

    size_t begin = text.find("UMSATZÜBERSICHT");
    if (begin == std::string::npos) return st;
    begin += std::string("UMSATZÜBERSICHT").size();
    const size_t end = text.find("BARMITTELÜBERSICHT", begin);
    std::string table = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    // Page furniture between the rows: the letterhead-to-page-number block
    // (glued to the last row of a page) and the repeated column header.
    table = collapse(table);
    table = std::regex_replace(table, std::regex("TRADE REPUBLIC BANK GMBH.*?Seite [0-9]+ von [0-9]+"), " ");
    table = std::regex_replace(table, std::regex("DATUM TYP BESCHREIBUNG ZAHLUNGSEINGANG ZAHLUNGSAUSGANG SALDO"), " ");
    table = " " + collapse(table) + " ";

    std::string monthAlt;
    for (const auto &[name, index]: months()) {
        (void) index;
        if (!monthAlt.empty()) monthAlt += '|';
        monthAlt += std::regex_replace(name, std::regex("\\."), "\\.");
    }
    const std::regex rowStart(" ([0-9]{1,2}) (" + monthAlt + ") ([0-9]{4}) ");
    std::vector<std::smatch> starts;
    for (std::sregex_iterator it(table.begin(), table.end(), rowStart), stop; it != stop; ++it) starts.push_back(*it);

    double previous = st.opening;
    for (size_t i = 0; i < starts.size(); ++i) {
        const auto &m = starts[i];
        const size_t bodyBegin = static_cast<size_t>(m.position(0) + m.length(0));
        const size_t bodyEnd = i + 1 < starts.size() ? static_cast<size_t>(starts[i + 1].position(0)) : table.size();
        const std::string body = table.substr(bodyBegin, bodyEnd - bodyBegin);

        std::vector<std::smatch> amounts;
        for (std::sregex_iterator it(body.begin(), body.end(), kAmount), stop; it != stop; ++it) amounts.push_back(*it);
        if (amounts.size() < 2) {
            ++st.failed;
            continue;
        }
        const double moved = TextUtil::parseGermanDecimal(amounts[amounts.size() - 2][1]);
        const double balance = TextUtil::parseGermanDecimal(amounts.back()[1]);
        const double diff = balance - previous;
        previous = balance;
        if (std::fabs(std::fabs(diff) - moved) > 0.005) {
            ++st.failed;
            continue;
        }

        Row row;
        row.date.tm_mday = std::stoi(m[1]);
        row.date.tm_mon = months().at(m[2]);
        row.date.tm_year = std::stoi(m[3]) - 1900;
        // No time in the statement: the row stays at midnight, the "no time held" mark.
        row.amount = diff >= 0 ? moved : -moved;
        row.balance = balance;
        const std::string rest = collapse(std::regex_replace(body, kAmount, " "));
        const size_t space = rest.find(' ');
        row.type = rest.substr(0, space);
        row.description = space == std::string::npos ? "" : rest.substr(space + 1);
        st.rows.push_back(std::move(row));
    }
    return st;
}

bool parseTrade(const std::string &description, Trade &out) {
    static const std::regex trade(
            "^(Buy trade|Savings plan execution|Sell trade|Kauf|Sparplanausführung|Verkauf) "
            "([A-Z]{2}[A-Z0-9]{9}[0-9]) (.*?),? (quantity|Menge|Stück): ?([0-9.,]+)");
    std::smatch m;
    if (!std::regex_search(description, m, trade)) return false;
    const std::string kind = m[1];
    out.buy = !(kind == "Sell trade" || kind == "Verkauf");
    out.isin = m[2];
    out.name = m[3];
    std::string q = m[5];
    // Both separators: the one that comes last is the decimal point
    // ("1.234,5" German, "1,234.5" English). Only one: the label's language
    // decides - its grouping mark ("Menge: 1.000", "quantity: 1,000") groups
    // when every group after it has exactly 3 digits; otherwise it is the
    // decimal point ("Menge: 0.5", "quantity: 8.181966").
    const bool german = m[4] != "quantity";
    const char group = german ? '.' : ',';
    const size_t comma = q.rfind(','), dot = q.rfind('.');
    char decimal = 0;
    char other = 0;   // the decimal mark of the other reading, when it fits too
    if (comma != std::string::npos && dot != std::string::npos) {
        decimal = comma > dot ? ',' : '.';
    } else if (comma != std::string::npos || dot != std::string::npos) {
        const char only = comma != std::string::npos ? ',' : '.';
        bool groups = only == group && q[0] != '0';   // no group starts with 0: "0.125"
        for (size_t at = q.find(only); groups && at != std::string::npos; at = q.find(only, at + 1)) {
            const size_t next = q.find(only, at + 1);
            const size_t end = next == std::string::npos ? q.size() : next;
            groups = at > 0 && end - at - 1 == 3;
        }
        decimal = groups ? 0 : only;
        const size_t at = q.find(only);
        if (at > 0 && q[0] != '0' && q.find(only, at + 1) == std::string::npos && q.size() - at - 1 == 3)
            other = groups ? only : 0;
        else
            other = decimal;
    } else {
        other = decimal;
    }
    auto read = [&q](char mark) {
        std::string plain;
        for (char c: q) {
            if (c == mark) plain += '.';
            else if (c != ',' && c != '.') plain += c;
        }
        // The whole text or nothing: "1.234.5" must not read as 1.234.
        size_t used = 0;
        const double v = std::stod(plain, &used);
        if (used != plain.size()) throw std::invalid_argument("not a number: " + plain);
        return v;
    };
    try {
        out.quantity = read(decimal);
        out.altQuantity = other != decimal ? read(other) : 0;
    } catch (...) {
        return false;
    }
    return out.quantity > 0;
}

bool preferAlternate(const Trade &t, double value, double referenceUnit) {
    if (t.altQuantity <= 0 || t.quantity <= 0 || value <= 0 || referenceUnit <= 0) return false;
    const double off = std::fabs(std::log10(value / t.quantity / referenceUnit));
    const double altOff = std::fabs(std::log10(value / t.altQuantity / referenceUnit));
    return off >= 2 && altOff < 1;
}

bool mentionsIsin(const std::string &description) {
    static const std::regex isin("(^| )[A-Z]{2}[A-Z0-9]{9}[0-9]( |,|$)");
    return std::regex_search(description, isin);
}

std::string cryptoSymbolOf(const std::string &isin) {
    static const std::regex crypto("^XF000([A-Z]{2,6})[0-9]{4}$");
    std::smatch m;
    return std::regex_match(isin, m, crypto) ? std::string(m[1]) : std::string();
}

} // namespace TrStatement
