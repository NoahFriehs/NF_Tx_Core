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
    inline const char *const kCard = "card";
    inline const char *const kCurve = "curve";
    inline const char *const kTradeRepublic = "tr";
    inline const char *const kFlatex = "flatex";
    inline const char *const kMapped = "mapped";
    inline const char *const kManual = "manual";
}

//! The source of a row without one, from the marks the rows already carry:
//! the hash prefix (manual / mapped / Trade Republic / Kraken ledger /
//! flatex), BlockPit's "Source: " notes, the Kraken trade history's type
//! strings; a card row without a hash is a CDC card row, with one a Curve
//! row; any other exchange row is a CDC row.
inline std::string guessRowSource(const std::string &hash, const std::string &notes,
                                  const std::string &typeString, bool card) {
    auto starts = [&hash](const char *p) { return hash.rfind(p, 0) == 0; };
    if (starts("manual:")) return RowSourceTag::kManual;
    if (starts("mp:") || starts("mpd:")) return RowSourceTag::kMapped;
    if (starts("trs:") || starts("trc:")) return RowSourceTag::kTradeRepublic;
    if (starts("flx:")) return RowSourceTag::kFlatex;
    if (starts("krl:")) return RowSourceTag::kKraken;
    if (card) return hash.empty() ? RowSourceTag::kCard : RowSourceTag::kCurve;
    if (notes.rfind("Source: ", 0) == 0 || notes.find(" | Source: ") != std::string::npos)
        return RowSourceTag::kBlockPit;
    if (typeString == "buy" || typeString == "sell" || typeString == "Swap") return RowSourceTag::kKraken;
    return RowSourceTag::kCdc;
}

#endif //NF_TX_CORE_ROWSOURCE_H
