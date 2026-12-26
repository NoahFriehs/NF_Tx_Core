// Tax: the tax events of a row and the pairing of moves between own wallets.

#include "TaxDetail.h"
#include "Tax.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <regex>
#include <tuple>

#include "FlatexNote.h"
#include "TradeRepublic.h"
#include "Util/Util.h"
#include "Util/Date.h"
#include "Util/Ids.h"
#include "RowSource.h"
#include "Transaction/Bitpanda.h"

namespace Tax::detail {

namespace {

//! Fiat, or a security wallet (an ISIN): neither is crypto, the crypto
//! rules leave them out.
bool isFiat(const std::string &c) {
    return c.empty() || BaseTransaction::isFiatCurrency(c) || IdUtil::isIsin(c);
}

//! A CDC row's amounts are in its native currency (kept in notes; a row
//! converted at import reads "EUR (USD -12.5)"). Notes that are no
//! currency code (a manual row's note, a Curve category) mean EUR.
std::string nativeCurrencyOf(const TransactionData &d) {
    // A manual row's notes are the user's text ("DCA buy"), never a code.
    if (RowHash::isManual(d.transactionHash)) return "EUR";
    const std::string code = leadingNotesCurrency(d.notes);
    return code.empty() ? "EUR" : code;
}

//! The amount in [cur] a row held before its import converted it
//! ("EUR (USD -109.5)" -> 109.5); 0 = not converted from [cur].
double convertedFrom(const std::string &notes, const std::string &cur) {
    const std::string head = "EUR (" + cur + " ";
    if (cur.empty() || notes.rfind(head, 0) != 0) return 0.0;
    return std::fabs(std::strtod(notes.c_str() + head.size(), nullptr));
}

//! The Trade Republic cash row kind ("Trade Republic Ertrag" -> "Ertrag").
std::string brokerKindOf(const TransactionData &d, const std::string &typeString) {
    static const std::string prefix = "Trade Republic ";
    if (d.currencyType != "EUR" || typeString.rfind(prefix, 0) != 0) return {};
    return typeString.substr(prefix.size());
}

//! The wallet or depot a row belongs to: its source, a BlockPit row's
//! integration (its description), a mapped row's profile.
std::string walletOf(const TransactionData &d) {
    if (d.source == RowSourceTag::kBlockPit) return d.source + ":" + d.description;
    if (RowHash::isMapped(d.transactionHash)) {
        const size_t a = d.transactionHash.find(':');
        const size_t b = d.transactionHash.find(':', a + 1);
        return std::string(RowSourceTag::kMapped) + ":" + d.transactionHash.substr(a + 1, b - a - 1);
    }
    return d.source;
}

//! Coins whose chain pays nobody for holding them: a platform's "staking"
//! reward on one is the price for lending it out.
bool cannotBeStaked(const std::string &coin) {
    static const std::set<std::string> coins = {
            "BTC", "WBTC", "LTC", "DOGE", "BCH", "XRP", "XLM", "XMR", "ZEC", "ETC", "USDT", "USDC", "USDG", "USDS", "DAI",
            "PYUSD", "TUSD", "BUSD", "FDUSD", "RLUSD", "EURT", "EURC", "EURQ", "EURR", "EURCV", "PAXG", "XAUT"};
    return coins.count(coin) > 0;
}

//! Lending interest (CDC Earn, a BlockPit "Interest" row, a Kraken opt-in
//! reward) is current income; staking and a manual reward are not. The name
//! does not decide (§ 27b Abs 2 EStG): only a service to the chain is
//! staking. The old regime (before 1.3.2022) knew no such income.
bool isLendingIncome(const TransactionData &d, long day) {
    if (day < kOldRegimeEndDay || RowHash::isManual(d.transactionHash)) return false;
    if (d.source == RowSourceTag::kKraken)
        return d.transactionTypeString == kKrakenLendingType || cannotBeStaked(d.currencyType);
    return d.transactionTypeString != "Staking" || cannotBeStaked(d.currencyType);
}

//! Whether the row's time is UTC. The other sources name the user's or the
//! broker's own day (a hand-typed row, a mapped file, a statement).
bool holdsUtc(const TransactionData &d) {
    if (RowHash::isManual(d.transactionHash)) return false;
    // The synced addresses' profile: block times.
    if (d.transactionHash.rfind(std::string(RowHash::kMapped) + "onchain:", 0) == 0) return true;
    return d.source == RowSourceTag::kCdc || d.source == RowSourceTag::kBlockPit ||
           d.source == RowSourceTag::kKraken || d.source == RowSourceTag::kBitpanda;
}

//! The time that decides a row's tax day and year.
std::tm taxTime(const TransactionData &d) {
    return holdsUtc(d) ? DateUtil::viennaFromUtc(d.transactionDate) : d.transactionDate;
}

std::vector<Event> eventsOf(const BaseTransaction &tx) {
    const TransactionData d = tx.getTransactionData();
    Event e;
    e.wallet = walletOf(d);
    // flatex.at is an Austrian bank: it withholds the KESt.
    e.domestic = RowHash::isMappedDomestic(d.transactionHash) || FlatexNote::isFlatexHash(d.transactionHash);
    e.broker = TrStatement::isTradeRepublicHash(d.transactionHash);
    e.date = taxTime(d);
    e.day = DateUtil::epochDay(e.date);
    e.at = d.transactionDate;
    e.priceDay = dayOf(d.transactionDate);
    e.minute = DateUtil::epochDay(d.transactionDate) * 1440 + d.transactionDate.tm_hour * 60 + d.transactionDate.tm_min;
    const std::string coin = d.currencyType;
    const std::string to = d.toCurrencyType;
    const double amount = static_cast<double>(d.amount);
    const double toAmount = static_cast<double>(d.toAmount);
    const double native = std::fabs(static_cast<double>(d.nativeAmount));
    const std::string nativeCur = nativeCurrencyOf(d);
    e.id = d.transactionId;

    auto make = [&](Kind k, const std::string &c, double q, double v, const std::string &vc) {
        Event x = e;
        x.kind = k;
        x.coin = c;
        x.qty = q;
        x.value = v;
        x.valueCur = vc;
        return x;
    };
    auto skip = [&](const std::string &why) {
        Event x = e;
        x.kind = Kind::Skip;
        x.skipped = why;
        return std::vector<Event>{x};
    };

    // A sale into a fiat to-side: its proceeds (before any tax a mapped or
    // flatex row took off, the native is after it) in [cur].
    const bool isMapped = RowHash::isMapped(d.transactionHash);
    double sold = to == "EUR" ? toAmount : native;
    if (isMapped && to != "EUR") {
        // The to-side stays in the file's currency; the native may be
        // converted ("EUR (USD -109.5)"): its rate is the row's.
        const double before = convertedFrom(d.notes, to);
        if (to == nativeCur) sold = toAmount;
        else if (before > 0) sold = toAmount * native / before;
    }
    const std::string cur = to == "EUR" ? "EUR" : nativeCur;
    // What a coin sale brought before its fee: at the 27.5 % rate no cost may
    // be deducted from it (§ 20 Abs 2 EStG). The tag is in the to-side's
    // currency, so it scales whatever currency the value is in.
    const double coinFee = IdUtil::isIsin(coin) ? 0.0 : notesFee(d.notes);
    const double beforeFee = coinFee > 0 && toAmount > 0 ? (toAmount + coinFee) / toAmount : 1.0;
    if (IdUtil::isIsin(coin)) {
        // A security: bought (a positive purchase), sold (a negative manual
        // purchase or the broker's sale with its EUR proceeds). The order
        // fee is neither cost nor a deduction from the proceeds (§ 27a Abs 4
        // Z 2, § 20 Abs 2 EStG): the broker's amounts are taken without it.
        const double fee = notesFee(d.notes);
        switch (tx.getTransactionType()) {
            case crypto_purchase:
                if (amount > 0) return {make(Kind::SecBuy, coin, amount, std::max(0.0, native - fee), nativeCur)};
                if (amount < 0) return {make(Kind::SecSell, coin, -amount, native + fee, nativeCur)};
                return {};
            case crypto_viban_exchange: {
                Event x = make(Kind::SecSell, coin, std::fabs(amount), sold + fee, cur);
                x.statementSale = d.transactionHash.rfind(TrStatement::kStatementTag, 0) == 0;
                // A flatex or mapped sale: its proceeds before the KESt (to-side), the cash after it (native).
                if ((isMapped || FlatexNote::isFlatexHash(d.transactionHash)) && sold - native > 0.005) {
                    Event tax = make(Kind::TaxPaid, "EUR", 0, sold - native, cur);
                    tax.brokerTaxRow = true;
                    return {x, tax};
                }
                return {x};
            }
            case stock_split:
                if (amount > 0) {
                    Event x = make(Kind::SecBuy, coin, amount, 0, "EUR");
                    x.split = true;
                    return {x};
                }
                return amount < 0 ? skip(d.transactionTypeString) : std::vector<Event>{};
            case crypto_earn_interest_paid:
            case admin_wallet_credited:
            case crypto_airdrop_credited:
            case crypto_bounty_credited:
            case crypto_gift_received:
            case referral_card_cashback:
                // New or free shares cost nothing: the average cost spreads over them.
                if (amount > 0) return {make(Kind::SecBuy, coin, amount, 0, "EUR")};
                return amount < 0 ? skip(d.transactionTypeString) : std::vector<Event>{};
            default:
                // Shares moved in or out without their cost: named, not guessed.
                return amount != 0 ? skip(d.transactionTypeString.empty() ? "unknown" : d.transactionTypeString)
                                   : std::vector<Event>{};
        }
    }
    // Income names its security: a fund's distribution is reported apart.
    static const std::regex isinIn("[A-Z]{2}[A-Z0-9]{9}[0-9]");
    {
        std::smatch m;
        if (std::regex_search(d.description, m, isinIn)) {
            e.named = m.str();
        }
    }
    // A mapped file's cash income and tax rows (gross, the tax its own row).
    const std::string mapped = isFiat(coin) && !IdUtil::isIsin(coin) ? RowHash::mappedKind(d.transactionHash) : std::string();
    if (mapped == "DIVIDEND" || mapped == "INTEREST") {
        return {make(mapped == "DIVIDEND" ? Kind::Dividend : Kind::Interest, "EUR", 0, amount, coin.empty() ? "EUR" : coin)};
    }
    if (mapped == "TAX") {
        Event x = make(Kind::TaxPaid, "EUR", 0, -amount, coin.empty() ? "EUR" : coin);
        x.brokerTaxRow = true;
        return {x};
    }
    const std::string broker = brokerKindOf(d, tx.getTransactionTypeString());
    // A debit typed "Ertrag" (TR's "Dividend equivalent") is the KESt the
    // broker withholds on a fund's deemed distribution - tax paid, not a
    // negative dividend.
    if (broker == "Ertrag" && amount < 0) {
        // "Dividend equivalent for ISIN IE00...": the fund it was for.
        std::smatch m;
        const std::string fund = std::regex_search(d.description, m, isinIn) ? m.str() : "EUR";
        Event x = make(Kind::TaxPaid, fund, 0, -amount, "EUR");
        x.deemedTax = true;
        return {x};
    }
    // "(brutto)": the transaction export's gross income, its tax a row of its own.
    if (broker == "Ertrag" || broker == "Ertrag (brutto)") {
        Event x = make(Kind::Dividend, "EUR", 0, amount, "EUR");
        x.net = broker == "Ertrag";
        return {x};
    }
    if (broker == "Zinsen" || broker == "Zinsen (brutto)") {
        Event x = make(Kind::Interest, "EUR", 0, amount, "EUR");
        x.net = broker == "Zinsen";
        return {x};
    }
    if (broker == "Steuern") {
        Event x = make(Kind::TaxPaid, "EUR", 0, -amount, "EUR");
        x.brokerTaxRow = true;
        return {x};
    }

    switch (tx.getTransactionType()) {
        case crypto_purchase:
            if (isFiat(coin)) return {};
            if (!to.empty() && isFiat(to) && toAmount > 0) {
                // BlockPit trade against fiat: signed amount, fiat to-side.
                if (amount >= 0) return {make(Kind::Buy, coin, amount, toAmount, to)};
                return {make(Kind::Sell, coin, -amount, toAmount * beforeFee, to)};
            }
            // A negative purchase is a sale (a manual Sell): its native is the proceeds.
            if (amount < 0) return {make(Kind::Sell, coin, -amount, native, nativeCur)};
            if (amount == 0) return skip("crypto_purchase");
            return {make(Kind::Buy, coin, amount, native, nativeCur)};
        case viban_purchase:
            if (to.empty() || isFiat(to) || toAmount <= 0) return skip("viban_purchase");
            return {make(Kind::Buy, to, toAmount, coin == "EUR" ? std::fabs(amount) : native,
                         coin == "EUR" ? "EUR" : nativeCur)};
        case crypto_viban_exchange:
            if (isFiat(coin)) return {};
            if (isMapped && sold - native > 0.005) {
                Event tax = make(Kind::TaxPaid, coin, 0, sold - native, cur);
                tax.cryptoTax = true;
                return {make(Kind::Sell, coin, std::fabs(amount), sold * beforeFee, cur), tax};
            }
            return {make(Kind::Sell, coin, std::fabs(amount), sold * beforeFee, cur)};
        case crypto_withdrawal:
            if (isFiat(coin)) return {};
            return {make(Kind::TransferOut, coin, std::fabs(amount), 0, "")};
        case crypto_deposit:
            if (isFiat(coin)) return {};
            // CDC carries the arrival value; BlockPit does not.
            return {make(Kind::TransferIn, coin, std::fabs(amount), native, native > 0 ? nativeCur : "")};
        case crypto_transfer:
            if (isFiat(coin)) return {};
            // Crypto.com names the value of a transfer between app users too.
            if (amount >= 0) return {make(Kind::TransferIn, coin, amount, native, native > 0 ? nativeCur : "")};
            return {make(Kind::TransferOut, coin, -amount, 0, "")};
        case stock_split:
            // The new shares at 0 €: the basis spreads over them (a moving
            // average halves on a 2:1 split); no price needed, no income.
            if (isFiat(coin) || amount <= 0) return {};
            {
                Event x = make(Kind::TransferIn, coin, amount, 0, "EUR");
                x.split = true;
                return {x};
            }
        case crypto_earn_interest_paid:
            if (isFiat(coin)) return {};
            if (amount > 0 && isLendingIncome(d, e.day)) {
                // CDC carries the value on arrival; BlockPit does not (a PX price).
                return {make(Kind::Income, coin, amount, native, native > 0 ? nativeCur : "")};
            }
            if (amount < 0) return {make(Kind::TransferOut, coin, -amount, 0, "")};
            return {make(Kind::Reward, coin, amount, 0, "")};
        case supercharger_reward_to_app_credited:
            // Paid for leaving CRO with the platform, no service to a chain.
            if (!isFiat(coin) && amount > 0 && e.day >= kOldRegimeEndDay && !RowHash::isManual(d.transactionHash))
                return {make(Kind::Income, coin, amount, native, native > 0 ? nativeCur : "")};
            [[fallthrough]];
        case referral_card_cashback:
        case reimbursement:
        case admin_wallet_credited:
        case crypto_airdrop_credited:
        case crypto_bounty_credited:
        case crypto_gift_received:
            if (isFiat(coin)) return {};
            if (amount < 0) return {make(Kind::TransferOut, coin, -amount, 0, "")};
            return {make(Kind::Reward, coin, amount, 0, "")};
        case card_cashback_reverted:
            if (isFiat(coin)) return {};
            return {make(Kind::TransferOut, coin, std::fabs(amount), 0, "")};
        case crypto_wallet_swap_debited:
        case dust_conversion_debited:
            if (isFiat(coin)) return {};
            return {make(Kind::SwapOut, coin, std::fabs(amount), 0, "")};
        case crypto_wallet_swap_credited:
        case dust_conversion_credited:
            if (isFiat(coin)) return {};
            return {make(Kind::SwapIn, coin, std::fabs(amount), 0, "")};
        case supercharger_deposit:
        case supercharger_withdrawal:
        case crypto_earn_program_created:
        case crypto_earn_program_withdrawn:
        case lockup_lock:
        case rewards_platform_deposit_credited:
            return {};   // moves inside the exchange
        case STRING:
            if (!to.empty() && toAmount > 0 && !coin.empty()) {
                if (isFiat(to)) {
                    if (isFiat(coin)) return {};
                    return {make(Kind::Buy, coin, std::fabs(amount), toAmount, to)};
                }
                if (isFiat(coin)) return {make(Kind::Sell, to, toAmount, std::fabs(amount), coin)};
                if (to == coin) {
                    // A coin into itself (Kraken's staked ETH2.S is ETH) is no
                    // disposal: the lots keep their days and cost. What is
                    // missing after it was the fee, what is more came for free.
                    const double more = std::fabs(amount) - toAmount;
                    if (std::fabs(more) <= 1e-9 * toAmount) return {};
                    if (more > 0) return {make(Kind::Reward, coin, more, 0, "")};
                    Event x = make(Kind::TransferOut, coin, -more, 0, "");
                    x.cost = true;
                    return {x};
                }
                // BlockPit crypto -> crypto: the out leg first.
                return {make(Kind::SwapOut, to, toAmount, 0, ""), make(Kind::SwapIn, coin, std::fabs(amount), 0, "")};
            }
            if (isFiat(coin)) return {};
            if (d.source == RowSourceTag::kCdc) {
                // Paying with a coin sells it at what it bought.
                if (amount < 0 && (d.transactionTypeString == "card_top_up" || d.transactionTypeString == "crypto_payment"))
                    return {make(Kind::Sell, coin, -amount, native, nativeCur)};
                if (isCdcLockKind(d.transactionTypeString)) return {};
            }
            if (amount < 0 && (d.transactionTypeString == "Fee" || d.transactionTypeString == "Lost")) {
                // A network fee or a lost balance: the coins leave the lots
                // at their cost, with no proceeds and no price needed.
                Event x = make(Kind::TransferOut, coin, -amount, 0, "");
                x.cost = true;
                return {x};
            }
            return skip(d.transactionTypeString.empty() ? "unknown" : d.transactionTypeString);
        default:
            if (isFiat(coin)) return {};
            return skip(d.transactionTypeString.empty() ? "unknown" : d.transactionTypeString);
    }
}

//! Bitpanda's shares, ETFs and metals follow neither the crypto rules nor,
//! without an ISIN, the securities' ones: [events] of one row without them.
//! What would count in a year (a sale, a gift) stays as LeftOut; a coin
//! traded against such an asset is bought or sold at its market value.
std::vector<Event> withoutNonCoins(std::vector<Event> events, const std::set<std::string> &nonCoins) {
    const auto leftOut = [&](const Event &e) { return nonCoins.count(e.coin) > 0; };
    if (std::none_of(events.begin(), events.end(), leftOut)) return events;
    std::vector<Event> out;
    for (auto &e: events) {
        if (leftOut(e)) {
            if (e.kind != Kind::Sell && e.kind != Kind::SwapOut && e.kind != Kind::Reward && e.kind != Kind::Income) continue;
            e.kind = Kind::LeftOut;
        } else if (e.kind == Kind::SwapIn) {
            e.kind = Kind::Buy;
        } else if (e.kind == Kind::SwapOut) {
            e.kind = Kind::Sell;
        }
        out.push_back(std::move(e));
    }
    return out;
}

//! How far apart a withdrawal and its deposit may be, and how much less may
//! arrive (the network fee), for the two to be one move between own wallets.
constexpr long long kMoveWindowMinutes = 48 * 60;
constexpr double kMoveFeeShare = 0.02;
//! A deposit this close to its withdrawal may lack more: a small transfer's
//! network fee (0.00002 BTC on 0.0003 BTC). The save keeps no fee amount,
//! so the rule cannot read the withdrawal's own fee.
constexpr long long kQuickMoveMinutes = 15;
constexpr double kQuickMoveFeeShare = 0.10;

//! Pairs withdrawals with deposits of the same coin that fit the window and
//! the fee share, the closest in time first: a move keeps the coins' lots
//! (acquisition day, basis), so the deposit is dropped and the withdrawal
//! only takes out what the fee cost. Unpaired legs stay transfers, and so
//! does a deposit the user marked as someone else's.
void pairMoves(std::vector<Event> &events, const std::vector<Received> &received) {
    std::map<std::string, std::vector<size_t>> deposits;
    for (size_t i = 0; i < events.size(); ++i) {
        const Event &in = events[i];
        if (in.kind == Kind::TransferIn && !in.split && markOf(received, in) == nullptr) deposits[in.coin].push_back(i);
    }
    std::vector<std::tuple<long long, size_t, size_t>> fits;   // gap, withdrawal, deposit
    for (size_t o = 0; o < events.size(); ++o) {
        const Event &out = events[o];
        if (out.kind != Kind::TransferOut || out.cost || out.qty <= 0) continue;
        const auto of = deposits.find(out.coin);
        if (of == deposits.end()) continue;
        for (size_t i: of->second) {
            const Event &in = events[i];
            const long long gap = std::llabs(in.minute - out.minute);
            if (gap > kMoveWindowMinutes) continue;
            const double feeShare = gap <= kQuickMoveMinutes ? kQuickMoveFeeShare : kMoveFeeShare;
            if (in.qty > out.qty * (1 + 1e-9) || out.qty - in.qty > feeShare * out.qty) continue;
            fits.emplace_back(gap, o, i);
        }
    }
    std::sort(fits.begin(), fits.end());
    for (const auto &[gap, o, i]: fits) {
        Event &out = events[o];
        Event &in = events[i];
        if (out.moved || in.moved) continue;
        in.kind = Kind::Ignore;
        in.moved = true;
        out.moved = true;
        out.moveQty = in.qty;
        out.moveTo = in.wallet;
        out.qty = std::max(0.0, out.qty - in.qty);
    }
}

//! A coin merged into itself in two rows (BlockPit's "Merger Crypto") is no
//! disposal, like the one-row swap in [eventsOf]: its legs become a move, so
//! the lots keep their days and cost. What is missing after it was the fee,
//! what is more came for free - unless another coin's leg has no partner of
//! its own: then the difference belongs to that coin and it stays a swap.
void pairSelfSwaps(std::vector<Event> &events, const std::function<bool(const Event &)> &separate) {
    struct Legs {
        std::vector<size_t> outs, ins;
        double out = 0, in = 0;
    };
    std::map<std::pair<long long, std::string>, std::map<std::string, Legs>> groups;   // minute + wallet -> coin
    for (size_t i = 0; i < events.size(); ++i) {
        const Event &e = events[i];
        if (!separate(e)) continue;
        Legs &legs = groups[{e.minute, e.wallet}][e.coin];
        const bool out = e.kind == Kind::SwapOut;
        (out ? legs.outs : legs.ins).push_back(i);
        (out ? legs.out : legs.in) += e.qty;
    }
    for (const auto &[key, coins]: groups) {
        bool otherOut = false, otherIn = false;
        for (const auto &[coin, legs]: coins) {
            otherOut = otherOut || (legs.ins.empty() && !legs.outs.empty());
            otherIn = otherIn || (legs.outs.empty() && !legs.ins.empty());
        }
        for (const auto &[coin, legs]: coins) {
            if (legs.outs.empty() || legs.ins.empty()) continue;
            const double more = legs.in - legs.out;
            const bool same = std::fabs(more) <= 1e-9 * legs.in;
            if (!same && otherOut != otherIn) continue;
            for (const size_t i: legs.outs) {
                events[i].kind = Kind::TransferOut;
                events[i].moved = true;
                events[i].qty = 0;
            }
            for (const size_t i: legs.ins) {
                events[i].kind = Kind::Ignore;
                events[i].moved = true;
            }
            if (same) continue;
            Event &rest = events[more > 0 ? legs.ins.back() : legs.outs.back()];
            rest.qty = std::fabs(more);
            if (more > 0) {
                rest.kind = Kind::Reward;
                rest.moved = false;
            }
        }
    }
}

} // namespace

const Received *markOf(const std::vector<Received> &received, const Event &e) {
    if (received.empty()) return nullptr;
    char minute[64]; // room for any int tm field, not only real dates
    std::snprintf(minute, sizeof(minute), "%04d-%02d-%02d %02d:%02d", e.at.tm_year + 1900,
                  e.at.tm_mon + 1, e.at.tm_mday, e.at.tm_hour, e.at.tm_min);
    // The app knows the row's amount to 6 decimals only: the nearest mark within that rounding.
    const Received *best = nullptr;
    for (const auto &r: received) {
        const double off = std::fabs(r.amount - e.qty);
        if (r.coin != e.coin || r.minute != minute || off > 5.1e-7 + 1e-9 * r.amount) continue;
        if (best == nullptr || off < std::fabs(best->amount - e.qty)) best = &r;
    }
    return best;
}

std::vector<Event> allEvents(const std::vector<BaseTransaction> &rows, const std::vector<Received> &received,
                             const AssetKinds &kinds) {
    std::vector<Event> events;
    const std::set<std::string> nonCoins = Bitpanda::nonCoins(rows);
    for (const auto &tx: rows) {
        std::vector<Event> own = eventsOf(tx);
        if (const TransactionData d = tx.getTransactionData(); Bitpanda::holdsRow(d)) {
            const bool withheld = taxTime(d).tm_year + 1900 >= kCryptoWithheldFromYear;
            const double tax = notesWithheld(d.notes);
            if (!own.empty() && tax != 0.0) {
                Event paid = own.back();
                paid.kind = Kind::TaxPaid;
                paid.value = tax;
                paid.valueCur = d.toCurrencyType.empty() || !isFiat(d.toCurrencyType) ? "EUR" : d.toCurrencyType;
                paid.cryptoTax = true;
                own.push_back(std::move(paid));
            }
            for (auto &e: own) {
                e.domestic = withheld;
                e.taxUnknown = withheld && d.source != RowSourceTag::kBitpanda;
            }
            own = withoutNonCoins(std::move(own), nonCoins);
        }
        for (auto &e: own) {
            const auto kind = kinds.find(e.named);
            e.fund = kind != kinds.end() ? kind->second == AssetKind::Fund : IdUtil::isFundIsin(e.named);
            events.push_back(std::move(e));
        }
    }
    // Chronological by the second, not by the file (an export may be newest
    // first). A swap written as two rows shares its minute only: its in leg
    // waits for the minute's last out leg.
    std::map<int, int> legs;   // row id -> out (1) and in (2) legs
    std::map<long long, int> lastOut;
    for (const auto &e: events) {
        if (e.kind == Kind::SwapOut) legs[e.id] |= 1;
        if (e.kind == Kind::SwapIn) legs[e.id] |= 2;
    }
    const auto separate = [&](const Event &e) {
        const auto it = legs.find(e.id);
        return (e.kind == Kind::SwapIn || e.kind == Kind::SwapOut) && it != legs.end() && it->second != 3;
    };
    for (const auto &e: events)
        if (e.kind == Kind::SwapOut && separate(e))
            lastOut[e.minute] = std::max(lastOut[e.minute], e.date.tm_sec);
    std::vector<std::pair<std::tuple<long long, int, int>, size_t>> order;
    order.reserve(events.size());
    for (size_t i = 0; i < events.size(); ++i) {
        const Event &e = events[i];
        const bool waits = e.kind == Kind::SwapIn && separate(e);
        const auto out = lastOut.find(e.minute);
        const int second = waits && out != lastOut.end() ? std::max(e.date.tm_sec, out->second) : e.date.tm_sec;
        order.push_back({{e.minute, second, waits ? 1 : 0}, i});
    }
    std::sort(order.begin(), order.end());   // the index keeps equal times in file order
    std::vector<Event> sorted;
    sorted.reserve(events.size());
    for (const auto &[time, i]: order) sorted.push_back(std::move(events[i]));
    events = std::move(sorted);
    pairSelfSwaps(events, separate);
    pairMoves(events, received);
    return events;
}

} // namespace Tax::detail
