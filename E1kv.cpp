#include "E1kv.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

#include "SheetSerde.h"
#include "Util/Text.h"

namespace E1kv {

namespace {

double num(const std::string &s) {
    double v = 0;
    return SheetSerde::parseDecimal(s, v) ? v : 0.0;
}

std::string cents(double v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", std::round(v * 100.0) / 100.0);
    return buf;
}

struct Figures {
    double gains = 0, losses = 0, dividends = 0, fund = 0, interest = 0, deemed = 0, withheld = 0;
    double derivGains = 0, derivLosses = 0, netDividends = 0;
    //! What a loss may offset (§ 27 Abs 8 EStG), before the losses.
    double income() const { return gains + dividends + fund + deemed; }
    bool any = false;
};

struct YearData {
    double cryptoGains = 0, cryptoLosses = 0, cryptoIncome = 0, specGains = 0, specLosses = 0;
    //! The part of the crypto figures the KESt was withheld on.
    double heldGains = 0, heldLosses = 0, heldIncome = 0, cryptoWithheld = 0;
    int taxUnknown = 0;
    bool cryptoHeld = false;
    int rewards = 0;
    bool crypto = false;
    //! Sales in no figure, a price, a fund's income or a cost missing: the
    //! year's income is not known in full.
    bool incomplete = false;
    Figures foreign, domestic;
    std::vector<std::pair<std::string, std::string>> warnings;
};

} // namespace

std::vector<std::string> compute(const std::vector<std::string> &taxLines, const std::map<int, double> &foreignWht) {
    std::map<int, YearData> years;
    // A field that is no whole number (a coin name with a ';' shifts the
    // fields) leaves its line out instead of failing the whole report.
    auto whole = [](const std::string &s, int &out) {
        char *end = nullptr;
        const long v = std::strtol(s.c_str(), &end, 10);
        if (s.empty() || *end != '\0') return false;
        out = static_cast<int>(v);
        return true;
    };
    for (const auto &line: taxLines) {
        const std::vector<std::string> f = TextUtil::splitRaw(line, ';');
        int year = 0;
        if (f[0] == "TY" && f.size() >= 9) {
            int rewards = 0;
            if (!whole(f[1], year) || !whole(f[8], rewards)) continue;
            YearData &y = years[year];
            y.crypto = true;
            y.cryptoGains = num(f[2]);
            y.cryptoLosses = num(f[3]);
            y.rewards = rewards;
            if (f.size() >= 11) {
                y.specGains = num(f[9]);
                y.specLosses = num(f[10]);
            }
            if (f.size() >= 12) y.cryptoIncome = num(f[11]);
        } else if (f[0] == "TX" && f.size() >= 7) {
            int unknown = 0;
            if (!whole(f[1], year) || !whole(f[6], unknown)) continue;
            YearData &y = years[year];
            y.cryptoHeld = true;
            y.heldGains = num(f[2]);
            y.heldLosses = num(f[3]);
            y.heldIncome = num(f[4]);
            y.cryptoWithheld = num(f[5]);
            y.taxUnknown = unknown;
        } else if (f[0] == "TK" && f.size() >= 10) {
            if (!whole(f[1], year)) continue;
            Figures &s = f[2] == "D" ? years[year].domestic : years[year].foreign;
            s.any = true;
            s.gains = num(f[3]);
            s.losses = num(f[4]);
            s.dividends = num(f[5]);
            s.fund = num(f[6]);
            s.interest = num(f[7]);
            s.deemed = num(f[8]);
            s.withheld = num(f[9]);
            if (f.size() >= 13) {
                s.derivGains = num(f[10]);
                s.derivLosses = num(f[11]);
                s.netDividends = num(f[12]);
            }
        } else if (f[0] == "TW" && f.size() >= 4 && f[1] == "UNPAIREDIN") {
            // Valued on arrival, not at cost: named by the overview's own check.
            if (whole(f[2], year)) years[year].incomplete = true;
        } else if (f[0] == "TW" && f.size() >= 4 &&
                   (f[1] == "INCOMPLETE" || f[1] == "DEEMED" || f[1] == "NETSALE" || f[1] == "OPT2022" ||
                    f[1] == "OPT2022ON" || f[1] == "OLDREWARD" || f[1] == "LEFTOUT" || f[1] == "UNCOVEREDIN")) {
            if (!whole(f[2], year)) continue;
            years[year].warnings.emplace_back(f[1] == "UNCOVEREDIN" ? "UNCOVERED" : f[1], f[3]);
            if (f[1] == "LEFTOUT" || f[1] == "INCOMPLETE" || f[1] == "DEEMED" || f[1] == "NETSALE") years[year].incomplete = true;
        }
    }

    std::vector<std::string> out;
    for (const auto &[year, y]: years) {
        const std::string y4 = std::to_string(year);
        auto kz = [&](int code, double amount, const std::string &ref) {
            if (std::fabs(amount) < 0.005) return;
            out.push_back("KZ;" + y4 + ";" + std::to_string(code) + ";" + cents(amount) + ";" + ref);
        };
        auto kn = [&](const std::string &code, const std::string &arg) {
            out.push_back("KN;" + y4 + ";" + code + ";" + arg);
        };
        if (year < kFirstFormYear) {
            kn("NOFORM", std::to_string(kFirstFormYear));
            continue;
        }
        if (year > kLastFormYear) kn("FORM", std::to_string(kLastFormYear));

        // 1.3.5 crypto: "mit KESt-Abzug" (171 / 173 / 175) and without it.
        const double ownGains = y.cryptoGains - y.heldGains;
        const double ownLosses = y.cryptoLosses - y.heldLosses;
        const double ownIncome = y.cryptoIncome - y.heldIncome;
        if (year >= kFirstCryptoFormYear) {
            kz(171, y.heldIncome, "INCOME:" + y4);
            kz(172, ownIncome, "INCOME:" + y4);
            kz(173, y.heldGains, "SELL:" + y4);
            kz(174, ownGains, "SELL:" + y4);
            kz(175, y.heldLosses, "SELL:" + y4);
            kz(176, ownLosses, "SELL:" + y4);
            if (y.rewards > 0) kn("CRYPTO_INCOME", std::to_string(y.rewards));
        }

        // E1 point 20.2: the old regime's speculation income, netted within
        // the year only (§ 31 Abs. 4: a net loss offsets nothing else).
        const double spec = y.specGains - y.specLosses;
        if (y.specGains > 0.005 || y.specLosses > 0.005) {
            kz(801, std::max(0.0, spec), "SELL:" + y4);
            kn("SPEC", "-");
            if (spec < -0.005) kn("SPEC_LOSS", cents(-spec));
            else if (spec > 0.005 && spec <= kSpeculationFreigrenze) kn("SPEC_FREI", cents(spec));
        }

        // Self-declared securities income ("ohne KESt-Abzug").
        const Figures &fo = y.foreign;
        kz(994, fo.gains - fo.derivGains, "SSELL:" + y4);
        kz(892, fo.losses - fo.derivLosses, "SSELL:" + y4);
        kz(995, fo.derivGains, "SSELL:" + y4);
        kz(896, fo.derivLosses, "SSELL:" + y4);
        kz(863, fo.dividends, "DIV:" + y4);
        kz(898, fo.fund, "DIV:" + y4);
        kz(937, fo.deemed, "-");
        kz(861, fo.interest, "INT:" + y4);

        // Income the KESt was withheld on: final, declared only to offset losses.
        const Figures &d = y.domestic;
        kz(981, d.gains - d.derivGains, "SSELL:" + y4);
        kz(891, d.losses - d.derivLosses, "SSELL:" + y4);
        kz(982, d.derivGains, "SSELL:" + y4);
        kz(895, d.derivLosses, "SSELL:" + y4);
        kz(862, d.dividends, "DIV:" + y4);
        kz(897, d.fund, "DIV:" + y4);
        kz(936, d.deemed, "-");
        if (year >= kFirstOwnProofYear && (std::fabs(fo.deemed) >= 0.005 || std::fabs(d.deemed) >= 0.005)) kn("OWN_PROOF", "-");
        kz(860, d.interest, "INT:" + y4);
        // The entered foreign tax belongs to both columns by their dividends.
        // A statement's net dividend hides it in the KESt grossed up from it:
        // that part is credited in 984, not in 899.
        const auto wht = foreignWht.find(year);
        const double entered = wht != foreignWht.end() ? wht->second : 0.0;
        const double allDividends = fo.dividends + d.dividends;
        const double entryHeld = allDividends > 0 ? entered * d.dividends / allDividends : 0.0;
        const double inKest = d.dividends > 0 ? entryHeld * d.netDividends / d.dividends : 0.0;
        const double creditHeld = std::min(inKest, d.netDividends * kCreditableWhtRate);
        kz(984, creditHeld, "-");
        // A gross dividend does not say whether its tax column holds the foreign tax as well: the entry has no place then.
        if (entryHeld - inKest > 0.005) kn("WHT_GROSS", cents(entryHeld - inKest));
        kz(899, d.withheld + y.cryptoWithheld - creditHeld, "TAXPAID:" + y4);
        const double onInterest = std::min(d.withheld, d.interest * 0.25);
        if (d.any || y.cryptoHeld) kn("WITHHELD", onInterest > 0.005 ? cents(onInterest) : "-");
        if (y.taxUnknown > 0) kn("NOTAXROW", std::to_string(y.taxUnknown));

        // 1.6 creditable foreign tax on 27.5 % income, without KESt (998).
        // Losses beyond the other income use up dividends, whose foreign tax
        // is then no longer creditable (the form's note 22).
        const double foreignIncome = fo.dividends + fo.fund + fo.deemed;
        const double otherIncome = ownGains + ownIncome + fo.gains;
        const double lossesLeft = std::max(0.0, ownLosses + fo.losses - otherIncome);
        const double entryOwn = entered - entryHeld;
        if (entryOwn > 0.005) {
            const double cap = std::max(0.0, foreignIncome - lossesLeft) * kCreditableWhtRate;
            kz(998, std::min(entryOwn, cap), "-");
            if (entryOwn > cap + 0.005)
                kn(foreignIncome > 0.005 && lossesLeft > 0.005 ? "WHT_LOSS" : "WHT_CAPPED", cents(entryOwn));
        }
        if (entered <= 0 && (fo.dividends + fo.fund > 0.005 || d.netDividends > 0.005)) kn("FOREIGN_WHT", "-");

        const double declared = ownGains - ownLosses + ownIncome + fo.income() - fo.losses + fo.interest;
        const double held = y.heldGains - y.heldLosses + y.heldIncome + d.income() - d.losses + d.interest;
        // 2021's E1kv has no crypto point: crypto alone declares nothing there.
        // Nor does crypto the provider already withheld on.
        const bool allHeld = y.cryptoHeld && std::fabs(ownGains) + std::fabs(ownLosses) + std::fabs(ownIncome) < 0.005;
        const bool kvCrypto = y.crypto && !allHeld && year >= kFirstCryptoFormYear;
        // Not with an E1 speculation amount: that one must be declared.
        // A loss beyond the self-declared income brings back KESt withheld on the rest.
        const double spareLoss = std::max(0.0, ownLosses + fo.losses - otherIncome - foreignIncome);
        const bool refund = spareLoss > 0.005 && y.heldGains + y.heldIncome + d.income() > 0.005;
        if (refund) kn("LOSS_OFFSET", cents(spareLoss));
        // The 22 EUR hold for all capital income together (§ 39 Abs 1 EStG).
        if ((kvCrypto || fo.any) && !y.incomplete && !refund && declared + std::max(0.0, held) <= 22.0 && spec <= 0.005)
            kn("FREIGRENZE", cents(declared + std::max(0.0, held)));
        for (const auto &[code, arg]: y.warnings) kn(code, arg);
    }
    return out;
}

int securitySaleKennzahl(int year, bool withheld, bool derivative, double gain) {
    if (year < kFirstFormYear) return 0;
    if (derivative) return withheld ? (gain >= 0 ? 982 : 895) : (gain >= 0 ? 995 : 896);
    return withheld ? (gain >= 0 ? 981 : 891) : (gain >= 0 ? 994 : 892);
}

} // namespace E1kv
