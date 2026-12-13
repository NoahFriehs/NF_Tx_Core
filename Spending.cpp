// See Spending.h for the contract.

#include "Spending.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <set>

#include "BalanceSheet.h"
#include "FileLog.h"
#include "RowSource.h"

namespace {

struct CategoryToken {
    SpendCategory category;
    const char *token;
};

const CategoryToken kTokens[] = {
        {SpendCategory::Groceries, "GROCERIES"},
        {SpendCategory::Dining, "DINING"},
        {SpendCategory::Transport, "TRANSPORT"},
        {SpendCategory::Shopping, "SHOPPING"},
        {SpendCategory::Subscriptions, "SUBSCRIPTIONS"},
        {SpendCategory::Utilities, "UTILITIES"},
        {SpendCategory::Entertainment, "ENTERTAINMENT"},
        {SpendCategory::Travel, "TRAVEL"},
        {SpendCategory::Health, "HEALTH"},
        {SpendCategory::Cash, "CASH"},
        {SpendCategory::Other, "OTHER"},
};

//! Merchant keywords, matched against the merchant key. A keyword of up to
//! three characters must be a whole word ("bp" must not hit "bpost
//! shop"); longer ones match anywhere unless marked [wholeWord] (a word
//! that is also part of common names: "spar" in "Sparkasse", "uber" in
//! "Huber", "tier" in "Tierarzt"). First hit wins, so the specific
//! entries ("amazon prime") come before the general ones ("amazon").
struct Keyword {
    const char *word;
    SpendCategory category;
    bool wholeWord = false;
};

const Keyword kKeywords[] = {
        // subscriptions before shopping / entertainment
        {"amazon prime", SpendCategory::Subscriptions}, {"prime video", SpendCategory::Subscriptions},
        {"netflix", SpendCategory::Subscriptions}, {"spotify", SpendCategory::Subscriptions},
        {"disney", SpendCategory::Subscriptions}, {"apple.com", SpendCategory::Subscriptions},
        {"itunes", SpendCategory::Subscriptions}, {"youtube", SpendCategory::Subscriptions},
        {"google storage", SpendCategory::Subscriptions}, {"google one", SpendCategory::Subscriptions},
        {"dazn", SpendCategory::Subscriptions}, {"sky", SpendCategory::Subscriptions},
        {"hbo", SpendCategory::Subscriptions}, {"adobe", SpendCategory::Subscriptions},
        {"microsoft", SpendCategory::Subscriptions}, {"openai", SpendCategory::Subscriptions},
        {"chatgpt", SpendCategory::Subscriptions}, {"anthropic", SpendCategory::Subscriptions},
        {"claude.ai", SpendCategory::Subscriptions}, {"patreon", SpendCategory::Subscriptions},
        {"github", SpendCategory::Subscriptions}, {"streaming", SpendCategory::Subscriptions},
        // groceries
        {"supermarket", SpendCategory::Groceries}, {"grocer", SpendCategory::Groceries},
        {"billa", SpendCategory::Groceries}, {"spar", SpendCategory::Groceries, true},
        {"eurospar", SpendCategory::Groceries}, {"interspar", SpendCategory::Groceries},
        {"hofer", SpendCategory::Groceries}, {"lidl", SpendCategory::Groceries},
        {"aldi", SpendCategory::Groceries}, {"rewe", SpendCategory::Groceries},
        {"penny", SpendCategory::Groceries}, {"merkur", SpendCategory::Groceries},
        {"mpreis", SpendCategory::Groceries}, {"edeka", SpendCategory::Groceries},
        {"netto", SpendCategory::Groceries}, {"kaufland", SpendCategory::Groceries},
        {"unimarkt", SpendCategory::Groceries}, {"carrefour", SpendCategory::Groceries},
        {"tesco", SpendCategory::Groceries},
        // dining
        {"restaurant", SpendCategory::Dining}, {"ristorante", SpendCategory::Dining},
        {"cafe", SpendCategory::Dining}, {"café", SpendCategory::Dining},
        {"coffee", SpendCategory::Dining}, {"mcdonald", SpendCategory::Dining},
        {"burger", SpendCategory::Dining}, {"kfc", SpendCategory::Dining},
        {"subway", SpendCategory::Dining}, {"starbucks", SpendCategory::Dining},
        {"pizza", SpendCategory::Dining}, {"lieferando", SpendCategory::Dining},
        {"mjam", SpendCategory::Dining}, {"foodora", SpendCategory::Dining},
        {"wolt", SpendCategory::Dining}, {"uber eats", SpendCategory::Dining},
        {"bar", SpendCategory::Dining}, {"bistro", SpendCategory::Dining},
        {"kebab", SpendCategory::Dining}, {"cafeteria", SpendCategory::Dining},
        {"bakery", SpendCategory::Dining}, {"bäckerei", SpendCategory::Dining},
        // transport
        {"uber", SpendCategory::Transport, true}, {"bolt", SpendCategory::Transport, true},
        {"taxi", SpendCategory::Transport}, {"öbb", SpendCategory::Transport},
        {"oebb", SpendCategory::Transport}, {"wiener linien", SpendCategory::Transport},
        {"bahn", SpendCategory::Transport}, {"flixbus", SpendCategory::Transport},
        {"shell", SpendCategory::Transport}, {"omv", SpendCategory::Transport},
        {"bp", SpendCategory::Transport}, {"eni", SpendCategory::Transport},
        {"jet", SpendCategory::Transport}, {"avia", SpendCategory::Transport},
        {"tankstelle", SpendCategory::Transport}, {"parking", SpendCategory::Transport},
        {"parken", SpendCategory::Transport}, {"lime", SpendCategory::Transport, true},
        {"tier", SpendCategory::Transport, true},
        // utilities
        {"a1", SpendCategory::Utilities}, {"magenta", SpendCategory::Utilities},
        {"drei", SpendCategory::Utilities, true}, {"spusu", SpendCategory::Utilities},
        {"wien energie", SpendCategory::Utilities}, {"verbund", SpendCategory::Utilities},
        {"evn", SpendCategory::Utilities}, {"strom", SpendCategory::Utilities},
        {"vodafone", SpendCategory::Utilities}, {"telekom", SpendCategory::Utilities},
        // entertainment
        {"cinema", SpendCategory::Entertainment}, {"kino", SpendCategory::Entertainment},
        {"cineplexx", SpendCategory::Entertainment}, {"steam", SpendCategory::Entertainment},
        {"playstation", SpendCategory::Entertainment}, {"nintendo", SpendCategory::Entertainment},
        {"xbox", SpendCategory::Entertainment}, {"oeticket", SpendCategory::Entertainment},
        {"eventim", SpendCategory::Entertainment}, {"club", SpendCategory::Entertainment},
        // travel
        {"airbnb", SpendCategory::Travel}, {"booking.com", SpendCategory::Travel},
        {"hotel", SpendCategory::Travel}, {"ryanair", SpendCategory::Travel},
        {"austrian airlines", SpendCategory::Travel}, {"lufthansa", SpendCategory::Travel},
        {"wizz", SpendCategory::Travel}, {"easyjet", SpendCategory::Travel},
        {"expedia", SpendCategory::Travel},
        // health
        {"apotheke", SpendCategory::Health}, {"pharmacy", SpendCategory::Health},
        {"arzt", SpendCategory::Health}, {"doctor", SpendCategory::Health},
        {"fitness", SpendCategory::Health}, {"gym", SpendCategory::Health},
        {"mcfit", SpendCategory::Health},
        // cash
        {"atm", SpendCategory::Cash}, {"bankomat", SpendCategory::Cash},
        {"cash withdrawal", SpendCategory::Cash},
        // shopping last: the broad names
        {"amazon", SpendCategory::Shopping}, {"zalando", SpendCategory::Shopping},
        {"ikea", SpendCategory::Shopping}, {"mediamarkt", SpendCategory::Shopping},
        {"saturn", SpendCategory::Shopping}, {"h&m", SpendCategory::Shopping},
        {"zara", SpendCategory::Shopping}, {"primark", SpendCategory::Shopping},
        {"dm", SpendCategory::Shopping}, {"müller", SpendCategory::Shopping},
        {"bipa", SpendCategory::Shopping}, {"ebay", SpendCategory::Shopping},
        {"aliexpress", SpendCategory::Shopping}, {"temu", SpendCategory::Shopping},
        {"shein", SpendCategory::Shopping}, {"store", SpendCategory::Shopping},
        {"shop", SpendCategory::Shopping},
};

//! Export (Curve) categories that map onto the vocabulary.
struct ExportCategory {
    const char *name;   // lower-case
    SpendCategory category;
};

const ExportCategory kExportCategories[] = {
        {"groceries", SpendCategory::Groceries}, {"food", SpendCategory::Dining},
        {"eating out", SpendCategory::Dining}, {"cafe", SpendCategory::Dining},
        {"transport", SpendCategory::Transport}, {"shopping", SpendCategory::Shopping},
        {"bills", SpendCategory::Utilities}, {"entertainment", SpendCategory::Entertainment},
        {"leisure", SpendCategory::Entertainment}, {"travel", SpendCategory::Travel},
        {"health", SpendCategory::Health}, {"cash", SpendCategory::Cash},
};

bool isWordChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) >= 0x80;
}

bool containsKeyword(const std::string &key, const std::string &word, bool wholeWord) {
    if (word.size() > 3 && !wholeWord) return key.find(word) != std::string::npos;
    for (size_t pos = key.find(word); pos != std::string::npos; pos = key.find(word, pos + 1)) {
        const bool startOk = pos == 0 || !isWordChar(key[pos - 1]);
        const size_t end = pos + word.size();
        const bool endOk = end == key.size() || !isWordChar(key[end]);
        if (startOk && endOk) return true;
    }
    return false;
}

std::string lower(const std::string &s) {
    std::string out = s;
    for (auto &c: out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string money(double v) {
    return SheetSerde::formatDecimalSigned(std::round(v * 100.0) / 100.0);
}

std::string isoDate(long long day) {
    int y, m, d;
    Spending::civilFromEpochDay(day, y, m, d);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
    return buf;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

} // namespace

const char *spendCategoryToken(SpendCategory c) {
    for (const auto &t: kTokens) {
        if (t.category == c) return t.token;
    }
    return "OTHER";
}

bool spendCategoryFromToken(const std::string &token, SpendCategory &out) {
    for (const auto &t: kTokens) {
        if (token == t.token) {
            out = t.category;
            return true;
        }
    }
    return false;
}

const std::vector<SpendCategory> &allSpendCategories() {
    static const std::vector<SpendCategory> all = [] {
        std::vector<SpendCategory> v;
        for (const auto &t: kTokens) v.push_back(t.category);
        return v;
    }();
    return all;
}

namespace Spending {

namespace {

//! Lower-case text prefixes that are not part of the merchant: refunds,
//! Curve's "Crv*", and payment processors (Shopify "SP ", Square "SQ *").
const char *const kMerchantPrefixes[] = {"refund reversal: ", "refund: ", "crv*", "sp ", "sq *"};

//! [text] without its per-payment reference tokens (see merchantKey);
//! case kept, tokens re-joined by one space. Nothing left = [text].
std::string withoutReferences(const std::string &text) {
    std::string kept;
    std::string token;
    auto flush = [&]() {
        if (token.empty()) return;
        int digits = 0;
        bool letters = false;
        for (char c: token) {
            if (std::isdigit(static_cast<unsigned char>(c))) ++digits;
            else if (std::isalpha(static_cast<unsigned char>(c))) letters = true;
        }
        const bool reference = token[0] == '#' || digits >= 3 || (token.size() >= 6 && digits > 0 && letters);
        if (!reference) {
            if (!kept.empty()) kept += ' ';
            kept += token;
        }
        token.clear();
    };
    for (char c: text) {
        if (std::isspace(static_cast<unsigned char>(c)) || c == '*') {
            flush();
        } else {
            token += c;
        }
    }
    flush();
    return kept.empty() ? text : kept;
}

} // namespace

std::string displayMerchant(const std::string &merchant) {
    std::string s = merchant;
    const std::string low = lower(s);
    for (const char *prefix: kMerchantPrefixes) {
        const std::string p(prefix);
        if (low.compare(0, p.size(), p) == 0) {
            s = s.substr(p.size());
            break;
        }
    }
    return withoutReferences(s);
}

namespace {

//! Web suffixes a shop name carries in one spelling and not in another
//! ("yfood.eu" / "yfood labs gmbh").
const char *const kWebSuffixes[] = {".com", ".eu", ".de", ".at", ".ch", ".net", ".org", ".io",
                                    ".co.uk", ".uk", ".it", ".fr", ".nl", ".es", ".shop", ".app", ".ai"};

//! Trailing words that name the company form or the sales channel, not the
//! vendor: dropped from the end of a key while another word stays.
const char *const kTrailingWords[] = {
        // legal forms
        "gmbh", "mbh", "ges.m.b.h.", "ag", "kg", "og", "e.u.", "eu", "se", "ab", "as", "oy", "ltd", "ltd.",
        "limited", "inc", "inc.", "llc", "plc", "corp", "corp.", "co", "co.", "&", "+", "sa", "s.a.", "srl",
        "s.r.l.", "spa", "s.p.a.", "bv", "b.v.", "nv", "n.v.", "sarl", "sas",
        // sales-channel descriptors
        "labs", "online", "shop", "store"};

//! The key before the vendor normalization: lower case, one space between
//! words, the card prefixes and the per-payment references removed. The
//! keyword table matches against this form.
std::string baseKey(const std::string &merchant) {
    std::string out;
    bool space = false;
    for (char c: lower(merchant)) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    for (const char *prefix: kMerchantPrefixes) {
        const std::string p(prefix);
        if (out.compare(0, p.size(), p) == 0) out = out.substr(p.size());
    }
    // Card texts carry per-payment references ("PAYPAL *NETFLIX 1111111111",
    // "AMZN Mktp DE*A1B2C3D4", "BILLA #1234"): drop those tokens so one
    // merchant keeps one key. A reference = a '#' token, 3+ digits, or a
    // long letters-and-digits mix; short tokens like "a1" stay.
    return withoutReferences(out);
}

} // namespace

std::string merchantKey(const std::string &merchant) {
    const std::string base = baseKey(merchant);
    std::vector<std::string> words;
    std::string word;
    for (char c: base + ' ') {
        if (c != ' ') {
            word += c;
            continue;
        }
        if (word.empty()) continue;
        if (word.compare(0, 4, "www.") == 0 && word.size() > 4) word = word.substr(4);
        for (const char *suffix: kWebSuffixes) {
            const std::string sfx(suffix);
            if (word.size() >= sfx.size() + 3 && word.compare(word.size() - sfx.size(), sfx.size(), sfx) == 0) {
                word.resize(word.size() - sfx.size());
                break;
            }
        }
        words.push_back(word);
        word.clear();
    }
    auto trailing = [](const std::string &w) {
        for (const char *t: kTrailingWords) {
            if (w == t) return true;
        }
        return false;
    };
    while (words.size() > 1 && trailing(words.back())) words.pop_back();
    std::string key;
    for (const auto &w: words) key += (key.empty() ? "" : " ") + w;
    return key.empty() ? base : key;
}

std::vector<std::pair<std::string, SpendCategory>> keywords() {
    std::vector<std::pair<std::string, SpendCategory>> out;
    for (const auto &k: kKeywords) out.emplace_back(k.word, k.category);
    return out;
}

SpendCategory categorize(const std::string &merchant, const std::string &exportCategory) {
    const std::string exported = lower(exportCategory);
    for (const auto &e: kExportCategories) {
        if (exported == e.name) return e.category;
    }
    const std::string key = baseKey(merchant);
    for (const auto &k: kKeywords) {
        if (containsKeyword(key, k.word, k.wholeWord)) return k.category;
    }
    return SpendCategory::Other;
}

std::vector<SpendRow> rowsFrom(const std::vector<BaseTransaction> &cardTransactions) {
    std::vector<SpendRow> rows;
    int undated = 0;
    for (const auto &tx: cardTransactions) {
        if (tx.isExcludedFromTotals()) continue;
        const TransactionData d = tx.getTransactionData();
        if (d.transactionTypeString == "EUR -> EUR") continue;   // a card top-up
        // A row without a usable date (an empty timestamp parses as 1900)
        // would stretch the month history over a century of empty months.
        const int year = d.transactionDate.tm_year + 1900;
        if (year < kFirstSpendYear || year > kLastSpendYear) {
            ++undated;
            continue;
        }
        // Only a Curve row books the positive funding amount; every other
        // card source (CDC card, manual, mapped, Trade Republic) books its
        // signed cash, a payment negative. The row's source says which; a
        // row without one gets it from its marks.
        const std::string source = tx.getSource().empty()
                                   ? guessRowSource(d.transactionHash, d.notes, d.transactionTypeString, true)
                                   : tx.getSource();
        const bool curve = source == RowSourceTag::kCurve;
        // A Curve row's EUR is the funding amount (its "native" is the
        // foreign-spend amount, in the foreign currency).
        const auto value = static_cast<double>(curve ? d.amount : d.nativeAmount);
        if (!std::isfinite(value) || value == 0.0) continue;
        const double eur = curve ? value : -value;
        // A credit is a refund only when it says so; other credits (top-ups,
        // transfers, cashback) are not spending.
        if (eur < 0.0 && lower(d.description).rfind("refund", 0) != 0) continue;
        SpendRow row;
        row.merchant = d.description;
        row.key = merchantKey(d.description);
        row.year = year;
        row.month = d.transactionDate.tm_mon + 1;
        row.epochDay = epochDay(row.year, row.month, d.transactionDate.tm_mday);
        row.eur = eur;
        if (curve) {
            const size_t sep = d.notes.find(": ");
            row.exportCategory = sep == std::string::npos ? d.notes : d.notes.substr(0, sep);
        }
        rows.push_back(std::move(row));
    }
    if (undated > 0) {
        FileLog::w("Spending", std::to_string(undated) + " card row(s) dated outside " +
                               std::to_string(kFirstSpendYear) + "-" + std::to_string(kLastSpendYear) +
                               " left out of spending");
    }
    return rows;
}

void applyAliases(std::vector<SpendRow> &rows, const std::map<std::string, std::string> &aliases) {
    for (auto &r: rows) {
        const auto it = aliases.find(r.key);
        if (it != aliases.end()) r.key = it->second;
    }
    // The newest payment's text per group (the later row wins a tie).
    std::map<std::string, const SpendRow *> newest;
    for (const auto &r: rows) {
        auto &n = newest[r.key];
        if (n == nullptr || r.epochDay >= n->epochDay) n = &r;
    }
    std::map<std::string, std::string> names;
    for (const auto &[key, row]: newest) names[key] = row->merchant;
    for (auto &r: rows) r.merchant = names[r.key];
}

SpendCategory categoryOf(const SpendRow &row,
                         const std::map<std::string, SpendCategory> &overrides) {
    const auto it = overrides.find(row.key);
    if (it != overrides.end()) return it->second;
    return categorize(row.merchant, row.exportCategory);
}

bool parseMonth(const std::string &ym, int &year, int &month) {
    if (ym.size() != 7 || ym[4] != '-') return false;
    for (size_t i: {0, 1, 2, 3, 5, 6}) {
        if (!std::isdigit(static_cast<unsigned char>(ym[i]))) return false;
    }
    year = std::stoi(ym.substr(0, 4));
    month = std::stoi(ym.substr(5, 2));
    return month >= 1 && month <= 12;
}

std::vector<std::string> byCategory(const std::vector<SpendRow> &rows,
                                    const std::map<std::string, SpendCategory> &overrides,
                                    int year, int month) {
    std::map<SpendCategory, std::pair<double, int>> sums;
    for (const auto &r: rows) {
        if (r.year != year || r.month != month) continue;
        auto &s = sums[categoryOf(r, overrides)];
        s.first += r.eur;
        if (r.eur > 0.0) ++s.second;
    }
    std::vector<std::string> lines;
    for (SpendCategory c: allSpendCategories()) {
        const auto it = sums.find(c);
        if (it == sums.end()) continue;
        lines.push_back(std::string("CAT;") + spendCategoryToken(c) + ";" + money(it->second.first) +
                        ";" + std::to_string(it->second.second));
    }
    return lines;
}

double spentIn(const std::vector<SpendRow> &rows,
               const std::map<std::string, SpendCategory> &overrides,
               SpendCategory category, int year, int month) {
    double sum = 0.0;
    for (const auto &r: rows) {
        if (r.year == year && r.month == month && categoryOf(r, overrides) == category) sum += r.eur;
    }
    return sum;
}

std::vector<std::string> history(const std::vector<SpendRow> &rows,
                                 const std::map<std::string, SpendCategory> &overrides,
                                 bool all, SpendCategory category) {
    if (rows.empty()) return {};
    // Months as year * 12 + (month - 1), so the gap months are a plain range.
    std::map<int, double> sums;
    int first = rows.front().year * 12 + rows.front().month - 1;
    int last = first;
    for (const auto &r: rows) {
        const int index = r.year * 12 + r.month - 1;
        first = std::min(first, index);
        last = std::max(last, index);
        if (all || categoryOf(r, overrides) == category) sums[index] += r.eur;
    }
    std::vector<std::string> lines;
    for (int index = first; index <= last; ++index) {
        char ym[24];
        std::snprintf(ym, sizeof(ym), "%04d-%02d", index / 12, index % 12 + 1);
        const auto it = sums.find(index);
        lines.push_back(std::string("HIS;") + ym + ";" + money(it == sums.end() ? 0.0 : it->second));
    }
    return lines;
}

std::vector<std::string> merchants(const std::vector<SpendRow> &rows,
                                   const std::map<std::string, SpendCategory> &overrides,
                                   int year, int month) {
    struct Agg {
        std::string merchant;
        SpendCategory category = SpendCategory::Other;
        double eur = 0.0;
        int payments = 0;
    };
    std::map<std::string, Agg> byKey;
    for (const auto &r: rows) {
        if (year != 0 && (r.year != year || r.month != month)) continue;
        auto [it, fresh] = byKey.emplace(r.key, Agg());
        if (fresh) {
            it->second.merchant = displayMerchant(r.merchant);
            it->second.category = categoryOf(r, overrides);
        }
        it->second.eur += r.eur;
        if (r.eur > 0.0) ++it->second.payments;
    }
    std::vector<std::pair<std::string, Agg>> sorted(byKey.begin(), byKey.end());
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const auto &a, const auto &b) { return a.second.eur > b.second.eur; });
    std::vector<std::string> lines;
    for (const auto &[key, a]: sorted) {
        lines.push_back("MER;" + SheetSerde::escapeField(a.merchant) + ";" +
                        spendCategoryToken(a.category) + ";" + money(a.eur) + ";" +
                        std::to_string(a.payments) + ";" + (overrides.count(key) ? "1" : "0"));
    }
    return lines;
}

std::vector<std::string> recurring(const std::vector<SpendRow> &rows,
                                   const std::map<std::string, SpendCategory> &overrides,
                                   long long todayEpochDay) {
    std::map<std::string, std::vector<const SpendRow *>> byKey;
    long long dataEnd = 0;
    for (const auto &r: rows) {
        if (r.eur > 0.0) byKey[r.key].push_back(&r);
        dataEnd = std::max(dataEnd, r.epochDay);
    }
    // "Still active" is judged where the export ends: an export that stops
    // in September must not make every subscription look lapsed in November.
    const long long asOf = std::min(todayEpochDay, dataEnd);
    struct Hit {
        double monthly;
        std::string line;
    };
    std::vector<Hit> hits;
    std::map<std::string, size_t> verdicts;
    for (auto &[key, list]: byKey) {
        if (list.size() < 2) continue;
        std::stable_sort(list.begin(), list.end(),
                         [](const SpendRow *a, const SpendRow *b) { return a->epochDay < b->epochDay; });
        std::vector<double> gaps;
        for (size_t i = 1; i < list.size(); ++i) {
            gaps.push_back(static_cast<double>(list[i]->epochDay - list[i - 1]->epochDay));
        }
        // A pause over three times the rhythm - of the whole history and of
        // the run after it - ends a run: a payment that restarted (a paused
        // delivery, an app used steadily again) is judged on its payments
        // since the last pause. Same-day repeats give no rhythm to measure
        // against, so it counts as at least 5 days.
        long long pauseDays = 0;
        const double wholeRhythm = std::max(5.0, median(gaps));
        for (size_t i = gaps.size(); i-- > 0;) {
            const std::vector<double> after(gaps.begin() + static_cast<std::ptrdiff_t>(i) + 1, gaps.end());
            if (gaps[i] > 3 * wholeRhythm && (after.empty() || gaps[i] > 3 * median(after))) {
                pauseDays = static_cast<long long>(gaps[i]);
                list.erase(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(i) + 1);
                gaps.erase(gaps.begin(), gaps.begin() + static_cast<std::ptrdiff_t>(i) + 1);
                break;
            }
        }
        const double gap = gaps.empty() ? 0 : median(gaps);
        // Per candidate: why it was (not) taken - counted per [reason] for
        // the summary line, the detail only at VERBOSE (it names the
        // merchant and its amounts).
        auto verdict = [&](const char *reason, const std::string &outcome) {
            ++verdicts[reason];
            std::string gapList;
            for (size_t i = 0; i < gaps.size() && i < 12; ++i) {
                gapList += (i ? "," : "") + std::to_string(static_cast<long long>(gaps[i]));
            }
            double lo = list.front()->eur, hi = lo;
            for (const auto *r: list) {
                lo = std::min(lo, r->eur);
                hi = std::max(hi, r->eur);
            }
            FileLog::v("Recurring", "'" + key + "' " + std::to_string(list.size()) + " payments, gaps [" +
                                            gapList + "] median " + std::to_string(static_cast<long long>(gap)) +
                                            ", amounts " + money(lo) + ".." + money(hi) + ", last " +
                                            isoDate(list.back()->epochDay) +
                                            (pauseDays ? " (since a " + std::to_string(pauseDays) + "-day pause)" : "") +
                                            ": " + outcome);
        };
        struct Cadence {
            const char *name;
            double lo, hi, nominal, perMonth;
        };
        static const Cadence cadences[] = {
                {"WEEKLY", 5, 9, 7, 52.0 / 12.0},
                {"MONTHLY", 25, 35, 30.4375, 1.0},
                {"YEARLY", 350, 380, 365.25, 1.0 / 12.0},
        };
        if (list.size() < 2) {
            verdict("too few", "too few payments since the pause");
            continue;
        }
        const Cadence *cadence = nullptr;
        for (const auto &c: cadences) {
            if (gap >= c.lo && gap <= c.hi) cadence = &c;
        }
        // Any other steady rhythm (a delivery every ~6 weeks): its own
        // interval, the gaps within 35 % of it.
        Cadence custom{"DAYS", gap * 0.65, gap * 1.35, std::round(gap), 30.4375 / std::max(1.0, std::round(gap))};
        if (cadence == nullptr && gap >= 10 && gap <= 120) cadence = &custom;
        if (cadence == nullptr) {
            verdict("no rhythm", "no rhythm (median gap outside 5-9 / 10-120 / 350-380 days)");
            continue;
        }
        const bool yearly = cadence->nominal > 300;
        if (list.size() < (yearly ? 2u : 3u)) {
            verdict("too few", "too few payments");
            continue;
        }
        // One odd gap is tolerated per four payments, and none over three
        // times the run's own rhythm: a skipped payment or two is still the
        // rhythm, a months-long hole is not.
        const size_t allowed = list.size() / 4;
        size_t offGaps = 0;
        double widest = 0;
        for (double g: gaps) {
            if (g < cadence->lo || g > cadence->hi) ++offGaps;
            widest = std::max(widest, g);
        }
        if (offGaps > allowed) {
            verdict("off rhythm", std::to_string(offGaps) + " gap(s) off the " + cadence->name + " window");
            continue;
        }
        if (widest > 3 * gap) {
            verdict("hole", "a gap of " + std::to_string(static_cast<long long>(widest)) + " days, over three times the rhythm");
            continue;
        }
        std::vector<double> amounts;
        for (const auto *r: list) amounts.push_back(r->eur);
        const double typical = median(amounts);
        size_t offAmounts = 0;
        for (double a: amounts) {
            if (std::fabs(a - typical) > 0.25 * typical) ++offAmounts;
        }
        // Three payments must agree on the amount; from four on the timing
        // carries it and a varying amount is only flagged (orders, usage).
        const bool variable = offAmounts > allowed;
        if (variable && list.size() < 4) {
            verdict("amounts", std::to_string(offAmounts) + " amount(s) more than 25 % off " + money(typical));
            continue;
        }
        // A steady payment shows its regular charge; a varying one the
        // average, which is what it costs over time.
        double shown = typical;
        if (variable) {
            double sum = 0;
            for (double a: amounts) sum += a;
            shown = sum / static_cast<double>(amounts.size());
        }
        const long long last = list.back()->epochDay;
        long long next = last + static_cast<long long>(std::llround(cadence->nominal));
        if (cadence != &custom && cadence->nominal > 8) {
            // Calendar steps: the same day next month / next year (clamped
            // to the month's length).
            int y, m, d;
            civilFromEpochDay(last, y, m, d);
            if (yearly) {
                ++y;
            } else if (++m > 12) {
                m = 1;
                ++y;
            }
            static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
            d = std::min(d, kDays[m - 1] + (m == 2 && leap ? 1 : 0));
            next = epochDay(y, m, d);
        }
        // Lapsed once two payments are missed - or, for a rhythm that has
        // already skipped and slipped, once the wait exceeds its longest gap.
        const long long overdue = std::max(next + static_cast<long long>(std::llround(cadence->nominal)),
                                           last + static_cast<long long>(std::llround(widest)));
        if (asOf > overdue) {
            verdict("lapsed", "lapsed (next was " + isoDate(next) + ")");
            continue;
        }
        verdict("recurring", std::string("RECURRING ") + cadence->name + (variable ? ", variable amount" : ""));
        const SpendRow &first = *list.front();
        hits.push_back({shown * cadence->perMonth,
                        "REC;" + SheetSerde::escapeField(displayMerchant(first.merchant)) + ";" +
                                spendCategoryToken(categoryOf(first, overrides)) + ";" + money(shown) +
                                ";" + cadence->name + ";" + isoDate(last) + ";" + isoDate(next) + ";" +
                                std::to_string(list.size()) + ";" +
                                std::to_string(std::llround(cadence->nominal)) + ";" + (variable ? "1" : "0")});
    }
    std::stable_sort(hits.begin(), hits.end(),
                     [](const Hit &a, const Hit &b) { return a.monthly > b.monthly; });
    std::string counts;
    for (const auto &[reason, n]: verdicts) counts += (counts.empty() ? "" : ", ") + reason + " " + std::to_string(n);
    FileLog::i("Recurring", std::to_string(byKey.size()) + " merchant(s) of " + std::to_string(rows.size()) +
                                    " card row(s), data until " + isoDate(dataEnd) + ", judged as of " +
                                    isoDate(asOf) + (counts.empty() ? "" : ": " + counts));
    std::vector<std::string> lines;
    for (auto &h: hits) lines.push_back(std::move(h.line));
    return lines;
}

// Howard Hinnant's days_from_civil / civil_from_days.
long long epochDay(int year, int month, int day) {
    year -= month <= 2;
    const long long era = (year >= 0 ? year : year - 399) / 400;
    const auto yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

void civilFromEpochDay(long long z, int &year, int &month, int &dayOfMonth) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    dayOfMonth = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    year = static_cast<int>(yoe) + static_cast<int>(era * 400) + (month <= 2);
}

} // namespace Spending
