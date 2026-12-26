#ifndef NF_TX_CORE_ROWSOURCE_H
#define NF_TX_CORE_ROWSOURCE_H

#include <string>

//! Which export a row came from, stored on the row (binary save v7) and
//! handed to the app (the Activity source filter). The parsers and import
//! builders set it; rows of older saves and of the app's own export get it
//! from guessRowSource on load / restore.
namespace RowSourceTag {
    inline const char *const kCdc = "cdc";
    inline const char *const kBlockPit = "blockpit";
    inline const char *const kKraken = "kraken";
    inline const char *const kBitpanda = "bitpanda";
    inline const char *const kCard = "card";
    inline const char *const kCurve = "curve";
    inline const char *const kTradeRepublic = "tr";
    inline const char *const kFlatex = "flatex";
    inline const char *const kMapped = "mapped";
    inline const char *const kManual = "manual";
    //! A bank account statement (a mapped profile with target Bank): card
    //! ledger rows that card figures leave out.
    inline const char *const kBank = "bank";
}

//! The type string of a Kraken reward for coins lent out (no staking).
inline constexpr const char *kKrakenLendingType = "Lending";

//! The hash prefixes the import builders write: a manual row, a mapped
//! import row and a mapped row from a domestic (tax-withholding) broker.
namespace RowHash {
    inline constexpr const char *kManual = "manual:";
    inline constexpr const char *kMapped = "mp:";
    inline constexpr const char *kMappedDomestic = "mpd:";

    inline bool isManual(const std::string &hash) { return hash.rfind(kManual, 0) == 0; }
    inline bool isMappedDomestic(const std::string &hash) { return hash.rfind(kMappedDomestic, 0) == 0; }
    inline bool isMapped(const std::string &hash) {
        return hash.rfind(kMapped, 0) == 0 || isMappedDomestic(hash);
    }

    //! The row kind a mapped import wrote into the hash ("mp:<profile>:<KIND>[:<id>]"); "" = none.
    inline std::string mappedKind(const std::string &hash) {
        if (!isMapped(hash)) return {};
        const size_t a = hash.find(':');
        const size_t b = hash.find(':', a + 1);
        if (b == std::string::npos) return {};
        const size_t c = hash.find(':', b + 1);
        return hash.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
    }

    //! The transaction id of a synced chain row ("mp:onchain:<KIND>:<id>"); "" = another row.
    inline std::string chainReference(const std::string &hash) {
        if (hash.rfind("mp:onchain:", 0) != 0) return {};
        const size_t c = hash.find(':', std::string("mp:onchain:").size());
        return c == std::string::npos ? std::string{} : hash.substr(c + 1);
    }
}

//! The source of a row without one, from the marks the rows already carry:
//! the hash prefix (manual / mapped / Trade Republic / Kraken ledger /
//! Bitpanda / flatex), BlockPit's "Source: " notes, the Kraken trade history's type
//! strings; a card row without a hash is a CDC card row, with one a Curve
//! row; any other exchange row is a CDC row.
inline std::string guessRowSource(const std::string &hash, const std::string &notes,
                                  const std::string &typeString, bool card) {
    auto starts = [&hash](const char *p) { return hash.rfind(p, 0) == 0; };
    if (RowHash::isManual(hash)) return RowSourceTag::kManual;
    if (RowHash::isMapped(hash)) return RowSourceTag::kMapped;
    if (starts("trs:") || starts("trc:")) return RowSourceTag::kTradeRepublic;
    if (starts("flx:")) return RowSourceTag::kFlatex;
    if (starts("krl:")) return RowSourceTag::kKraken;
    if (starts("bpa:")) return RowSourceTag::kBitpanda;
    if (card) return hash.empty() ? RowSourceTag::kCard : RowSourceTag::kCurve;
    if (notes.rfind("Source: ", 0) == 0 || notes.find(" | Source: ") != std::string::npos)
        return RowSourceTag::kBlockPit;
    if (typeString == "buy" || typeString == "sell" || typeString == "Swap") return RowSourceTag::kKraken;
    return RowSourceTag::kCdc;
}

#endif //NF_TX_CORE_ROWSOURCE_H
