// Spending: the category tokens, the merchant keys and the keyword categorizer.

#include "Spending.h"
#include <cctype>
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
        {"gis", SpendCategory::Taxes}, {"gebühren info", SpendCategory::Taxes},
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
        {"supermarket", SpendCategory::Groceries}, {"supermarkt", SpendCategory::Groceries}, {"grocer", SpendCategory::Groceries},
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

bool containsKeyword(std::string_view key, std::string_view word, bool wholeWord) {
    if (word.size() > 3 && !wholeWord) return key.find(word) != std::string_view::npos;
    for (size_t pos = key.find(word); pos != std::string_view::npos; pos = key.find(word, pos + 1)) {
        const bool startOk = pos == 0 || !isWordChar(key[pos - 1]);
        const size_t end = pos + word.size();
        const bool endOk = end == key.size() || !isWordChar(key[end]);
        if (startOk && endOk) return true;
    }
    return false;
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
    const std::string low = TextUtil::lower(s);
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

//! TextUtil::lower plus the Latin-1 capitals ("Ö", "É"; UTF-8 C3 80..9E
//! without the multiplication sign): card texts come in capitals.
std::string lowerMerchant(const std::string &text) {
    std::string out = TextUtil::lower(text);
    for (size_t i = 0; i + 1 < out.size(); ++i) {
        if (static_cast<unsigned char>(out[i]) != 0xC3) continue;
        const auto c = static_cast<unsigned char>(out[i + 1]);
        if (c >= 0x80 && c <= 0x9E && c != 0x97) out[i + 1] = static_cast<char>(c + 0x20);
        ++i;
    }
    return out;
}

//! The key before the vendor normalization: lower case, one space between
//! words, the card prefixes and the per-payment references removed. The
//! keyword table matches against this form.
std::string baseKey(const std::string &merchant) {
    std::string out;
    bool space = false;
    for (char c: lowerMerchant(merchant)) {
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
