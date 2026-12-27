#ifndef NF_TX_CORE_STATICPRICES_H
#define NF_TX_CORE_STATICPRICES_H

#include <string>
#include <unordered_map>

//! Read-only offline fallback table: EUR prices for symbols that have no
//! live price yet. The cache-aware price pass always wins (see
//! AssetValue::getPrice); this table only feeds symbols never cached.
//! Unknown symbols deliberately price at 0.0 (getPrice) - inventing any
//! non-zero price would silently inflate wallet totals.
//!
//! Single source since 2026-10-18: the tester's superset table (~143
//! symbols) was promoted here; the tester includes this file instead of a
//! local copy (see its CMake NF_TX_CORE_DIR variable).

class StaticPrices {
public:
    // EUR per 1 unit of the symbol.
    std::unordered_map<std::string, double> prices;

    // Every row carries the EUR price of the coin the app maps the ticker to
    // (its curated id, else the first exact CoinGecko search hit), as of
    // 2026-12-20: a row that matched no coin made the namesake guard reject
    // the right live price, or valued a holding 100x off until a live price
    // landed. AIAGENT, CAM, EYWA, GODL, GPT, KIMA, LAI, LUNR, NEIRO, STEEL and
    // SUIAI carry Bitpanda's price (2026-12-27): CoinGecko has no such coin, or only a
    // namesake. Bitpanda's price of a coin it no longer trades stands still, so
    // where CoinGecko has the coin, CoinGecko's counts. DEVVE,
    // REACH and SERSH keep an older price: no list has them (the row is the only
    // price). A ticker without a coin has no row (unpriced). The table is
    // the last fallback: any cached or recent history close outranks it.
    StaticPrices() {
        prices["ADA"] = 0.124088;
        prices["ADS"] = 0.0001667;   // Alkimi, swapped 1:1 into ALKIMI
        prices["AGENT"] = 0.00010257;
        prices["AI"] = 0.00943191;
        prices["AIAGENT"] = 1.28e-05;
        prices["AIC"] = 0.00872041;
        prices["AIT"] = 0.00049812;
        prices["ALGO"] = 0.10189;
        prices["AMZN"] = 248.9;   // one Amazon share (Bitpanda stocks, tokenized AMZN)
        prices["APP"] = 0.00057003;
        prices["ATR"] = 0.00015199;
        prices["BCH"] = 171.74;
        prices["BEER"] = 4.07057e-07;
        prices["BEFI"] = 0.00020181;
        prices["BENDOG"] = 4.58e-05;
        prices["BEST"] = 0.1733;   // no longer traded: 4.91 VSN each
        prices["BLAZE"] = 1.29e-06;
        prices["BNB"] = 422.15;
        prices["BONK"] = 1.89e-06;
        prices["BOOST"] = 0;
        prices["BRETT"] = 0.00246682;
        prices["BTC"] = 43562.0;
        prices["BUSD"] = 0.936773;
        prices["CAM"] = 0.0001903;
        prices["CAT"] = 1.07e-06;
        prices["CC"] = 0.072074;
        prices["CCD"] = 0.00151074;
        prices["COOKIE"] = 0.00547263;
        prices["CREO"] = 0.00122489;
        prices["CRO"] = 0.0310114;
        prices["CUDOS"] = 0.00068341;
        prices["DCB"] = 1.824e-05;
        prices["DEAI"] = 0.00032812;
        prices["DEFI"] = 6.058e-05;
        prices["DESCI"] = 1.135e-05;
        prices["DEVVE"] = 0.00135;
        prices["DOGE"] = 0.0468576;
        prices["DOT"] = 0.554751;
        prices["DUEL"] = 1.255e-05;
        prices["EGO"] = 3.13e-06;
        prices["EMT"] = 0.00020183;
        prices["ESE"] = 0.00228755;
        prices["ETH"] = 1455.35;
        prices["ETHW"] = 0.118197;
        prices["EUR"] = 1.0;   // fiat: keeps the empty-cache EUR fallback valued
        prices["EV"] = 0.00013251;
        prices["EYWA"] = 2.97e-05;
        prices["F3"] = 0.00010644;
        prices["FOMO"] = 1.38e-06;   // fomo-3 (Solana), the Bitpanda airdrop
        prices["FUN"] = 0.00220412;   // FUNToken (CoinGecko funfair), not the 1e-05 namesake
        prices["FURY"] = 0.00015506;
        prices["GOAL"] = 0.00016787;
        prices["GOATS"] = 7.43e-06;
        prices["GODL"] = 4.5e-05;
        prices["GPT"] = 2.018e-05;
        prices["GTAI"] = 0.0114885;
        prices["HAI"] = 0.00132152;
        prices["HAPPY"] = 5.443e-05;
        prices["HGPT"] = 0.0008857;
        prices["HIPPO"] = 4.644e-05;
        prices["HOME"] = 0.00288135;
        prices["ICE"] = 6.789e-05;
        prices["ICNT"] = 0.480083;
        prices["INFRA"] = 0.0392849;
        prices["KIMA"] = 0.0036;
        prices["KIP"] = 7.56e-06;
        prices["LAI"] = 4.636e-06;
        prices["LINGO"] = 0.00894739;
        prices["LL"] = 0.00054069;
        prices["LTC"] = 40.13;
        prices["LUNC"] = 3.465e-05;
        prices["LUNR"] = 0.0457;
        prices["LVLY"] = 0.00100235;
        prices["LYNX"] = 0.00030413;
        prices["LYX"] = 0.25021;
        prices["Laptop"] = 1.0;   // non-crypto asset (FTX laptop credit in BlockPit exports)
        prices["MBG"] = 0.095399;
        prices["MEW"] = 0.00024975;
        prices["MLC"] = 0.0106011;
        prices["MON"] = 0.00775896;
        prices["MPC"] = 0.00643564;
        prices["MRSOON"] = 1.14e-06;
        prices["MYRO"] = 0.00091963;
        prices["NEIRO"] = 0.0002722;   // Neiro Ethereum
        prices["NFT"] = 1.48309e-07;
        prices["NIGHT"] = 0.03729008;
        prices["NOS"] = 0.274061;
        prices["NOTAI"] = 2.73473e-07;
        prices["NPC"] = 0.00891278;
        prices["O4DX"] = 0.00022829;
        prices["OOB"] = 0.00192904;
        prices["PHIL"] = 0.00011022;
        prices["PIXFI"] = 5.23e-06;
        prices["POL"] = 0.055363;
        prices["QBX"] = 0.00048682;
        prices["RBNT"] = 0.00151842;
        prices["REACH"] = 0.000124;
        prices["RFRM"] = 0.00084066;
        prices["RVV"] = 7.93e-06;
        prices["SDM"] = 5.405e-05;
        prices["SENT"] = 0.023998;
        prices["SERSH"] = 0.0085;
        prices["SHIB"] = 3.02e-06;
        prices["SIDUS"] = 3.11e-06;
        prices["SNEK"] = 0.00031482;
        prices["SOL"] = 56.15;
        prices["SPC"] = 0.00243903;
        prices["SQD"] = 0.00899681;
        prices["STEEL"] = 1287.31;   // Steelcoin
        prices["STONKBROKER"] = 0.00291727;
        prices["SUIAI"] = 0.00105;
        prices["SUNDOG"] = 0.00058905;
        prices["SUPRA"] = 9.639e-05;
        prices["TAI"] = 0.00061452;
        prices["TREE"] = 0.0203941;
        prices["TRIO"] = 0.00661259;
        prices["TRX"] = 0.263648;
        prices["UNIT0"] = 0.00095083;
        prices["USDT"] = 0.936838;
        prices["VFY"] = 0.00268681;
        prices["VSN"] = 0.0352914;
        prices["VVS"] = 4.9171e-07;
        prices["WIFI"] = 0.00029547;
        prices["WOD"] = 0.0117232;
        prices["XAU"] = 109.353;   // one GRAM of gold (Bitpanda Metals), not a troy ounce
        prices["XFI"] = 0.00313257;
        prices["XMR"] = 347.0;
        prices["XRD"] = 0.00040668;
        prices["XRP"] = 0.734953;
        prices["XSWAP"] = 0.00326648;
        prices["ZIG"] = 0.0244054;
        prices["xVVS"] = 0.0;
        // Intentionally 0.0 (not parse/price errors, no trustworthy market
        // price - zero is the safe answer): BOOST (CoinGecko lists no Cronos
        // BOOST), xVVS (not listed). XAU has no per-gram coin either: its row
        // is the gram price of 2026-12-20 (PAX Gold per ounce / 31.1035).
        // CAT = Simon's Cat and NFT = APENFT since 2026-12-11.
    }

    //! Offline lookup: the table price, 0.0 for unknown symbols (never an
    //! invented price). One table for the process: a series asks once per coin and day.
    static double priceOf(const std::string &symbol) {
        static const StaticPrices table;
        const auto it = table.prices.find(symbol);
        return it != table.prices.end() ? it->second : 0.0;
    }
};

inline double getPrice(const std::string &symbol) { return StaticPrices::priceOf(symbol); }

#endif // NF_TX_CORE_STATICPRICES_H
