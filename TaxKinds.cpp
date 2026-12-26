// Tax: what an ISIN stands for - a share, a fund or a securitised derivative.

#include "TaxDetail.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <regex>
#include <set>

#include "Util/Ids.h"

namespace Tax {

namespace {

//! The words of [text] in capitals ("iShares Core DAX (DE)" -> ISHARES, CORE, DAX, DE).
std::set<std::string> wordsOf(const std::string &text) {
    std::set<std::string> out;
    std::string word;
    for (const char c: text + " ") {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u)) {
            word += static_cast<char>(std::toupper(u));
        } else if (!word.empty()) {
            out.insert(word);
            word.clear();
        }
    }
    return out;
}

bool hasAny(const std::set<std::string> &words, std::initializer_list<const char *> of) {
    return std::any_of(of.begin(), of.end(), [&](const char *w) { return words.count(w) > 0; });
}

AssetKind guess(const std::string &isin, const std::set<std::string> &words) {
    if (hasAny(words, {"UCITS", "ETF", "ELTIF", "SICAV", "FONDS", "FUND"})) return AssetKind::Fund;
    if (hasAny(words, {"OPTIONSSCHEIN", "WARRANT", "TURBO", "KNOCKOUT", "ZERTIFIKAT", "CERTIFICATE", "FAKTOR"}))
        return AssetKind::Derivative;
    // A company named in Ireland or Luxembourg; the rest there are the ETF shelves.
    if (hasAny(words, {"PLC", "SA"}) || (words.count("S") > 0 && words.count("A") > 0)) return AssetKind::Share;
    return IdUtil::isFundIsin(isin) ? AssetKind::Fund : AssetKind::Share;
}

} // namespace

const char *nameOf(AssetKind kind) {
    return kind == AssetKind::Fund ? "FUND" : kind == AssetKind::Derivative ? "DERIVATIVE" : "SHARE";
}

bool assetKindOf(const std::string &name, AssetKind &out) {
    for (const AssetKind k: {AssetKind::Share, AssetKind::Fund, AssetKind::Derivative})
        if (name == nameOf(k)) {
            out = k;
            return true;
        }
    return false;
}

AssetKinds assetKinds(const std::vector<BaseTransaction> &rows, const AssetKinds &entered) {
    static const std::regex isinIn("[A-Z]{2}[A-Z0-9]{9}[0-9]");
    std::map<std::string, std::set<std::string>> words;
    for (const auto &tx: rows) {
        const TransactionData d = tx.getTransactionData();
        std::string isin = d.currencyType;
        if (!IdUtil::isIsin(isin)) {
            // An income row names its security.
            std::smatch m;
            if (!BaseTransaction::isFiatCurrency(isin) || !std::regex_search(d.description, m, isinIn)) continue;
            isin = m.str();
        }
        words[isin].merge(wordsOf(d.description));
    }
    AssetKinds out;
    for (const auto &[isin, w]: words) out[isin] = guess(isin, w);
    for (const auto &[isin, kind]: entered) out[isin] = kind;
    return out;
}

} // namespace Tax
