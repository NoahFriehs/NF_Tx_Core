// Spending: the category tokens, the merchant keys and the keyword categorizer.

#include "Spending.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <string_view>
#include "Util/Text.h"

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
        {SpendCategory::Housing, "HOUSING"},
        {SpendCategory::Insurance, "INSURANCE"},
        {SpendCategory::Loans, "LOANS"},
        {SpendCategory::Taxes, "TAXES"},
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
        // the bank statement's own costs first: their words name the cost
        // ("Merkur Versicherung" is insurance, not groceries)
        {"miete", SpendCategory::Housing}, {"mietzins", SpendCategory::Housing},
        {"hausverwaltung", SpendCategory::Housing}, {"betriebskosten", SpendCategory::Housing},
        {"wohnbau", SpendCategory::Housing}, {"wohnungseigentum", SpendCategory::Housing},
        {"sozialversicherung", SpendCategory::Taxes}, {"versicherung", SpendCategory::Insurance}, {"polizze", SpendCategory::Insurance},
        {"uniqa", SpendCategory::Insurance}, {"generali", SpendCategory::Insurance},
        {"wiener städtische", SpendCategory::Insurance}, {"allianz", SpendCategory::Insurance},
        {"grawe", SpendCategory::Insurance}, {"donau versicherung", SpendCategory::Insurance},
        // a credit-card statement is no loan (it settles card payments)
        {"kreditkarte", SpendCategory::Other},
        {"kredit", SpendCategory::Loans}, {"darlehen", SpendCategory::Loans},
        {"leasing", SpendCategory::Loans}, {"tilgung", SpendCategory::Loans},
        {"finanzamt", SpendCategory::Taxes}, {"steuer", SpendCategory::Taxes},
        {"svs", SpendCategory::Taxes},
        {"gis", SpendCategory::Taxes}, {"orf-beitrag", SpendCategory::Taxes}, {"gebühren info", SpendCategory::Taxes},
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
        {"surfshark", SpendCategory::Subscriptions},
        // groceries
        {"supermarket", SpendCategory::Groceries}, {"supermarkt", SpendCategory::Groceries}, {"grocer", SpendCategory::Groceries},
        {"billa", SpendCategory::Groceries, true}, {"spar", SpendCategory::Groceries, true},
        {"eurospar", SpendCategory::Groceries}, {"interspar", SpendCategory::Groceries},
        {"hofer", SpendCategory::Groceries}, {"lidl", SpendCategory::Groceries},
        {"aldi", SpendCategory::Groceries, true}, {"rewe", SpendCategory::Groceries, true},
        {"penny", SpendCategory::Groceries}, {"merkur", SpendCategory::Groceries},
        {"mpreis", SpendCategory::Groceries}, {"edeka", SpendCategory::Groceries},
        {"netto", SpendCategory::Groceries}, {"kaufland", SpendCategory::Groceries},
        {"unimarkt", SpendCategory::Groceries}, {"carrefour", SpendCategory::Groceries},
        {"tesco", SpendCategory::Groceries}, {"albert heijn", SpendCategory::Groceries},
        // dining
        {"restaurant", SpendCategory::Dining}, {"ristorante", SpendCategory::Dining},
        {"cafe", SpendCategory::Dining}, {"café", SpendCategory::Dining},
        {"coffee", SpendCategory::Dining}, {"mcdonald", SpendCategory::Dining},
        {"burger", SpendCategory::Dining}, {"kfc", SpendCategory::Dining},
        {"subway", SpendCategory::Dining}, {"starbucks", SpendCategory::Dining},
        {"pizza", SpendCategory::Dining}, {"lieferando", SpendCategory::Dining},
        {"mjam", SpendCategory::Dining}, {"foodora", SpendCategory::Dining},
        {"delivery hero", SpendCategory::Dining}, {"ramen", SpendCategory::Dining, true},
        {"wolt", SpendCategory::Dining}, {"uber eats", SpendCategory::Dining},
        {"bar", SpendCategory::Dining}, {"bistro", SpendCategory::Dining}, {"stromboli", SpendCategory::Dining},
        {"kebab", SpendCategory::Dining}, {"cafeteria", SpendCategory::Dining},
        {"bakery", SpendCategory::Dining}, {"bäckerei", SpendCategory::Dining},
        // transport
        {"uber", SpendCategory::Transport, true}, {"bolt", SpendCategory::Transport, true},
        {"taxi", SpendCategory::Transport}, {"öbb", SpendCategory::Transport},
        {"oebb", SpendCategory::Transport}, {"wiener linien", SpendCategory::Transport},
        {"bahn", SpendCategory::Transport}, {"verkehrsverbund", SpendCategory::Transport}, {"flixbus", SpendCategory::Transport},
        {"flix", SpendCategory::Transport, true}, {"klimaticket", SpendCategory::Transport}, {"asfinag", SpendCategory::Transport},
        {"shell", SpendCategory::Transport}, {"omv", SpendCategory::Transport},
        {"bp", SpendCategory::Transport}, {"eni", SpendCategory::Transport},
        {"jet", SpendCategory::Transport}, {"avia", SpendCategory::Transport},
        {"tankstelle", SpendCategory::Transport}, {"biodiesel", SpendCategory::Transport}, {"parking", SpendCategory::Transport},
        {"parken", SpendCategory::Transport}, {"lime", SpendCategory::Transport, true},
        {"tier", SpendCategory::Transport, true},
        // utilities
        {"a1", SpendCategory::Utilities}, {"magenta", SpendCategory::Utilities},
        {"drei", SpendCategory::Utilities, true}, {"spusu", SpendCategory::Utilities},
        {"wien energie", SpendCategory::Utilities}, {"verbund", SpendCategory::Utilities, true},
        {"evn", SpendCategory::Utilities}, {"strom", SpendCategory::Utilities},
        {"vodafone", SpendCategory::Utilities}, {"telekom", SpendCategory::Utilities},
        // entertainment
        {"cinema", SpendCategory::Entertainment}, {"kino", SpendCategory::Entertainment},
        {"cineplexx", SpendCategory::Entertainment}, {"steam", SpendCategory::Entertainment},
        {"playstation", SpendCategory::Entertainment}, {"nintendo", SpendCategory::Entertainment},
        {"xbox", SpendCategory::Entertainment}, {"oeticket", SpendCategory::Entertainment},
        {"eventim", SpendCategory::Entertainment}, {"tussauds", SpendCategory::Entertainment}, {"club", SpendCategory::Entertainment},
        // travel
        {"airbnb", SpendCategory::Travel}, {"booking.com", SpendCategory::Travel},
        {"hotel", SpendCategory::Travel}, {"ryanair", SpendCategory::Travel},
        {"austrian airlines", SpendCategory::Travel}, {"lufthansa", SpendCategory::Travel},
        {"wizz", SpendCategory::Travel}, {"easyjet", SpendCategory::Travel},
        {"expedia", SpendCategory::Travel},
        // health
        {"apotheke", SpendCategory::Health}, {"pharmacy", SpendCategory::Health},
        {"arzt", SpendCategory::Health}, {"doctor", SpendCategory::Health}, {"optik", SpendCategory::Health, true},
        {"fitness", SpendCategory::Health}, {"gym", SpendCategory::Health},
        {"mcfit", SpendCategory::Health},
        // cash
        {"atm", SpendCategory::Cash}, {"bankomat", SpendCategory::Cash},
        {"cash withdrawal", SpendCategory::Cash},
        // shopping last: the broad names
        {"amazon", SpendCategory::Shopping}, {"zalando", SpendCategory::Shopping},
        {"ikea", SpendCategory::Shopping}, {"mediamarkt", SpendCategory::Shopping},
        {"saturn", SpendCategory::Shopping}, {"h&m", SpendCategory::Shopping},
        {"zara", SpendCategory::Shopping, true}, {"primark", SpendCategory::Shopping},
        {"dm", SpendCategory::Shopping}, {"müller", SpendCategory::Shopping},
        {"bipa", SpendCategory::Shopping}, {"ebay", SpendCategory::Shopping},
        {"aliexpress", SpendCategory::Shopping}, {"temu", SpendCategory::Shopping},
        {"shein", SpendCategory::Shopping},
        {"wish.com", SpendCategory::Shopping}, {"alternate", SpendCategory::Shopping, true},
        {"trafik", SpendCategory::Shopping}, {"tabak", SpendCategory::Shopping}, {"store", SpendCategory::Shopping},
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

bool containsKeyword(std::string_view key, std::string_view word, bool wholeWord) {
    if (word.size() > 3 && !wholeWord) return key.find(word) != std::string_view::npos;
    return TextUtil::containsWord(key, word);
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

//! Lower-case text prefixes that are not part of the merchant: refunds and
//! payment processors (Shopify "SP ", Square "SQ *"); Curve: curvePrefix.
const char *const kMerchantPrefixes[] = {"refund reversal: ", "refund: ", "sp *", "sp*", "sp ", "sq *", "sq*"};

//! What follows Curve's name in a payment to Curve itself: its companies,
//! its cards and plans.
const char *const kCurveOwnWords[] = {"uk", "os", "ltd", "ltd.", "limited", "europe", "uab", "gmbh", "inc", "inc.", "plc",
                                      "subscription", "plan", "abo", "abonnement", "premium", "standard", "metal", "black", "blue",
                                      "white", "red", "x", "pro", "pay", "cash", "card", "karte", "fee", "fees", "gebühr", "top",
                                      "topup", "top-up", "flex", "customer", "refund"};

//! The length of Curve's name at the start of the lower-case [low] when it
//! only routed the payment ("crv*shop", "curve shop"); 0 = no Curve, or a
//! payment to Curve itself.
size_t curvePrefix(const std::string &low) {
    size_t at = low.rfind("curve", 0) == 0 ? 5 : low.rfind("crv", 0) == 0 ? 3 : 0;
    if (at == 0) return 0;
    const size_t name = at;
    bool star = false;
    while (at < low.size() && std::strchr(" *-:/", low[at]) != nullptr) star = low[at++] == '*' || star;
    if (at == name || at == low.size()) return 0;   // "curves", or nothing behind it
    if (star) return at;
    const std::string word = low.substr(at, low.find(' ', at) - at);
    const bool own = std::any_of(std::begin(kCurveOwnWords), std::end(kCurveOwnWords), [&](const char *w) { return word == w; });
    return own ? 0 : at;
}

//! [text] without the prefixes at its start, however many follow each other;
//! a text of nothing else stays.
std::string withoutPrefixes(std::string text) {
    for (bool found = true; found;) {
        found = false;
        const std::string low = TextUtil::lower(text);
        if (const size_t curve = curvePrefix(low); curve > 0) {
            text = text.substr(curve);
            found = true;
            continue;
        }
        for (const char *prefix: kMerchantPrefixes) {
            const std::string p(prefix);
            if (low.size() <= p.size() || low.compare(0, p.size(), p) != 0) continue;
            text = text.substr(p.size());
            found = true;
            break;
        }
    }
    return text;
}

//! Trailing words that name the company form or the sales channel, not the
//! vendor: dropped from the end of a key while another word stays.
const char *const kTrailingWords[] = {
        // legal forms
        "gmbh", "mbh", "ges.m.b.h.", "ag", "kg", "og", "e.u.", "eu", "se", "ab", "as", "oy", "ltd", "ltd.",
        "limited", "inc", "inc.", "llc", "plc", "corp", "corp.", "co", "co.", "&", "+", "sa", "s.a.", "srl",
        "s.r.l.", "spa", "s.p.a.", "bv", "b.v.", "nv", "n.v.", "sarl", "sas", "(publ)",
        // sales-channel descriptors
        "labs", "online", "shop", "store"};

bool trailingWord(const std::string &w) {
    return std::any_of(std::begin(kTrailingWords), std::end(kTrailingWords), [&](const char *t) { return w == t; });
}

//! [token] without the order code a payment processor hangs on with an
//! underscore ("gmbh_uhcu", "foodora_at_xef4-355c"): what follows the last
//! one goes when it holds a digit or a legal form stands before it.
std::string withoutOrderCode(const std::string &token) {
    const size_t at = token.rfind('_');
    if (at == std::string::npos || at == 0) return token;
    const std::string head = token.substr(0, at), code = token.substr(at + 1);
    const bool digit = std::any_of(code.begin(), code.end(), [](unsigned char c) { return std::isdigit(c); });
    const bool letters = std::any_of(head.begin(), head.end(), [](unsigned char c) { return std::isalpha(c); });
    return letters && (digit || trailingWord(TextUtil::lower(head))) ? head : token;
}

//! [text] without its per-payment reference tokens (see merchantKey);
//! case kept, tokens re-joined by one space. Nothing left = [text].
std::string withoutReferences(const std::string &text) {
    std::string kept;
    std::string token;
    auto flush = [&]() {
        if (token.empty()) return;
        token = withoutOrderCode(token);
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

std::string behindCurve(const std::string &partner, const std::string &text) {
    const std::string low = TextUtil::lower(partner);
    if (const size_t at = curvePrefix(low); at > 0) return partner.substr(at);
    const bool curve = low == "curve" || low.rfind("curve ", 0) == 0 || low == "crv";
    if (!curve) return partner;
    // The statement names Curve as the partner and the shop in its text.
    const std::string lowText = TextUtil::lower(text);
    for (const char *mark: {"crv", "curve"}) {
        for (size_t at = lowText.find(mark); at != std::string::npos; at = lowText.find(mark, at + 1)) {
            if (at > 0 && std::isalnum(static_cast<unsigned char>(lowText[at - 1]))) continue;
            const size_t shop = curvePrefix(lowText.substr(at));
            // Only the starred form is sure inside a longer text.
            if (shop > 0 && lowText.substr(at, shop).find('*') != std::string::npos) return text.substr(at + shop);
        }
    }
    return partner;
}

std::string displayMerchant(const std::string &merchant) {
    // Again after the references: the shown name must lead back to its key.
    return withoutPrefixes(withoutReferences(withoutPrefixes(merchant)));
}

namespace {

//! Web suffixes a shop name carries in one spelling and not in another
//! ("yfood.eu" / "yfood labs gmbh").
const char *const kWebSuffixes[] = {".com", ".eu", ".de", ".at", ".ch", ".net", ".org", ".io",
                                    ".co.uk", ".uk", ".it", ".fr", ".nl", ".es", ".shop", ".app", ".ai"};

//! The key before the vendor normalization: lower case, one space between
//! words, the card prefixes and the per-payment references removed. The
//! keyword table matches against this form.
std::string baseKey(const std::string &merchant) {
    std::string out;
    bool space = false;
    for (char c: TextUtil::lowerLatin(merchant)) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    // Card texts carry per-payment references ("PAYPAL *NETFLIX 1111111111",
    // "AMZN Mktp DE*A1B2C3D4", "BILLA #1234"): drop those tokens so one
    // merchant keeps one key. A reference = a '#' token, 3+ digits, or a
    // long letters-and-digits mix; short tokens like "a1" stay.
    return withoutPrefixes(withoutReferences(withoutPrefixes(out)));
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
    while (words.size() > 1 && trailingWord(words.back())) words.pop_back();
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
    const std::string exported = TextUtil::lower(exportCategory);
    for (const auto &e: kExportCategories) {
        if (exported == e.name) return e.category;
    }
    const std::string key = baseKey(merchant);
    for (const auto &k: kKeywords) {
        if (containsKeyword(key, k.word, k.wholeWord)) return k.category;
    }
    return SpendCategory::Other;
}

} // namespace Spending
