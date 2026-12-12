#include "LookThrough.h"

#include <algorithm>
#include <regex>
#include <set>

#include "BalanceSheet.h"
#include "Transaction/BaseTransaction.h"

namespace {

bool isIsin(const std::string &c) {
    static const std::regex isin("^[A-Z]{2}[A-Z0-9]{9}[0-9]$");
    return std::regex_match(c, isin);
}

bool isFundIsin(const std::string &c) {
    return isIsin(c) && (c.rfind("IE", 0) == 0 || c.rfind("LU", 0) == 0);
}

std::string num(double v) { return SheetSerde::formatDecimalSigned(v); }

//! [w] scaled down to 100 % when above, the rest as OTHER when below.
LookThrough::Weights normalized(const LookThrough::Weights &w) {
    double sum = 0;
    for (const auto &[k, v]: w)
        if (v > 0) sum += v;
    LookThrough::Weights out;
    if (sum <= 0) return out;
    const double scale = sum > 100.0 ? 100.0 / sum : 1.0;
    for (const auto &[k, v]: w)
        if (v > 0) out[k] += v * scale;
    if (sum < 100.0 - 1e-6) out["OTHER"] += 100.0 - sum;
    return out;
}

//! The REGION weights of a COUNTRY split.
LookThrough::Weights regions(const LookThrough::Weights &countries) {
    LookThrough::Weights out;
    for (const auto &[country, w]: countries)
        out[country == "OTHER" ? "OTHER" : LookThrough::regionOf(country)] += w;
    return out;
}

//! [isin]'s weights in [dim] from [c]; REGION derived from COUNTRY. Empty = none.
LookThrough::Weights weightsIn(const LookThrough::Compositions &c, const std::string &isin, const std::string &dim) {
    const auto fund = c.find(isin);
    if (fund == c.end()) return {};
    const auto own = fund->second.find(dim);
    if (own != fund->second.end() && !own->second.empty()) return own->second;
    if (dim == "REGION") {
        const auto countries = fund->second.find("COUNTRY");
        if (countries != fund->second.end() && !countries->second.empty()) return regions(countries->second);
    }
    return {};
}

} // namespace

namespace LookThrough {

std::string regionOf(const std::string &country) {
    static const std::set<std::string> northAmerica = {"US", "CA"};
    static const std::set<std::string> europe = {
            "AT", "BE", "BG", "CH", "CY", "CZ", "DE", "DK", "EE", "ES", "FI", "FR", "GB", "GR", "HR", "HU", "IE",
            "IS", "IT", "LI", "LT", "LU", "LV", "MC", "MT", "NL", "NO", "PL", "PT", "RO", "SE", "SI", "SK", "JE",
            "GG", "IM", "FO", "GI"};
    static const std::set<std::string> asiaPacific = {
            "AU", "NZ", "HK", "SG", "CN", "TW", "KR", "IN", "ID", "TH", "MY", "PH", "VN", "PK", "BD", "LK", "MO",
            "KZ"};
    static const std::set<std::string> latinAmerica = {"BR", "MX", "CL", "CO", "PE", "AR", "UY", "PA", "BM",
                                                       "KY", "VG", "PR", "CW", "BS"};
    static const std::set<std::string> middleEastAfrica = {"ZA", "SA", "AE", "QA", "KW", "IL", "EG", "TR",
                                                           "MA", "NG", "KE", "BH", "OM", "JO", "GH", "MU"};
    if (northAmerica.count(country)) return "NORTH_AMERICA";
    if (country == "JP") return "JAPAN";
    if (europe.count(country)) return "EUROPE";
    if (asiaPacific.count(country)) return "ASIA_PACIFIC";
    if (latinAmerica.count(country)) return "LATIN_AMERICA";
    if (middleEastAfrica.count(country)) return "MIDDLE_EAST_AFRICA";
    return "OTHER";
}

Compositions parseFetched(const std::string &lines) {
    Compositions out;
    size_t start = 0;
    while (start < lines.size()) {
        const size_t end = std::min(lines.find('|', start), lines.size());
        // Plain fields: the caller strips ';' and '|' from names.
        std::vector<std::string> f;
        const std::string line = lines.substr(start, end - start);
        for (size_t a = 0;;) {
            const size_t b = line.find(';', a);
            f.push_back(line.substr(a, b == std::string::npos ? std::string::npos : b - a));
            if (b == std::string::npos) break;
            a = b + 1;
        }
        start = end + 1;
        double w = 0;
        if (f.size() != 5 || f[0] != "FC" || f[3].empty() || !SheetSerde::parseDecimal(f[4], w) || !(w > 0))
            continue;
        out[f[1]][f[2]][f[3]] += w;
    }
    return out;
}

std::vector<std::string> compute(const std::string &dimension, const std::map<std::string, double> &values,
                                 const Compositions &fetched, const Compositions &manual,
                                 const std::set<std::string> &unpriced) {
    std::map<std::string, double> slices;
    std::vector<std::string> sources;
    std::vector<std::string> scaled;
    double total = 0;
    for (const auto &[currency, value]: values) {
        if (!(value > 0)) continue;
        total += value;
        if (!isIsin(currency)) {
            slices[BaseTransaction::isFiatCurrency(currency) ? "CASH" : "CRYPTO"] += value;
            continue;
        }
        Weights w = weightsIn(manual, currency, dimension);
        std::string source = "MANUAL";
        if (w.empty()) {
            w = weightsIn(fetched, currency, dimension);
            source = "FETCHED";
        }
        if (w.empty() && !isFundIsin(currency) && !fetched.count(currency) && !manual.count(currency)) {
            // A single stock: itself, in its ISIN's country.
            const std::string country = currency.substr(0, 2);
            if (dimension == "COUNTRY") w[country] = 100;
            else if (dimension == "REGION") w[regionOf(country)] = 100;
            else if (dimension == "HOLDING") w[currency] = 100;
            source = "DIRECT";
        }
        sources.push_back("LF;" + currency + ";" + num(value) + ";" + (w.empty() ? "NONE" : source));
        if (w.empty()) {
            slices["UNKNOWN"] += value;
            continue;
        }
        double sum = 0;
        for (const auto &[key, pct]: w)
            if (pct > 0) sum += pct;
        if (sum > 100.5) scaled.push_back("LS;" + currency + ";" + num(sum));
        for (const auto &[key, pct]: normalized(w)) slices[key] += value * pct / 100.0;
    }

    std::vector<std::pair<std::string, double>> ordered(slices.begin(), slices.end());
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
    std::vector<std::string> out;
    for (const auto &[key, eur]: ordered)
        out.push_back("LT;" + key + ";" + num(eur) + ";" + num(total > 0 ? eur / total * 100.0 : 0.0));
    out.insert(out.end(), sources.begin(), sources.end());
    out.insert(out.end(), scaled.begin(), scaled.end());
    for (const auto &currency: unpriced) out.push_back("LU;" + currency);
    out.push_back("LTOT;" + num(total));
    return out;
}

} // namespace LookThrough
