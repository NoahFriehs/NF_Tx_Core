// See FlowAnalysis.h for the contract.

#include "FlowAnalysis.h"

#include "Bank.h"
#include "Depot.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>

#include "MappedCsv.h"
#include "RowSource.h"
#include "SheetSerde.h"
#include "Spending.h"
#include "Util/Cents.h"
#include "Util/Date.h"
#include "Util/Text.h"
#include "Util/Util.h"

namespace Flow {
namespace {

//! The exact-match and cover window around a bank row (days, both sides).
constexpr long long kMatchDays = 7;
//! A card payment settles on its day or up to this many days later.
constexpr long long kSettleDays = 5;
//! The manual-link candidates' window.
constexpr long long kCandidateDays = 14;
//! A cover link must reach this share of the bank amount: a transfer fee's
//! gap, not a broker row that merely sits near a bill's amount.
constexpr double kMinCover = 0.98;
//! A partner's other rows count as investments only after this many direct
//! links to it (one of them exact or taught): one coincidental match must
//! not turn a landlord's every rent into an investment.
constexpr int kPartnerLinks = 2;
//! ... and only when at least this share of its outflows inside the linked
//! account's span were linked directly: a friend paid 50 EUR now and then
//! meets a savings plan's 50 EUR by chance, a broker meets it every time.
constexpr double kPartnerShare = 0.5;
//! An EUR deposit and an equal withdrawal this close are money moved between
//! two exchange accounts (or a manual balancing pair), not bank money.
constexpr long long kHopDays = 2;
//! One person's name on this many IBANs is asked about: the user's own accounts?
constexpr size_t kSuggestIbans = 3;
constexpr size_t kMaxCandidates = 20;

//! A word of a bank text; [whole] = never as a part of another word
//! ("Netznutzungsentgelt", "Störungsbehebung", "bargeldlos").
struct Word {
    const char *text;
    bool whole = false;
};
const Word kFeeWords[] = {{"bankgebühr"}, {"kontoführung"}, {"kontofuehrung"}, {"kontoentgelt"}, {"buchungsentgelt"},
                          {"kartenentgelt"}, {"überweisungsentgelt"}, {"entgelt", true}, {"spesen"}, {"sollzinsen"},
                          {"überziehungszinsen"}, {"ueberziehungszinsen"}, {"dispozinsen"}, {"kartengebühr"},
                          {"jahresgebühr"}};
const Word kCashWords[] = {{"geldautomat"}, {"bargeld", true}, {"bargeldbehebung"}, {"bargeldabhebung"},
                           {"bargeldauszahlung"}, {"geldbehebung"}, {"behebung", true}, {"bankomat"}, {"atm "},
                           {"cash withdrawal"}, {"sb-auszahlung"}};
//! The Sparkasse's text of a cash machine starts with the word and the
//! machine's number; elsewhere in a text it is a vending machine.
const std::string kMachineStart = "automat ";

enum class Role { Deposit, Payout, Buy };

//! A row at a broker / exchange a bank row may link to.
struct Other {
    std::string key;
    long long day = 0;
    long long cents = 0;   // signed: a deposit / buy > 0, a payout < 0
    std::string source;
    //! The account the row sits in (Depot.h): one export holds several
    //! exchanges, and one exchange can stand in two exports.
    std::string depot;
    std::string text;
    Role role = Role::Deposit;
    size_t order = 0;
    bool used = false;
};

//! A card payment or top-up a bank row may settle.
struct CardPay {
    std::string key;
    std::string merchant;   // Spending::merchantKey
    long long day = 0;
    long long cents = 0;    // > 0
    bool curve = false;
    bool topUp = false;
    std::string source;
    bool used = false;
};

struct BankRow {
    std::string key;
    int transactionId = 0;
    std::string account;      // the bank account (the row's wallet)
    long long day = 0;
    long long cents = 0;
    std::string partner;      // the name, else the text
    std::string purpose;      // the row's text
    std::string partnerKey;   // the IBAN, else the merchant key of the partner
    std::string iban, mandate, creditor;
    bool viaCurve = false;  // Curve routed it to [partner]
    bool unrated = false;   // in another currency, no EUR rate for its day
    Kind kind = Kind::Unknown;
    std::string how;
    bool settled = false;
    bool refund = false;
    std::vector<const Other *> others;
    const CardPay *card = nullptr;
    long long otherCents = 0;
    std::string destination;
    std::string taughtId;
    bool rejected = false;
    const OwnAccountUse *own = nullptr;   // the partner IBAN is another account of the user
    std::string ownDepot;     // the depot that account belongs to; "" = none known
};

long long centsOf(long double v) { return Cents::of(static_cast<double>(v)); }

std::string money(long long cents) { return SheetSerde::formatCents(static_cast<double>(cents) / 100.0); }

long long dayOf(const std::tm &t) { return DateUtil::epochDay(t); }

int monthIndexOfDay(long long day) {
    int y, m, d;
    DateUtil::civilFromEpochDay(day, y, m, d);
    return y * 12 + m - 1;
}

std::string monthText(int index) { return DateUtil::isoMonth(index / 12, index % 12 + 1); }

std::string normalizeIban(const std::string &s) {
    std::string out;
    for (char c: s)
        if (c != ' ') out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

std::string tagOf(const BaseTransaction &tx, bool card) {
    return tx.getSource().empty()
           ? guessRowSource(tx.getTransactionHash(), tx.getNotes(), tx.getTransactionTypeString(), card)
           : tx.getSource();
}

//! The row's source tag; a mapped row adds its profile ("mapped:<profile>").
std::string sourceOf(const BaseTransaction &tx, bool card) {
    const std::string &hash = tx.getTransactionHash();
    std::string tag = tagOf(tx, card);
    if (tag == RowSourceTag::kMapped && RowHash::isMapped(hash)) {
        const size_t from = hash.find(':') + 1;
        const size_t to = hash.find(':', from);
        if (to != std::string::npos) tag += ":" + hash.substr(from, to - from);
    }
    return tag;
}

std::string stampOf(const std::tm &t, const std::string &source) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                  t.tm_hour, t.tm_min, t.tm_sec);
    return source + "@" + buf;
}

template <size_t N>
bool hasWord(const std::string &lowered, const Word (&words)[N]) {
    return std::any_of(std::begin(words), std::end(words), [&](const Word &w) {
        return w.whole ? TextUtil::containsWord(lowered, w.text) : lowered.find(w.text) != std::string::npos;
    });
}

bool cashMachine(const std::string &lowered) {
    return lowered.size() > kMachineStart.size() && lowered.rfind(kMachineStart, 0) == 0 &&
           std::isdigit(static_cast<unsigned char>(lowered[kMachineStart.size()]));
}

double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

//! True for a cash row that never moved between the bank and the broker: what
//! the broker's card paid or got back, a fee, a tax, an order's cash. It is
//! booked like a payout (its native is its amount), only its kind tells.
bool staysAtBroker(const BaseTransaction &tx, const std::string &source) {
    const std::string kind = RowHash::mappedKind(tx.getTransactionHash());
    if (kind == "FEE" || kind == "TAX" || kind == "CARD") return true;
    const std::string &type = tx.getTransactionTypeString();
    return source == RowSourceTag::kTradeRepublic &&
           (type == "Trade Republic Kartentransaktion" || type == "Trade Republic Handel");
}

//! The broker / exchange rows: deposits and payouts of EUR cash that are no
//! trade's cash leg, and buys no cash leg of the same source paid for.
std::vector<Other> othersOf(const std::vector<BaseTransaction> &ledger, const Depot::Names &names) {
    std::set<std::string> tradeStamps, cashStamps;
    // A mapped row names its kind. A file with days only gives every row of a
    // day one stamp: there a deposit must not pass for a trade's cash leg.
    const auto transfer = [](const BaseTransaction &tx) {
        const std::string kind = RowHash::mappedKind(tx.getTransactionHash());
        return kind == "DEPOSIT" || kind == "WITHDRAWAL";
    };
    for (const auto &tx: ledger) {
        if (tx.getSource() == RowSourceTag::kBank || transfer(tx)) continue;
        const std::string stamp = stampOf(tx.getTransactionData().transactionDate, sourceOf(tx, false));
        (BaseTransaction::isFiatCurrency(tx.getCurrencyType()) ? cashStamps : tradeStamps).insert(stamp);
    }
    std::vector<Other> out;
    size_t order = 0;
    for (const auto &tx: ledger) {
        ++order;
        if (tx.getSource() == RowSourceTag::kBank || tx.isExcludedFromTotals()) continue;
        const TransactionData d = tx.getTransactionData();
        Other o;
        o.order = order;
        o.source = sourceOf(tx, false);
        const bool blockPit = o.source == RowSourceTag::kBlockPit;
        o.depot = Depot::named(Depot::keyOf(d), names);
        o.text = d.description;
        o.day = dayOf(d.transactionDate);
        const std::string stamp = stampOf(d.transactionDate, o.source);
        // BlockPit's EUR transfers carry no native amount: the label says
        // money in or out, the sign which.
        const bool blockPitTransfer =
                blockPit && (d.transactionTypeOrdinal == crypto_transfer || d.transactionTypeOrdinal == crypto_deposit ||
                             d.transactionTypeOrdinal == crypto_withdrawal);
        if (d.currencyType == "EUR") {
            if (tradeStamps.count(stamp) > 0 && !transfer(tx)) continue;   // a trade's cash leg
            if (staysAtBroker(tx, o.source)) continue;
            // Earnings put no money in (their "spent" is 0).
            if (blockPitTransfer) o.role = d.amount > 0 ? Role::Deposit : Role::Payout;
            // Bitpanda's own rows carry none either; only a deposit or a
            // withdrawal touches the bank (a transfer stays at Bitpanda).
            else if (o.source == RowSourceTag::kBitpanda && d.transactionTypeOrdinal == crypto_deposit) o.role = Role::Deposit;
            else if (o.source == RowSourceTag::kBitpanda && d.transactionTypeOrdinal == crypto_withdrawal) o.role = Role::Payout;
            else if (d.amount > 0 && d.nativeAmount > 0) o.role = Role::Deposit;
            else if (d.amount < 0 && d.nativeAmount < 0) o.role = Role::Payout;
            else continue;
            o.cents = centsOf(d.amount);
        } else if (!BaseTransaction::isFiatCurrency(d.currencyType)) {
            if (d.transactionTypeOrdinal != crypto_purchase || d.amount <= 0 || d.nativeAmount <= 0) continue;
            if (cashStamps.count(stamp) > 0) continue;   // paid from the broker's cash
            const std::string native = rowNotesCurrency(d.transactionHash, d.notes);
            if (!native.empty() && native != "EUR") continue;
            o.role = Role::Buy;
            o.depot = Depot::named(Depot::payerOf(d), names);   // the money's place, not the coin's
            o.cents = centsOf(d.nativeAmount);
        } else {
            continue;
        }
        if (o.cents == 0) continue;
        o.key = rowKey(tx);
        out.push_back(std::move(o));
    }
    // An account the bank pays EUR into buys from that cash: its buys are
    // the deposits' money, not more of it.
    std::set<std::string> funded;
    for (const auto &o: out)
        if (o.role == Role::Deposit) funded.insert(o.depot);
    out.erase(std::remove_if(out.begin(), out.end(),
                             [&](const Other &o) { return o.role == Role::Buy && funded.count(o.depot) > 0; }),
              out.end());
    // BlockPit EUR hops: a withdrawal and an equal deposit within days.
    std::vector<bool> hop(out.size(), false);
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i].role != Role::Payout || out[i].source != RowSourceTag::kBlockPit) continue;
        for (size_t j = 0; j < out.size(); ++j) {
            const Other &in = out[j];
            if (hop[j] || in.role != Role::Deposit || in.source != RowSourceTag::kBlockPit ||
                in.cents != -out[i].cents || std::llabs(in.day - out[i].day) > kHopDays)
                continue;
            hop[i] = hop[j] = true;
            break;
        }
    }
    std::vector<Other> kept;
    for (size_t i = 0; i < out.size(); ++i)
        if (!hop[i]) kept.push_back(std::move(out[i]));
    return kept;
}

std::vector<CardPay> cardPaysOf(const std::vector<BaseTransaction> &card) {
    std::vector<CardPay> out;
    // What a broker's card paid through Curve: one payment, and no bank row's.
    std::set<int> repeated, brokerPaid;
    for (const auto &[row, curve]: Spending::keptCurvePairs(card)) {
        repeated.insert(row->getTransactionId());
        brokerPaid.insert(curve->getTransactionId());
    }
    for (const auto &tx: card) {
        if (tx.getSource() == RowSourceTag::kBank || tx.isExcludedFromTotals() || repeated.count(tx.getTransactionId()) > 0) continue;
        const TransactionData d = tx.getTransactionData();
        CardPay p;
        p.key = rowKey(tx);
        p.day = dayOf(d.transactionDate);
        p.source = sourceOf(tx, true);
        if (d.transactionTypeString == "EUR -> EUR") {
            // A card top-up: the money arrives on the card.
            if (d.amount <= 0) continue;
            p.topUp = true;
            p.cents = centsOf(d.amount);
            out.push_back(std::move(p));
            continue;
        }
        const auto rows = Spending::rowsFrom({tx});
        if (rows.empty() || rows.front().eur <= 0) continue;
        p.cents = centsOf(rows.front().eur);
        p.merchant = rows.front().key;
        p.curve = p.source == RowSourceTag::kCurve;
        p.used = brokerPaid.count(tx.getTransactionId()) > 0;
        out.push_back(std::move(p));
    }
    return out;
}

std::vector<BankRow> bankRowsOf(const std::vector<BaseTransaction> &card, std::set<std::string> &own,
                                size_t &unrated) {
    std::vector<BankRow> out;
    for (const auto &tx: card) {
        if (tx.getSource() != RowSourceTag::kBank) continue;
        const TransactionData d = tx.getTransactionData();
        BankRow r;
        r.key = rowKey(tx);
        r.transactionId = tx.getTransactionId();
        r.account = d.transactionTypeString;
        r.day = dayOf(d.transactionDate);
        const auto eur = Bank::eurOf(d);
        r.cents = eur ? centsOf(*eur) : 0;
        r.purpose = d.description;
        const std::string name = MappedCsv::partyValue(d.party, "name");
        const std::string partner = name.empty() ? d.description : name;
        r.partner = Spending::behindCurve(partner, d.description);
        r.viaCurve = r.partner != partner;
        r.iban = normalizeIban(MappedCsv::partyValue(d.party, "iban"));
        r.mandate = MappedCsv::partyValue(d.party, "mandate");
        r.creditor = MappedCsv::partyValue(d.party, "creditor");
        // Behind Curve's one IBAN stand many shops.
        r.partnerKey = r.iban.empty() || r.viaCurve ? Spending::merchantKey(r.partner) : r.iban;
        const std::string account = normalizeIban(MappedCsv::partyValue(d.party, "account"));
        if (!account.empty()) own.insert(account);
        if (!eur) {
            r.unrated = true;
            ++unrated;
        }
        out.push_back(std::move(r));
    }
    std::stable_sort(out.begin(), out.end(), [](const BankRow &a, const BankRow &b) { return a.day < b.day; });
    return out;
}

//! Not classified yet (and with an EUR value).
bool open(const BankRow &r) { return !r.unrated && r.how.empty() && r.kind == Kind::Unknown; }

//! A derived link may still be drawn (the user did not reject one).
bool linkable(const BankRow &r) { return open(r) && !r.rejected; }

void link(BankRow &r, Kind kind, const char *how) {
    r.kind = kind;
    r.how = how;
}

//! A partner who paid in this many months, more than they got, is a payer.
constexpr size_t kPayerMonths = 3;

//! The rows no rule claimed: outflows are spend; an inflow is a refund when
//! the account paid the partner as spend before (that day included) and the
//! amount fits in what is not refunded yet, else income. A regular payer (an
//! employer) refunds nothing, and money back from a broker or an own account
//! refunds no spending.
void bookTheRest(std::vector<BankRow> &rows) {
    struct Partner {
        std::set<int> payingMonths;
        long long in = 0, out = 0, unrefunded = 0;
    };
    std::map<std::string, Partner> partners;
    std::vector<BankRow *> rest;
    for (auto &r: rows) {
        // A purchase a card settled, or one the user marked, can be refunded
        // too; a card top-up is no purchase.
        const bool spent = r.kind == Kind::Spend && r.cents < 0 && r.how != "TOPUP";
        if (r.unrated || (r.kind != Kind::Unknown && !spent)) continue;
        rest.push_back(&r);
        Partner &p = partners[r.partnerKey];
        if (r.cents < 0) {
            p.out -= r.cents;
        } else {
            p.in += r.cents;
            p.payingMonths.insert(monthIndexOfDay(r.day));
        }
    }
    std::stable_sort(rest.begin(), rest.end(), [](const BankRow *x, const BankRow *y) {
        if (x->day != y->day) return x->day < y->day;
        return x->cents < 0 && y->cents >= 0;   // the payment before its refund
    });
    for (BankRow *r: rest) {
        Partner &p = partners[r->partnerKey];
        if (r->cents < 0) {
            r->kind = Kind::Spend;
            p.unrefunded -= r->cents;
            continue;
        }
        const bool payer = p.payingMonths.size() >= kPayerMonths && p.in > p.out;
        r->refund = !r->partnerKey.empty() && !payer && r->cents <= p.unrefunded;
        r->kind = r->refund ? Kind::Spend : Kind::Income;
        if (r->refund) p.unrefunded -= r->cents;
    }
}

//! The whole pass: every bank row classified.
struct Analysis {
    std::vector<BankRow> bank;
    std::vector<Other> others;
    std::vector<CardPay> cards;
    std::vector<SpendRow> cardSpend;
    //! By normalized IBAN; the bank rows point into it.
    std::map<std::string, OwnAccountUse> accounts;
    //! The accounts among them nobody entered -> how they were found.
    std::map<std::string, const char *> found;
    //! The depots the bank pays into by an account known to be theirs.
    std::set<std::string> reached;
    size_t unrated = 0;
};

//! May [r] have paid (or received) [o]? A transfer to a known account of a
//! depot belongs to that depot. And money for a depot whose account is known
//! goes to that account: an equal sum paid to somebody else is no buy there.
//! A booked deposit is proof that money came, by card or from another name too.
bool mayLink(const Analysis &a, const BankRow &r, const Other &o) {
    if (!r.ownDepot.empty()) return o.depot == r.ownDepot;
    return o.role != Role::Buy || a.reached.count(o.depot) == 0;
}

void applyTaught(Analysis &a, const std::vector<Taught> &taught) {
    std::map<std::string, Other *> otherByKey;
    for (auto &o: a.others) otherByKey.emplace(o.key, &o);
    std::map<std::string, const Taught *> byKey;
    for (const auto &t: taught) byKey[t.bankKey] = &t;
    for (auto &r: a.bank) {
        if (r.unrated) continue;
        const auto it = byKey.find(r.key);
        if (it == byKey.end()) continue;
        const Taught &t = *it->second;
        r.taughtId = t.id;
        if (t.rejected) {
            r.rejected = true;
            continue;
        }
        link(r, t.kind, "TAUGHT");
        const auto o = t.otherKey.empty() ? otherByKey.end() : otherByKey.find(t.otherKey);
        if (o != otherByKey.end()) {
            o->second->used = true;
            r.others.push_back(o->second);
            r.otherCents = o->second->cents;
            r.destination = o->second->depot;
        }
    }
}

//! Equal amounts within the window, the closest pair first (then the earlier
//! bank row, then file order): a payment days away must not take the row
//! that the next day's transfer belongs to. [own] = the rows to the user's
//! other accounts, which only take what the other rows left.
void linkExact(Analysis &a, bool own) {
    struct Pair {
        long long gap;
        size_t bank;
        size_t other;
    };
    std::vector<Pair> pairs;
    for (size_t i = 0; i < a.bank.size(); ++i) {
        const BankRow &r = a.bank[i];
        if (!linkable(r) || (r.own != nullptr) != own) continue;
        for (size_t j = 0; j < a.others.size(); ++j) {
            const Other &o = a.others[j];
            if (o.used || o.cents != -r.cents || !mayLink(a, r, o)) continue;
            const long long gap = std::llabs(o.day - r.day);
            if (gap <= kMatchDays) pairs.push_back({gap, i, j});
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [&](const Pair &x, const Pair &y) {
        if (x.gap != y.gap) return x.gap < y.gap;
        if (x.bank != y.bank) return x.bank < y.bank;
        return a.others[x.other].order < a.others[y.other].order;
    });
    for (const Pair &p: pairs) {
        BankRow &r = a.bank[p.bank];
        Other &o = a.others[p.other];
        if (o.used || !r.how.empty()) continue;
        o.used = true;
        link(r, Kind::Invest, "EXACT");
        r.others.push_back(&o);
        r.otherCents = o.cents;
        r.destination = o.depot;
    }
}

//! A Curve debit for several payments: those of one day, else of the
//! shortest run of days (the latest first) in the settlement window that
//! add up to it.
void linkBatch(Analysis &a, BankRow &r) {
    for (long long days = 1; days <= kSettleDays + 1; ++days) {
        for (long long last = r.day; last - days + 1 >= r.day - kSettleDays; --last) {
            long long sum = 0;
            std::vector<CardPay *> batch;
            for (auto &p: a.cards) {
                if (p.used || !p.curve || p.day > last || p.day <= last - days) continue;
                sum += p.cents;
                batch.push_back(&p);
            }
            if (batch.empty() || sum != -r.cents) continue;
            for (auto *p: batch) p->used = true;
            link(r, Kind::Spend, "BATCH");
            r.card = batch.front();
            r.otherCents = sum;
            return;
        }
    }
}

//! The settlement guard: a bank outflow that pays a card payment, a day's
//! Curve payments or a card top-up is the card's money - the card rows are
//! the counted spend.
void linkCards(Analysis &a) {
    for (auto &r: a.bank) {
        if (!linkable(r) || r.own || r.cents >= 0) continue;
        const std::string text = TextUtil::lower(r.purpose + " " + r.partner);
        const bool viaCurve = r.viaCurve || text.find("curve") != std::string::npos || text.find("crv") != std::string::npos;
        const std::string merchant = Spending::merchantKey(r.purpose);
        for (auto &p: a.cards) {
            if (p.used || p.topUp || p.cents != -r.cents) continue;
            if (r.day < p.day || r.day > p.day + kSettleDays) continue;
            if (p.merchant != merchant && !(viaCurve && p.curve)) continue;
            p.used = true;
            link(r, Kind::Spend, "SETTLED");
            r.card = &p;
            r.otherCents = p.cents;
            break;
        }
        if (r.how.empty() && viaCurve) linkBatch(a, r);
    }
    // The closest day first, like the transfers: an equal purchase days
    // before must not take the top-up its own transfer paid.
    struct Pair {
        long long gap;
        BankRow *bank;
        CardPay *card;
    };
    std::vector<Pair> pairs;
    for (auto &r: a.bank) {
        if (!linkable(r) || r.own || r.cents >= 0) continue;
        for (auto &p: a.cards) {
            const long long gap = std::llabs(p.day - r.day);
            if (!p.used && p.topUp && p.cents == -r.cents && gap <= kSettleDays) pairs.push_back({gap, &r, &p});
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [](const Pair &x, const Pair &y) { return x.gap < y.gap; });
    for (const Pair &pair: pairs) {
        BankRow &r = *pair.bank;
        CardPay &p = *pair.card;
        if (!p.used && r.how.empty()) {
            p.used = true;
            link(r, Kind::Spend, "TOPUP");
            r.card = &p;
            r.otherCents = p.cents;
        }
    }
    for (auto &r: a.bank)
        if (r.how == "SETTLED" || r.how == "BATCH" || r.how == "TOPUP") r.settled = true;
}

//! Cover: one broker's deposits / buys within the window that the outflow
//! paid for (at most its amount, at least kMinCover of it).
void linkCover(Analysis &a, bool own) {
    for (auto &r: a.bank) {
        if (!linkable(r) || (r.own != nullptr) != own || r.cents >= 0) continue;
        std::map<std::string, std::vector<Other *>> bySource;
        for (auto &o: a.others) {
            if (o.used || o.role == Role::Payout || std::llabs(o.day - r.day) > kMatchDays || !mayLink(a, r, o)) continue;
            bySource[o.depot].push_back(&o);
        }
        long long bestSum = 0;
        std::vector<Other *> best;
        for (auto &[source, list]: bySource) {
            std::stable_sort(list.begin(), list.end(), [&](const Other *x, const Other *y) {
                return std::llabs(x->day - r.day) < std::llabs(y->day - r.day);
            });
            long long sum = 0;
            std::vector<Other *> picked;
            for (auto *o: list) {
                if (sum + o->cents > -r.cents) continue;
                sum += o->cents;
                picked.push_back(o);
            }
            if (sum > bestSum) {
                bestSum = sum;
                best = picked;
            }
        }
        if (best.empty() || static_cast<double>(bestSum) < kMinCover * static_cast<double>(-r.cents)) continue;
        for (auto *o: best) {
            o->used = true;
            r.others.push_back(o);
        }
        link(r, Kind::Invest, "COVER");
        r.otherCents = bestSum;
        r.destination = best.front()->depot;
    }
}

//! The months (year * 12 + month - 1) a card import covers: from its first
//! to its last payment. A payment typed in or made with the broker's own card
//! is no import of the card an account feeds.
std::set<int> cardMonthsOf(const Analysis &a) {
    std::map<std::string, std::pair<int, int>> spans;
    for (const auto &p: a.cards) {
        if (p.topUp || p.source == RowSourceTag::kManual || p.source == RowSourceTag::kTradeRepublic) continue;
        const int m = monthIndexOfDay(p.day);
        const auto it = spans.emplace(p.source, std::make_pair(m, m)).first;
        it->second = {std::min(it->second.first, m), std::max(it->second.second, m)};
    }
    std::set<int> months;
    for (const auto &[source, span]: spans)
        for (int m = span.first; m <= span.second; ++m) months.insert(m);
    return months;
}

//! The transfers to and from the user's other accounts that no broker row
//! explained, by what the account is for.
void bookOwnAccounts(Analysis &a) {
    const std::set<int> cardMonths = cardMonthsOf(a);
    for (auto &r: a.bank) {
        if (r.own == nullptr || !open(r)) continue;
        if (r.own->use == OwnUse::Invest) {
            r.kind = Kind::Invest;
            // The depot, however the user wrote it: a second destination would part these payments from its trades.
            r.destination = r.ownDepot.empty() ? r.own->label : r.ownDepot;
        } else if (r.own->use == OwnUse::Card && cardMonths.count(monthIndexOfDay(r.day)) == 0) {
            r.kind = Kind::Spend;
            r.refund = r.cents > 0;
        } else {
            r.kind = Kind::Internal;
        }
    }
}

//! [name] in lower case with single spaces.
std::string foldedName(const std::string &name) {
    std::string out;
    for (const char c: TextUtil::lowerLatin(name)) {
        const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
        if (space && (out.empty() || out.back() == ' ')) continue;
        out += space ? ' ' : c;
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

//! Two words or more and no company form at the end.
bool personName(const std::string &folded) {
    return folded.find(' ') != std::string::npos && Spending::merchantKey(folded) == folded;
}

//! A person's name on several IBANs, or on one the user or a file called
//! the user's: theirs, unless every answer so far says otherwise.
bool ownName(const Analysis &a, const std::string &folded, const std::set<std::string> &ibans) {
    if (!personName(folded)) return false;
    size_t mine = 0, notMine = 0;
    for (const auto &iban: ibans) {
        const auto it = a.accounts.find(iban);
        if (it != a.accounts.end()) ++(it->second.use == OwnUse::NotMine ? notMine : mine);
    }
    return mine > 0 || (notMine == 0 && ibans.size() >= kSuggestIbans);
}

//! The depot of the account [iban] by what an imported file named; "" = none.
std::string namedDepot(const std::map<std::string, std::string> &named, const std::string &iban) {
    const auto it = std::find_if(named.begin(), named.end(), [&](const auto &n) {
        const std::string &account = n.first;
        if (std::isalpha(static_cast<unsigned char>(account[0]))) return iban == account;
        return iban.size() > account.size() && iban.compare(iban.size() - account.size(), account.size(), account) == 0;
    });
    return it == named.end() ? std::string{} : it->second;
}

//! The rows to and from the user's other accounts point at them.
void markOwnRows(Analysis &a, const std::map<std::string, std::string> &named, const Depot::Names &names) {
    std::map<std::string, std::string> depotOf;   // folded name -> depot
    for (const auto &o: a.others) depotOf.emplace(foldedName(o.depot), o.depot);
    for (auto &r: a.bank) {
        const auto it = a.accounts.find(r.iban);
        if (r.iban.empty() || it == a.accounts.end() || it->second.use == OwnUse::NotMine) continue;
        r.own = &it->second;
        if (r.own->use != OwnUse::Invest) continue;
        // The user's label may name the depot ("Flatex", "Trade Republic"); else the file that named the account does.
        auto depot = depotOf.find(foldedName(r.own->label));
        if (depot == depotOf.end()) depot = depotOf.find(foldedName(Depot::named(Depot::ofIntegration(r.own->label), names)));
        if (depot == depotOf.end()) depot = depotOf.find(foldedName(namedDepot(named, r.iban)));
        if (depot == depotOf.end()) continue;
        r.ownDepot = depot->second;
        a.reached.insert(r.ownDepot);
    }
}

//! The partners whose IBAN an imported file named as the user's.
void addNamedAccounts(Analysis &a, const std::map<std::string, std::string> &named) {
    for (const auto &r: a.bank) {
        if (r.iban.empty() || a.accounts.count(r.iban) > 0) continue;
        const std::string depot = namedDepot(named, r.iban);
        if (depot.empty()) continue;
        a.accounts[r.iban] = {OwnUse::Invest, depot};
        a.found[r.iban] = "FILE";
    }
}

//! The accounts under the user's own name whose exact links all go to one
//! depot and are at least kPartnerShare of what the account got while that
//! depot was fed: among many transfers two amounts meet a broker's by chance.
void addLinkedAccounts(Analysis &a) {
    std::map<std::string, std::set<std::string>> ibansOf;
    std::map<std::string, std::string> nameOf;
    std::map<std::string, std::map<std::string, int>> links;   // IBAN -> depot -> links
    for (const auto &r: a.bank) {
        if (r.iban.empty() || r.unrated) continue;
        const std::string name = foldedName(r.partner);
        ibansOf[name].insert(r.iban);
        nameOf[r.iban] = name;
        if (r.kind == Kind::Invest && !r.others.empty() && r.how == "EXACT") ++links[r.iban][r.others.front()->depot];
    }
    std::map<std::string, std::pair<long long, long long>> spans;   // depot -> first and last row
    for (const auto &o: a.others) {
        const auto it = spans.emplace(o.depot, std::make_pair(o.day, o.day)).first;
        it->second = {std::min(it->second.first, o.day), std::max(it->second.second, o.day)};
    }
    std::vector<std::pair<std::string, std::string>> add;
    for (const auto &[iban, depots]: links) {
        if (depots.size() != 1 || depots.begin()->second < kPartnerLinks || a.accounts.count(iban) > 0) continue;
        const auto [first, last] = spans.at(depots.begin()->first);
        int sent = 0, linked = 0;
        for (const auto &r: a.bank) {
            if (r.iban != iban || r.unrated || r.cents >= 0 || r.day < first - kMatchDays || r.day > last + kMatchDays) continue;
            ++sent;
            if (r.how == "EXACT") ++linked;
        }
        if (static_cast<double>(linked) < kPartnerShare * static_cast<double>(sent)) continue;
        if (ownName(a, nameOf[iban], ibansOf[nameOf[iban]])) add.emplace_back(iban, depots.begin()->first);
    }
    for (const auto &[iban, depot]: add) {
        a.accounts[iban] = {OwnUse::Invest, depot};
        a.found[iban] = "LINKS";
    }
}

Analysis analyze(const Input &in) {
    Analysis a;
    static const std::vector<BaseTransaction> kNone;
    const auto &card = in.card ? *in.card : kNone;
    const auto &ledger = in.ledger ? *in.ledger : kNone;
    std::set<std::string> imported;
    a.bank = bankRowsOf(card, imported, a.unrated);
    for (const auto &[iban, account]: in.ownAccounts) a.accounts[normalizeIban(iban)] = account;
    // The statement's own IBAN needs no answer, whatever the user entered.
    for (const auto &iban: imported) a.accounts[iban] = {};
    std::map<std::string, std::string> named;
    for (const auto &[account, depot]: in.foundAccounts) named[account] = Depot::named(depot, in.depotNames);
    addNamedAccounts(a, named);
    a.others = othersOf(ledger, in.depotNames);
    a.cards = cardPaysOf(card);
    std::vector<BaseTransaction> cardOnly;
    for (const auto &tx: card)
        if (tx.getSource() != RowSourceTag::kBank) cardOnly.push_back(tx);
    a.cardSpend = Spending::rowsFrom(cardOnly);

    applyTaught(a, in.taught);
    markOwnRows(a, named, in.depotNames);
    linkExact(a, false);
    linkExact(a, true);
    addLinkedAccounts(a);
    markOwnRows(a, named, in.depotNames);
    linkCards(a);
    // Fees and cash by their words (outflows: a refunded fee is income).
    for (auto &r: a.bank) {
        if (!open(r) || r.own || r.cents >= 0) continue;
        const std::string text = TextUtil::lowerLatin(r.purpose + " " + r.partner + " ");
        if (hasWord(text, kFeeWords)) r.kind = Kind::Fee;
        else if (hasWord(text, kCashWords) || cashMachine(text)) r.kind = Kind::Cash;
    }
    linkCover(a, false);
    linkCover(a, true);
    // A partner the user invests through: its other rows are investments too.
    struct PartnerLinks {
        std::string destination;
        std::set<std::string> pools;
        int links = 0;
        bool sure = false;   // an exact or taught link among them
        bool trusted = false;
    };
    std::map<std::string, PartnerLinks> investPartners;
    for (const auto &r: a.bank) {
        if (r.kind != Kind::Invest || r.others.empty() || r.partnerKey.empty()) continue;
        PartnerLinks &p = investPartners[r.partnerKey];
        if (p.links++ == 0) p.destination = r.destination;
        for (const auto *o: r.others) p.pools.insert(o->depot);
        if (r.how != "COVER") p.sure = true;
    }
    std::map<std::string, std::pair<long long, long long>> poolSpan;
    for (const auto &o: a.others) {
        auto it = poolSpan.find(o.depot);
        if (it == poolSpan.end()) poolSpan.emplace(o.depot, std::make_pair(o.day, o.day));
        else it->second = {std::min(it->second.first, o.day), std::max(it->second.second, o.day)};
    }
    for (auto &[key, p]: investPartners) {
        if (p.links < kPartnerLinks || !p.sure) continue;
        // Inside any linked account's span: a short-lived account alone
        // would judge the partner by a handful of its rows.
        auto inAnySpan = [&](long long day) {
            return std::any_of(p.pools.begin(), p.pools.end(), [&](const std::string &pool) {
                const auto span = poolSpan.find(pool);
                return span != poolSpan.end() && day >= span->second.first - kMatchDays &&
                       day <= span->second.second + kMatchDays;
            });
        };
        int inSpan = 0, linked = 0;
        for (const auto &r: a.bank) {
            if (r.partnerKey != key || r.unrated || r.cents >= 0 || !inAnySpan(r.day)) continue;
            ++inSpan;
            if (r.kind == Kind::Invest && !r.others.empty()) ++linked;
        }
        p.trusted = static_cast<double>(linked) >= kPartnerShare * static_cast<double>(inSpan);
    }
    for (auto &r: a.bank) {
        if (!linkable(r)) continue;
        const auto it = investPartners.find(r.partnerKey);
        if (it == investPartners.end() || !it->second.trusted) continue;
        link(r, Kind::Invest, "PARTNER");
        r.destination = it->second.destination;
    }
    bookOwnAccounts(a);
    bookTheRest(a.bank);
    // A partner is one destination, named as on its newest row.
    std::map<std::string, std::string> nameOf;
    for (const auto &r: a.bank) nameOf[r.partnerKey.empty() ? r.partner : r.partnerKey] = r.partner;
    for (auto &r: a.bank)
        if (r.destination.empty()) r.destination = nameOf[r.partnerKey.empty() ? r.partner : r.partnerKey];
    return a;
}

//! A bank row the spending views count (see Flow::spendRows).
bool countsAsSpend(const BankRow &r) {
    return !r.unrated && ((r.kind == Kind::Spend && !r.settled) || r.kind == Kind::Cash);
}

SpendRow spendRowOf(const BankRow &r) {
    SpendRow s;
    s.merchant = r.own != nullptr && !r.own->label.empty() ? r.own->label : r.partner;
    s.key = Spending::merchantKey(s.merchant);
    int d;
    DateUtil::civilFromEpochDay(r.day, s.year, s.month, d);
    s.epochDay = r.day;
    s.eur = static_cast<double>(-r.cents) / 100.0;
    if (r.purpose != r.partner) s.keywordText = r.purpose;
    if (r.kind == Kind::Cash) s.exportCategory = "cash";
    s.bank = true;
    s.transactionId = r.transactionId;
    return s;
}

std::vector<SpendRow> bankSpendOf(const Analysis &a) {
    std::vector<SpendRow> out;
    for (const auto &r: a.bank) {
        if (!countsAsSpend(r)) continue;
        SpendRow s = spendRowOf(r);
        if (s.year < Spending::kFirstSpendYear || s.year > Spending::kLastSpendYear) continue;
        out.push_back(std::move(s));
    }
    return out;
}

struct Month {
    long long income = 0, spend = 0, fees = 0, cash = 0, invest = 0, internal = 0;
};

//! Per month: the bank rows by kind plus the card spend.
std::map<int, Month> monthsOf(const Analysis &a, int &bankFirst, int &bankLast) {
    std::map<int, Month> months;
    bankFirst = bankLast = -1;
    for (const auto &r: a.bank) {
        const int m = monthIndexOfDay(r.day);
        if (bankFirst < 0 || m < bankFirst) bankFirst = m;
        if (m > bankLast) bankLast = m;
        Month &x = months[m];
        if (r.unrated) continue;
        switch (r.kind) {
            case Kind::Income: x.income += r.cents; break;
            case Kind::Spend:
                if (!r.settled) x.spend -= r.cents;
                break;
            case Kind::Fee: x.fees -= r.cents; break;
            case Kind::Cash: x.cash -= r.cents; break;
            case Kind::Invest: x.invest -= r.cents; break;
            case Kind::Internal: x.internal -= r.cents; break;
            case Kind::Unknown: break;
        }
    }
    for (const auto &s: a.cardSpend) months[s.year * 12 + s.month - 1].spend += centsOf(s.eur);
    return months;
}

long long saveOf(const Month &m) { return m.income - m.spend - m.fees - m.cash - m.invest; }

std::vector<double> gapsOf(const std::vector<const BankRow *> &rows) {
    std::vector<double> gaps;
    for (size_t i = 1; i < rows.size(); ++i) gaps.push_back(static_cast<double>(rows[i]->day - rows[i - 1]->day));
    return gaps;
}

//! A salary is at least this much a month (cents): below it a monthly
//! credit is interest or a small refund.
constexpr long long kMinSalaryCents = 5000;

//! A partner paying at a monthly rhythm: 3+ payments, a median gap of 25-35 days.
bool monthly(const std::vector<const BankRow *> &rows) {
    if (rows.size() < 3) return false;
    const double g = median(gapsOf(rows));
    return g >= 25 && g <= 35;
}

//! Any steady rhythm: 3+ payments, a median gap of 5-120 days, no gap over 3x it.
bool steady(const std::vector<const BankRow *> &rows) {
    if (rows.size() < 3) return false;
    const auto gaps = gapsOf(rows);
    const double g = median(gaps);
    if (g < 5 || g > 120) return false;
    return std::all_of(gaps.begin(), gaps.end(), [g](double x) { return x <= 3 * g; });
}

//! Bank data that begins later in a month than this starts inside it.
constexpr int kFirstDays = 5;

Measured measuredOf(const Analysis &a) {
    Measured m;
    int first, last;
    const auto months = monthsOf(a, first, last);
    if (first < 0) return m;
    // The last month counts when the data reaches (nearly) its end, the
    // first when it begins with it: an export cut at a day misses that
    // month's rent or salary.
    long long firstDay = a.bank.front().day, lastDay = 0;
    std::set<int> withRows;
    for (const auto &r: a.bank) {
        firstDay = std::min(firstDay, r.day);
        lastDay = std::max(lastDay, r.day);
        withRows.insert(monthIndexOfDay(r.day));
    }
    int y, mo, d;
    DateUtil::civilFromEpochDay(firstDay, y, mo, d);
    if (d > kFirstDays) ++first;
    DateUtil::civilFromEpochDay(lastDay, y, mo, d);
    const int end = d >= DateUtil::daysInMonth(y, mo) - 3 ? last : last - 1;
    m.months = end - first + 1;
    if (m.months < 12) return m;
    long long expenses = 0, saved = 0;
    for (int i = end - 11; i <= end; ++i) {
        // A card payment alone does not make it a bank month.
        const auto it = withRows.count(i) > 0 ? months.find(i) : months.end();
        if (it == months.end()) continue;
        const Month &x = it->second;
        expenses += x.spend + x.fees + x.cash;
        saved += x.income - x.spend - x.fees - x.cash;
        m.monthly.push_back({i, static_cast<double>(x.spend + x.fees + x.cash) / 100.0,
                             static_cast<double>(x.income - x.spend - x.fees - x.cash) / 100.0});
    }
    // A month without any row is a missing statement, not a month of zero
    // spending: the average is over the months that have rows.
    if (m.monthly.empty()) return m;
    m.valid = true;
    m.months = static_cast<int>(m.monthly.size());
    m.expensesMonthly = static_cast<double>(expenses) / 100.0 / m.months;
    m.savingsMonthly = static_cast<double>(saved) / 100.0 / m.months;
    return m;
}

//! A text field: ';;'-escaped, "-" when empty (an empty field next to the
//! escape would read as a literal ';').
std::string esc(const std::string &s) { return s.empty() ? std::string("-") : SheetSerde::escapeField(s); }

void monthLines(const Analysis &a, std::vector<std::string> &out) {
    int bankFirst, bankLast;
    const auto months = monthsOf(a, bankFirst, bankLast);
    if (months.empty()) return;
    for (int i = months.begin()->first; i <= months.rbegin()->first; ++i) {
        const auto it = months.find(i);
        const Month m = it == months.end() ? Month() : it->second;
        const bool bank = bankFirst >= 0 && i >= bankFirst && i <= bankLast;
        out.push_back("FM;" + monthText(i) + ";" + money(m.income) + ";" + money(m.spend) + ";" + money(m.fees) + ";" +
                      money(m.cash) + ";" + money(m.invest) + ";" + money(m.internal) + ";" + money(saveOf(m)) + ";" +
                      (bank ? "1" : "0"));
    }
}

//! One kind's amounts of a month as FS lines, the largest first.
void flowLines(const std::string &head, const std::map<std::string, long long> &byLabel,
               std::vector<std::string> &out) {
    std::vector<std::pair<std::string, long long>> sorted(byLabel.begin(), byLabel.end());
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto &x, const auto &y) { return x.second > y.second; });
    for (const auto &[label, cents]: sorted)
        if (cents != 0) out.push_back(head + esc(label) + ";" + money(cents));
}

void sankeyLines(const Analysis &a, const Input &in, std::vector<std::string> &out) {
    int bankFirst, bankLast;
    const auto months = monthsOf(a, bankFirst, bankLast);
    if (bankFirst < 0) return;
    // A partner is named as on its newest row (the bank rows are by day).
    std::map<std::string, std::string> nameOf;
    for (const auto &r: a.bank) nameOf[r.partnerKey.empty() ? r.partner : r.partnerKey] = r.partner;
    auto label = [&nameOf](const BankRow &r) { return nameOf[r.partnerKey.empty() ? r.partner : r.partnerKey]; };
    struct Split {
        std::map<std::string, long long> income, invest, internal;
        std::map<SpendCategory, long long> card;
        long long fees = 0, cash = 0;
    };
    std::map<int, Split> split;
    for (const auto &r: a.bank) {
        if (r.unrated) continue;
        Split &x = split[monthIndexOfDay(r.day)];
        switch (r.kind) {
            case Kind::Income: x.income[label(r)] += r.cents; break;
            case Kind::Spend: break;   // by category below
            case Kind::Fee: x.fees -= r.cents; break;
            case Kind::Cash: x.cash -= r.cents; break;
            case Kind::Invest: x.invest[r.destination] -= r.cents; break;
            case Kind::Internal: x.internal[label(r)] -= r.cents; break;
            case Kind::Unknown: break;
        }
    }
    // The spend by the spending views' categories: card and bank rows
    // merged as there (the user's merges over both). The bank's cash stays
    // its own flow.
    std::vector<SpendRow> spend = a.cardSpend;
    for (auto &s: bankSpendOf(a))
        if (s.exportCategory.empty()) spend.push_back(std::move(s));
    Spending::applyAliases(spend, in.aliases);
    for (const auto &s: spend) {
        const int m = s.year * 12 + s.month - 1;
        if (m >= bankFirst && m <= bankLast) split[m].card[Spending::categoryOf(s, in.categoryOverrides)] += centsOf(s.eur);
    }
    for (const auto &[m, x]: split) {
        const std::string head = "FS;" + monthText(m) + ";";
        flowLines(head + "IN;INCOME;", x.income, out);
        for (SpendCategory c: allSpendCategories()) {
            const auto it = x.card.find(c);
            if (it != x.card.end() && it->second != 0)
                out.push_back(head + "OUT;CARD;" + spendCategoryToken(c) + ";" + money(it->second));
        }
        if (x.fees != 0) out.push_back(head + "OUT;FEE;-;" + money(x.fees));
        if (x.cash != 0) out.push_back(head + "OUT;CASH;-;" + money(x.cash));
        flowLines(head + "OUT;INVEST;", x.invest, out);
        const auto it = months.find(m);
        const long long save = it == months.end() ? 0 : saveOf(it->second);
        if (save != 0) out.push_back(head + "OUT;SAVE;-;" + money(save));
        flowLines(head + "OWN;INTERNAL;", x.internal, out);
    }
}

void destinationLines(const Analysis &a, std::vector<std::string> &out) {
    struct Dest {
        long long cents = 0;
        size_t rows = 0;
        long long first = 0, last = 0;
    };
    for (Kind kind: {Kind::Invest, Kind::Internal, Kind::Income}) {
        std::map<std::string, Dest> dests;
        for (const auto &r: a.bank) {
            if (r.unrated || r.kind != kind) continue;
            Dest &d = dests[r.destination];
            d.cents += kind == Kind::Income ? r.cents : -r.cents;
            if (d.rows == 0 || r.day < d.first) d.first = r.day;
            if (d.rows == 0 || r.day > d.last) d.last = r.day;
            ++d.rows;
        }
        std::vector<std::pair<std::string, Dest>> sorted(dests.begin(), dests.end());
        std::stable_sort(sorted.begin(), sorted.end(),
                         [](const auto &x, const auto &y) { return x.second.cents > y.second.cents; });
        for (const auto &[name, d]: sorted) {
            out.push_back(std::string("FD;") + kindToken(kind) + ";" + esc(name) + ";" + money(d.cents) + ";" +
                          std::to_string(d.rows) + ";" + DateUtil::isoDay(d.first) + ";" + DateUtil::isoDay(d.last));
        }
    }
}

void linkLines(const Analysis &a, std::vector<std::string> &out) {
    for (const auto &r: a.bank) {
        if (r.how.empty() && r.taughtId.empty()) continue;
        std::string otherKey = "-", otherDay = "-", otherSource = "-";
        if (!r.others.empty()) {
            otherKey = esc(r.others.front()->key);
            otherDay = DateUtil::isoDay(r.others.front()->day);
            otherSource = esc(r.others.front()->depot);
        } else if (r.card != nullptr) {
            otherKey = esc(r.card->key);
            otherDay = DateUtil::isoDay(r.card->day);
            otherSource = esc(r.card->source);
        } else if (r.how == "PARTNER") {
            otherSource = esc(r.destination);
        }
        out.push_back("FK;" + esc(r.key) + ";" + kindToken(r.kind) + ";" + (r.taughtId.empty() ? r.how : "TAUGHT") +
                      ";" + DateUtil::isoDay(r.day) + ";" + money(r.cents) + ";" + esc(r.partner) + ";" + otherKey +
                      ";" + otherDay + ";" + money(r.otherCents) + ";" + otherSource + ";" +
                      (r.taughtId.empty() ? "-" : r.taughtId));
    }
}

//! The outflows that are plain spend without a link, a ruling or a category,
//! by recipient (the spending views' merchant, the user's merges included).
void unmatchedLines(const Analysis &a, const Input &in,
                    const std::map<std::string, std::vector<const BankRow *>> &outByPartner, std::vector<std::string> &out) {
    std::vector<const BankRow *> plain;
    std::vector<SpendRow> spend;
    for (const auto &r: a.bank) {
        if (r.kind != Kind::Spend || !r.how.empty() || !r.taughtId.empty() || r.refund || r.cents >= 0 || r.own != nullptr) continue;
        plain.push_back(&r);
        spend.push_back(spendRowOf(r));
    }
    Spending::applyAliases(spend, in.aliases);
    struct Recipient {
        std::string name;
        std::vector<const BankRow *> rows;
        long long cents = 0, first = 0, last = 0;
        bool recurring = false;
        std::set<std::string> ibans;
    };
    std::map<std::string, Recipient> byKey;
    for (size_t i = 0; i < plain.size(); ++i) {
        // An answer counts even when it says "other".
        if (in.categoryOverrides.count(spend[i].key) > 0 ||
            Spending::categoryOf(spend[i], in.categoryOverrides) != SpendCategory::Other)
            continue;
        const BankRow &r = *plain[i];
        Recipient &x = byKey[spend[i].key];
        x.name = spend[i].merchant;
        if (x.rows.empty()) x.first = r.day;   // the rows come by day
        x.last = r.day;
        x.cents -= r.cents;
        const auto partner = outByPartner.find(r.partnerKey);
        if (partner != outByPartner.end() && steady(partner->second)) x.recurring = true;
        if (!r.iban.empty()) x.ibans.insert(r.iban);
        x.rows.push_back(&r);
    }
    std::vector<const Recipient *> sorted;
    for (const auto &[key, x]: byKey) sorted.push_back(&x);
    std::stable_sort(sorted.begin(), sorted.end(), [](const Recipient *x, const Recipient *y) { return x->cents > y->cents; });
    for (const auto *x: sorted) {
        std::string ibans;
        for (const auto &iban: x->ibans) ibans += (ibans.empty() ? "" : "|") + iban;
        out.push_back("FG;" + esc(x->name) + ";" + std::to_string(x->rows.size()) + ";" + money(x->cents) + ";" +
                      DateUtil::isoDay(x->first) + ";" + DateUtil::isoDay(x->last) + ";" + (x->recurring ? "1" : "0") + ";" + esc(ibans));
        for (const auto *r: x->rows) {
            const auto partner = outByPartner.find(r->partnerKey);
            const bool recurring = partner != outByPartner.end() && steady(partner->second);
            out.push_back("FU;" + esc(r->key) + ";" + DateUtil::isoDay(r->day) + ";" + money(r->cents) + ";" + esc(r->partner) +
                          ";" + esc(r->purpose) + ";" + (recurring ? "1" : "0") + ";" + esc(x->name));
        }
    }
}

void suggestionLines(const Analysis &a, std::vector<std::string> &out) {
    struct Account {
        size_t rows = 0;
        long long out = 0, first = 0, last = 0;
    };
    struct Person {
        std::string shown;
        std::map<std::string, Account> accounts;
    };
    std::map<std::string, Person> people;
    for (const auto &r: a.bank) {   // by day: the newest spelling stays
        if (r.iban.empty() || r.unrated) continue;
        Person &p = people[foldedName(r.partner)];
        p.shown = r.partner;
        Account &x = p.accounts[r.iban];
        if (x.rows++ == 0) x.first = r.day;
        x.last = r.day;
        if (r.cents < 0) x.out -= r.cents;
    }
    for (const auto &[folded, p]: people) {
        for (const auto &[iban, x]: p.accounts) {
            const auto how = a.found.find(iban);
            if (how == a.found.end()) continue;
            out.push_back("FX;" + esc(p.shown) + ";" + esc(iban) + ";" + esc(a.accounts.at(iban).label) + ";" + how->second + ";" +
                          std::to_string(x.rows) + ";" + money(x.out) + ";" + DateUtil::isoDay(x.first) + ";" + DateUtil::isoDay(x.last));
        }
        if (p.accounts.size() < kSuggestIbans || !personName(folded)) continue;
        size_t mine = 0, answered = 0;
        std::vector<std::pair<std::string, Account>> asked;
        for (const auto &[iban, x]: p.accounts) {
            const auto it = a.accounts.find(iban);
            if (it == a.accounts.end()) {
                asked.emplace_back(iban, x);
                continue;
            }
            ++answered;
            if (it->second.use != OwnUse::NotMine) ++mine;
        }
        if (answered > 0 && mine == 0) continue;   // somebody else's name
        std::stable_sort(asked.begin(), asked.end(), [](const auto &x, const auto &y) { return x.second.out > y.second.out; });
        for (const auto &[iban, x]: asked) {
            out.push_back("FQ;" + esc(p.shown) + ";" + esc(iban) + ";" + std::to_string(x.rows) + ";" + money(x.out) + ";" +
                          DateUtil::isoDay(x.first) + ";" + DateUtil::isoDay(x.last));
        }
    }
}

std::vector<Mandate> mandatesOf(const Analysis &a) {
    std::map<std::pair<std::string, std::string>, std::vector<const BankRow *>> groups;
    for (const auto &r: a.bank)
        if (!r.unrated && r.cents < 0 && !r.mandate.empty()) groups[{r.creditor, r.mandate}].push_back(&r);
    std::vector<Mandate> out;
    for (const auto &[id, rows]: groups) {
        Mandate m;
        m.creditor = id.first;
        m.mandate = id.second;
        m.partner = rows.back()->partner;
        m.payments = static_cast<int>(rows.size());
        m.lastCents = -rows.back()->cents;
        m.prevCents = rows.size() > 1 ? -rows[rows.size() - 2]->cents : m.lastCents;
        m.firstDay = rows.front()->day;
        m.lastDay = rows.back()->day;
        m.raised = static_cast<double>(m.lastCents) > 1.01 * static_cast<double>(m.prevCents) &&
                   m.lastCents - m.prevCents > 50;
        out.push_back(std::move(m));
    }
    std::stable_sort(out.begin(), out.end(), [](const Mandate &x, const Mandate &y) { return x.lastDay > y.lastDay; });
    return out;
}

void mandateLines(const Analysis &a, std::vector<std::string> &out) {
    for (const auto &m: mandatesOf(a)) {
        out.push_back("FA;" + esc(m.creditor) + ";" + esc(m.mandate) + ";" + esc(m.partner) + ";" +
                      std::to_string(m.payments) + ";" + money(m.lastCents) + ";" + money(m.prevCents) + ";" +
                      DateUtil::isoDay(m.firstDay) + ";" + DateUtil::isoDay(m.lastDay) + ";" +
                      (m.raised ? "1" : "0"));
    }
}

void salaryLines(const std::map<std::string, std::vector<const BankRow *>> &inByPartner,
                 std::vector<std::string> &out) {
    std::vector<std::string> jumps;
    for (const auto &[partnerKey, rows]: inByPartner) {
        std::vector<const BankRow *> income;
        for (const auto *r: rows)
            if (r->kind == Kind::Income) income.push_back(r);
        if (!monthly(income)) continue;
        std::vector<double> amounts;
        for (const auto *r: income) amounts.push_back(static_cast<double>(r->cents));
        if (median(amounts) < kMinSalaryCents) continue;
        const BankRow *last = income.back();
        long long last12m = 0;
        for (const auto *r: income)
            if (r->day > last->day - 365) last12m += r->cents;
        std::vector<double> recent;
        for (size_t i = income.size() >= 3 ? income.size() - 3 : 0; i < income.size(); ++i)
            recent.push_back(static_cast<double>(income[i]->cents));
        out.push_back("FP;" + esc(partnerKey) + ";" + esc(last->partner) + ";" + std::to_string(income.size()) + ";" +
                      money(last12m) + ";" + money(std::llround(median(recent))) + ";" + DateUtil::isoDay(last->day));
        // A level change of 5 % or more against the last level that held. A
        // 13th / 14th salary (two to four a year) is none, and nothing is
        // measured against it: the payment after it is back at the level.
        auto same = [](long long a, long long b) {
            return std::fabs(static_cast<double>(b - a)) < 0.05 * static_cast<double>(a) - 1e-9;
        };
        // Held = two of the next three payments stay there (a special one may
        // lie between them); at the data's end as many as there are.
        auto kept = [&](size_t i) {
            const size_t ahead = std::min<size_t>(3, income.size() - 1 - i);
            size_t there = 0;
            for (size_t k = i + 1; k <= i + ahead; ++k) there += same(income[i]->cents, income[k]->cents) ? 1 : 0;
            return ahead > 0 && there >= std::min<size_t>(2, ahead);
        };
        long long level = 0;   // 0 = none yet
        for (size_t i = 0; i < income.size(); ++i) {
            const long long now = income[i]->cents;
            if (level > 0 && same(level, now)) {
                level = now;
            } else if (now > 0 && kept(i)) {
                if (level > 0)
                    jumps.push_back("FJ;" + esc(partnerKey) + ";" + DateUtil::isoDay(income[i]->day) + ";" +
                                    money(level) + ";" + money(now));
                level = now;
            }
        }
    }
    for (auto &j: jumps) out.push_back(std::move(j));
}

void feeLines(const Analysis &a, std::vector<std::string> &out) {
    std::map<int, std::pair<long long, size_t>> fees;
    for (const auto &r: a.bank) {
        if (r.unrated || r.kind != Kind::Fee) continue;
        auto &f = fees[monthIndexOfDay(r.day) / 12];
        f.first -= r.cents;
        ++f.second;
    }
    for (const auto &[year, f]: fees)
        out.push_back("FE;" + std::to_string(year) + ";" + money(f.first) + ";" + std::to_string(f.second));
}

void freshnessLines(const Input &input, std::vector<std::string> &out) {
    std::map<std::string, std::pair<long long, size_t>> fresh;
    auto note = [&fresh](const BaseTransaction &tx, bool card) {
        auto &f = fresh[tagOf(tx, card)];
        f.first = std::max(f.first, dayOf(tx.getTransactionData().transactionDate));
        ++f.second;
    };
    if (input.card)
        for (const auto &tx: *input.card) note(tx, true);
    if (input.ledger)
        for (const auto &tx: *input.ledger) note(tx, false);
    for (const auto &[source, f]: fresh)
        out.push_back("FF;" + esc(source) + ";" + DateUtil::isoDay(f.first) + ";" + std::to_string(f.second));
}

} // namespace

const char *kindToken(Kind k) {
    switch (k) {
        case Kind::Invest: return "INVEST";
        case Kind::Internal: return "INTERNAL";
        case Kind::Spend: return "SPEND";
        case Kind::Income: return "INCOME";
        case Kind::Fee: return "FEE";
        case Kind::Cash: return "CASH";
        case Kind::Unknown: return "UNKNOWN";
    }
    return "UNKNOWN";
}

bool kindFromToken(const std::string &token, Kind &out) {
    for (Kind k: {Kind::Invest, Kind::Internal, Kind::Spend, Kind::Income, Kind::Fee, Kind::Cash}) {
        if (token == kindToken(k)) {
            out = k;
            return true;
        }
    }
    return false;
}

std::string rowKey(const BaseTransaction &tx) {
    const TransactionData d = tx.getTransactionData();
    std::string hash = d.transactionHash;
    if (RowHash::isMappedDomestic(hash))
        hash = RowHash::kMapped + hash.substr(std::string(RowHash::kMappedDomestic).size());
    std::string key = hash + "|" + DateUtil::isoDay(dayOf(d.transactionDate)) + "|" + std::to_string(centsOf(d.amount));
    if (!RowHash::isMapped(hash)) key += "|" + d.description;
    return key;
}

std::vector<std::string> lines(const Input &input) {
    const Analysis a = analyze(input);
    std::vector<std::string> out;
    monthLines(a, out);
    sankeyLines(a, input, out);
    destinationLines(a, out);
    linkLines(a, out);
    std::map<std::string, std::vector<const BankRow *>> outByPartner, inByPartner;
    for (const auto &r: a.bank) {
        if (r.unrated || r.partnerKey.empty()) continue;
        (r.cents < 0 ? outByPartner : inByPartner)[r.partnerKey].push_back(&r);
    }
    unmatchedLines(a, input, outByPartner, out);
    mandateLines(a, out);
    salaryLines(inByPartner, out);
    feeLines(a, out);
    freshnessLines(input, out);
    suggestionLines(a, out);
    const Measured m = measuredOf(a);
    if (m.valid) {
        out.push_back("FR;" + SheetSerde::formatCents(m.expensesMonthly) + ";" +
                      SheetSerde::formatCents(m.savingsMonthly) + ";" + std::to_string(m.months));
    }
    if (a.unrated > 0) out.push_back("FW;FOREIGN;" + std::to_string(a.unrated));
    if (a.bank.empty()) out.emplace_back("FW;NOBANK");
    return out;
}

std::vector<std::string> candidates(const Input &input, const std::string &bankKey) {
    const Analysis a = analyze(input);
    const auto row = std::find_if(a.bank.begin(), a.bank.end(), [&](const BankRow &r) { return r.key == bankKey; });
    if (row == a.bank.end()) return {};
    std::vector<const Other *> near;
    for (const auto &o: a.others)
        if (std::llabs(o.day - row->day) <= kCandidateDays) near.push_back(&o);
    std::stable_sort(near.begin(), near.end(), [&](const Other *x, const Other *y) {
        const long long dx = std::llabs(x->cents + row->cents), dy = std::llabs(y->cents + row->cents);
        if (dx != dy) return dx < dy;
        return std::llabs(x->day - row->day) < std::llabs(y->day - row->day);
    });
    if (near.size() > kMaxCandidates) near.resize(kMaxCandidates);
    std::vector<std::string> out;
    for (const auto *o: near) {
        out.push_back("FO;" + esc(o->key) + ";" + DateUtil::isoDay(o->day) + ";" + money(o->cents) + ";" +
                      esc(o->depot) + ";" + esc(o->text));
    }
    return out;
}

std::map<std::string, long long> investedByDay(const Input &input, const std::string &depot) {
    std::map<std::string, long long> out;
    for (const auto &r: analyze(input).bank)
        if (!r.unrated && r.kind == Kind::Invest && r.destination == depot) out[DateUtil::isoDay(r.day)] -= r.cents;
    return out;
}

std::vector<Mandate> mandates(const Input &input) { return mandatesOf(analyze(input)); }

std::vector<SpendRow> spendRows(const Input &input) { return bankSpendOf(analyze(input)); }

std::map<std::string, double> spentByAccount(const Input &input) {
    const Analysis a = analyze(input);
    std::map<std::string, double> out;
    for (const auto &r: a.bank) {
        if (!countsAsSpend(r)) continue;
        const SpendRow s = spendRowOf(r);
        if (s.year < Spending::kFirstSpendYear || s.year > Spending::kLastSpendYear) continue;
        out[r.account] += s.eur;
    }
    return out;
}

Measured measured(const Input &input) { return measuredOf(analyze(input)); }

} // namespace Flow
