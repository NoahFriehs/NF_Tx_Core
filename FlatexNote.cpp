#include "FlatexNote.h"
#include "Util/Text.h"

#include <cmath>
#include <regex>

namespace {

const char *kAmount = R"((-?[0-9][0-9.]*,[0-9]+)\s*([A-Z]{3}))";

//! The first "<label> <amount> <currency>" in [text]; the label repeats in
//! the issue-surcharge block further down, the first is the trade's.
bool amountOf(const std::string &text, const std::string &label, double &value, std::string &currency) {
    std::smatch m;
    if (!std::regex_search(text, m, std::regex(label + R"(:\s*)" + kAmount))) return false;
    value = TextUtil::parseGermanDecimal(m[1]);
    currency = m[2];
    return true;
}

} // namespace

namespace FlatexNote {

bool looksLikeNote(const std::vector<std::string> &lines) {
    bool bank = false, note = false;
    for (const auto &l: lines) {
        bank = bank || l.find("flatexDEGIRO Bank") != std::string::npos;
        note = note || l.find("Wertpapierabrechnung") != std::string::npos;
    }
    if (!bank || !note) return false;
    // A bank file can mention both words: a note has its position line.
    std::string text;
    for (const auto &l: lines) text += TextUtil::plainSpaces(l) + "\n";
    static const std::regex position(R"(Nr\.\s*\S+\s+(Kauf|Verkauf)\s)");
    return std::regex_search(text, position);
}

std::string accountOf(const std::vector<std::string> &lines) {
    std::string text;
    for (const auto &l: lines) text += TextUtil::plainSpaces(l) + "\n";
    static const std::regex account(R"(Ihr\s+Konto\s+Nr\.:\s*([0-9]{11})(?![0-9]))");
    std::smatch m;
    return std::regex_search(text, m, account) ? m[1].str() : std::string{};
}

std::optional<Note> parse(const std::vector<std::string> &lines, std::string *error) {
    auto fail = [error](const std::string &why) -> std::optional<Note> {
        if (error) *error = why;
        return std::nullopt;
    };
    std::string text;
    for (const auto &l: lines) text += TextUtil::plainSpaces(l) + "\n";

    Note n;
    std::smatch m;
    // "Nr. 351573328/1 Kauf AMUNDI PRIME ALL COUNTRY (IE0003XJA0J9/ETF151)": kind, name, ISIN / WKN.
    if (!std::regex_search(text, m, std::regex(
            R"(Nr\.\s*\S+\s+(Kauf|Verkauf)\s+(.+?)\s*\(([A-Z]{2}[A-Z0-9]{9}[0-9])(/[^)]*)?\))")))
        return fail("no position line (Nr. ... Kauf/Verkauf NAME (ISIN/WKN))");
    n.buy = m[1] == "Kauf";
    n.name = m[2];
    n.isin = m[3];

    if (!std::regex_search(text, m, std::regex(R"(Auftragsnummer\s+(\S+))"))) return fail("no order number");
    n.order = m[1];
    // The fields are read by their first label, so a second order in the
    // same file would be dropped without a trace: refuse the file instead.
    const std::regex position(R"(Nr\.\s*(\S+)\s+(Kauf|Verkauf)\s)");
    const std::regex orderNo(R"(Auftragsnummer\s+(\S+))");
    for (const auto *re: {&position, &orderNo}) {
        std::string first;
        for (std::sregex_iterator it(text.begin(), text.end(), *re), end; it != end; ++it) {
            if (first.empty()) first = (*it)[1];
            else if ((*it)[1] != first) return fail("more than one order in the file");
        }
    }

    if (!std::regex_search(text, m, std::regex(R"(Handelstag\s+(\d{2})\.(\d{2})\.(\d{4}))")))
        return fail("no trade day");
    n.date.tm_mday = std::stoi(m[1]);
    n.date.tm_mon = std::stoi(m[2]) - 1;
    n.date.tm_year = std::stoi(m[3]) - 1900;
    // Without an execution time the row stays at midnight, the "no time held" mark.
    if (std::regex_search(text, m, std::regex(R"(Ausf\S*hrungszeit\s+(\d{1,2}):(\d{2}))"))) {
        n.date.tm_hour = std::stoi(m[1]);
        n.date.tm_min = std::stoi(m[2]);
    }

    if (!std::regex_search(text, m, std::regex(R"(Ausgef\S*hrt:\s*([0-9][0-9.]*(,[0-9]+)?)\s*St\.)")))
        return fail("no executed quantity");
    n.quantity = TextUtil::parseGermanDecimal(m[1]);

    std::string currency;
    if (!amountOf(text, "Kurs", n.price, currency)) return fail("no price");
    if (currency != "EUR") return fail("price in " + currency);
    if (!amountOf(text, "Kurswert", n.value, currency)) return fail("no market value");
    if (currency != "EUR") return fail("market value in " + currency);
    if (!amountOf(text, "Endbetrag", n.total, currency)) return fail("no total");
    if (currency != "EUR") return fail("total in " + currency);
    for (const char *fee: {"Provision", "Eigene Spesen", "Fremde Spesen"}) {
        double v = 0;
        if (amountOf(text, fee, v, currency)) n.fees += std::fabs(v);
    }
    double tax = 0;
    if (amountOf(text, R"(Einbeh\.\s*KESt)", tax, currency)) n.tax = std::fabs(tax);

    if (n.quantity <= 0 || n.value <= 0) return fail("no quantity or value");
    if (std::fabs(n.quantity * n.price - n.value) > 0.01 + n.value * 1e-6)
        return fail("quantity x price does not match the market value");
    // A buy pays value + fees; a sale returns value - fees - the KESt.
    const double expected = n.buy ? -(n.value + n.fees + n.tax) : n.value - n.fees - n.tax;
    if ((n.buy ? n.total >= 0 : n.total <= 0) || std::fabs(n.total - expected) > 0.01)
        return fail("the fees and tax do not explain the total");
    return n;
}

} // namespace FlatexNote
