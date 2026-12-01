#include "TradeRepublic.h"

#include <cmath>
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

//! "1.234,56" -> 1234.56
double euro(const std::string &s) {
    std::string n;
    for (char c: s) {
        if (c == '.') continue;
        n += c == ',' ? '.' : c;
    }
    return std::stod(n);
}

//! PDF text extractors write no-break spaces (after "€", inside numbers):
//! plain spaces for the parser.
std::string plainSpaces(std::string s) {
    for (const char *space: {"\xC2\xA0", "\xE2\x80\xAF", "\xE2\x80\x89"}) {
        const std::string sp(space);
        for (size_t at = s.find(sp); at != std::string::npos; at = s.find(sp, at + 1)) s.replace(at, sp.size(), " ");
    }
    return s;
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

Statement parseStatement(const std::vector<std::string> &lines) {
    std::string text;
    for (const auto &l: lines) {
        text += l;
        text += '\n';
    }
    text = plainSpaces(text);
    Statement st;

    // The opening balance: the first amount of the cash account's overview row.
    const size_t overview = text.find("Cashkonto");
    if (overview != std::string::npos) {
        std::smatch m;
        const std::string tail = text.substr(overview, 200);
        if (std::regex_search(tail, m, kAmount)) st.opening = euro(m[1]);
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
        const double moved = euro(amounts[amounts.size() - 2][1]);
        const double balance = euro(amounts.back()[1]);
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
        row.date.tm_hour = 12;   // no time in the statement; mid-day keeps the date in any zone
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
    // The separator that comes last is the decimal point ("1.234,5" German,
    // "1,234.5" English); the other one only groups thousands.
    const size_t comma = q.rfind(','), dot = q.rfind('.');
    if (comma != std::string::npos && (dot == std::string::npos || comma > dot)) {
        q.erase(std::remove(q.begin(), q.end(), '.'), q.end());
        q[q.find(',')] = '.';
    } else if (comma != std::string::npos) {
        q.erase(std::remove(q.begin(), q.end(), ','), q.end());
    }
    try {
        out.quantity = std::stod(q);
    } catch (...) {
        return false;
    }
    return out.quantity > 0;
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
